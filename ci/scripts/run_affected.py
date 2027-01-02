#!/usr/bin/env python3
"""Run only the tests and gates a change can affect.

    python3 ci/scripts/run_affected.py --affected [--base <ref>]
                                       [--build-dir build] [--list-only]

Selection is a reverse-dependency closure over the real build graph, not a
name heuristic: changed source/header -> owning/including CMake targets
(compile_commands.json + per-target link.txt/compiler_depend.make for Make,
build.ninja for Ninja) -> every target that transitively links them -> the
ctest tests whose executable is in that closure. A changed test source
selects its own test. Guards are selected by path mapping (point mappings,
product.yaml, scaffold, systemd units, docs, ...).

Fail-closed: changes that can reshape the graph itself (root CMakeLists,
cmake/, foundation/include/, product.yaml closure, test suites, CI workflow,
this script) select the full suite. Without a build directory the selection
falls back to a directory/include heuristic and says so; treat that as a
local convenience, not CI evidence.

Exit code is the selected run's result (0 in --list-only mode).
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time

FULL_TRIGGERS = (
    "CMakeLists.txt",
    "cmake/",
    "foundation/include/",
    "tests/CMakeLists.txt",
    "tests/suites/",
    "tools/gen_product_cmake.py",
    "ci/scripts/run_affected.py",
    ".github/workflows/",
)
PRODUCT_YAML_RE = re.compile(r"^products/[^/]+/product\.yaml$")


def run(cmd, cwd=None):
    proc = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def changed_files(root, base):
    files = set()
    if base:
        rc, out = run(["git", "diff", "--name-only", f"{base}...HEAD"], cwd=root)
        if rc != 0:
            sys.exit(f"run_affected.py: git diff {base}...HEAD failed:\n{out}")
        files.update(out.splitlines())
    for cmd in (["git", "diff", "--name-only", "HEAD"],
                ["git", "ls-files", "--others", "--exclude-standard"]):
        rc, out = run(cmd, cwd=root)
        if rc == 0:
            files.update(out.splitlines())
    return sorted(f for f in files if f.strip())


def is_full_trigger(path):
    # Any CMakeLists.txt / *.cmake can reshape compile flags, macros or
    # link relations for its subtree; fail closed wherever it lives.
    if os.path.basename(path) == "CMakeLists.txt" or path.endswith(".cmake"):
        return True
    return path in FULL_TRIGGERS or any(
        path.startswith(p) for p in FULL_TRIGGERS if p.endswith("/")) \
        or bool(PRODUCT_YAML_RE.match(path))


# ---------------------------------------------------------------- build graph

class Graph:
    """target -> set(targets it links); source/header -> set(owning targets)."""

    def __init__(self):
        self.links = {}
        self.owners = {}
        self.source = "none"

    def add_link(self, target, dep):
        if target != dep:
            self.links.setdefault(target, set()).add(dep)

    def add_owner(self, path, target):
        self.owners.setdefault(path, set()).add(target)

    def reverse_closure(self, seeds):
        reverse = {}
        for target, deps in self.links.items():
            for dep in deps:
                reverse.setdefault(dep, set()).add(target)
        seen, stack = set(seeds), list(seeds)
        while stack:
            for parent in reverse.get(stack.pop(), ()):
                if parent not in seen:
                    seen.add(parent)
                    stack.append(parent)
        return seen


def rel(root, path):
    try:
        return os.path.relpath(path, root)
    except ValueError:
        return path


def graph_from_make(root, build):
    graph = Graph()
    graph.source = "make"
    cc_path = os.path.join(build, "compile_commands.json")
    if os.path.isfile(cc_path):
        for entry in json.load(open(cc_path, encoding="utf-8")):
            match = re.search(r"CMakeFiles/([^/]+)\.dir/", entry.get("output", ""))
            if match:
                graph.add_owner(rel(root, entry["file"]), match.group(1))
    for dirpath, _dirs, names in os.walk(build):
        match = re.search(r"CMakeFiles/([^/]+)\.dir$", dirpath)
        if not match:
            continue
        target = match.group(1)
        if "link.txt" in names:
            text = open(os.path.join(dirpath, "link.txt"), encoding="utf-8",
                        errors="replace").read()
            for lib in re.findall(r"lib([A-Za-z0-9_.-]+)\.(?:a|so)\b", text):
                graph.add_link(target, lib)
            for obj in re.findall(r"CMakeFiles/([^/]+)\.dir/[^ ]*\.o\b", text):
                graph.add_link(target, obj)
        depend = os.path.join(dirpath, "compiler_depend.make")
        if os.path.isfile(depend):
            for line in open(depend, encoding="utf-8", errors="replace"):
                if ":" not in line or line.startswith((" ", "\t", "#")):
                    continue
                for header in line.split(":", 1)[1].split():
                    if header.endswith((".h", ".hpp")):
                        graph.add_owner(rel(root, header), target)
    return graph


def graph_from_ninja(root, build):
    graph = Graph()
    graph.source = "ninja"
    ninja_file = os.path.join(build, "build.ninja")
    target_of_output = {}
    statements = []
    lines = open(ninja_file, encoding="utf-8", errors="replace").read().splitlines()
    i = 0
    while i < len(lines):
        line = lines[i]
        while line.endswith("$") and i + 1 < len(lines):  # line continuation
            i += 1
            line = line[:-1] + lines[i].strip()
        i += 1
        match = re.match(r"build ([^:]+): (\S+) ?(.*)$", line)
        if match:
            outputs = match.group(1).split()
            inputs = [t for t in match.group(3).split()
                      if t not in ("|", "||") and not t.startswith("$")]
            statements.append((outputs, match.group(2), inputs))
    for outputs, _rule, inputs in statements:
        for out in outputs:
            match = re.search(r"CMakeFiles/([^/]+)\.dir/", out)
            if match:
                target_of_output[out] = match.group(1)
                for src in inputs:
                    if src.endswith((".c", ".cc", ".cpp")):
                        graph.add_owner(rel(root, os.path.join(root, src))
                                        if not os.path.isabs(src) else rel(root, src),
                                        match.group(1))
                continue  # .o output: owner set above, never overwrite with filename
            lib = re.search(r"(?:^|/)lib([A-Za-z0-9_.-]+)\.(?:a|so)$", out)
            exe = re.search(r"(?:^|/)([A-Za-z0-9_.-]+)$", out)
            owner = lib.group(1) if lib else (exe.group(1) if exe else None)
            if owner:
                target_of_output[out] = owner
    for outputs, _rule, inputs in statements:
        for out in outputs:
            owner = target_of_output.get(out)
            if not owner:
                continue
            for src in inputs:
                dep = target_of_output.get(src)
                if dep:
                    graph.add_link(owner, dep)
    _ninja_header_owners(root, build, target_of_output, graph)
    return graph


def _ninja_header_owners(root, build, target_of_output, graph):
    """Fill graph.owners for headers from `ninja -t deps` (depfile data).

    Explicit degradation: if ninja/deps are unavailable the header map
    stays empty and select_tests falls back to its module seed for
    headers; it never silently claims header precision it does not have.
    """
    try:
        rc, out = run(["ninja", "-C", build, "-t", "deps"])
    except OSError:
        rc, out = 1, ""
    if rc != 0:
        print("run_affected.py: ninja -t deps unavailable; header owners "
              "degraded to module seed", file=sys.stderr)
        return
    current_target = None
    for line in out.splitlines():
        if line and not line.startswith((" ", "\t")):
            # "<output>: #deps N, deps mtime ..." header line
            output = line.split(":", 1)[0].strip()
            current_target = target_of_output.get(output)
        elif current_target:
            header = line.strip()
            if header.endswith((".h", ".hpp")):
                path = header if os.path.isabs(header) else os.path.join(build, header)
                graph.add_owner(rel(root, os.path.normpath(path)), current_target)


def load_graph(root, build):
    if build and os.path.isfile(os.path.join(build, "build.ninja")):
        return graph_from_ninja(root, build)
    if build and os.path.isdir(build):
        graph = graph_from_make(root, build)
        if graph.owners:
            return graph
    return None


def ctest_tests(build):
    """test name -> executable basename, from ctest's own JSON listing."""
    if not build or not os.path.isdir(build):
        return {}
    rc, out = run(["ctest", "--test-dir", build, "--show-only=json-v1"])
    if rc != 0:
        return {}
    tests = {}
    for test in json.loads(out).get("tests", []):
        command = test.get("command") or []
        # ctest omits `command` for not-yet-built executables; the repo
        # convention is add_test(NAME <test> COMMAND <test>), so the test
        # name is the target name. Script-driven tests (python3 ...) keep
        # their name too and are selected by the stem rule below.
        exe = os.path.basename(command[0]) if command else ""
        tests[test["name"]] = exe if exe and not exe.startswith("python") \
            else test["name"]
    return tests


# ------------------------------------------------------------------- selection

def fallback_tests(root, changed, all_tests):
    """No build graph: directory/include heuristic (local convenience only)."""
    selected = set()
    test_sources = {}
    tests_dir = os.path.join(root, "tests")
    if os.path.isdir(tests_dir):
        for name in os.listdir(tests_dir):
            if name.startswith("test_") and name.endswith(".c"):
                test_sources[name[:-2]] = open(
                    os.path.join(tests_dir, name), encoding="utf-8",
                    errors="replace").read()
    for path in changed:
        stem = os.path.basename(path)
        if path.startswith("tests/test_") and stem.endswith(".c"):
            selected.add(stem[:-2])
            continue
        module = path.split("/")[1] if "/" in path else ""
        for test, text in test_sources.items():
            if module and (module in test or f'"{module}' in text
                           or f"/{module}/" in text):
                selected.add(test)
        if path.startswith("targets/iems/"):
            selected.update(t for t in all_tests if t.startswith("test_iems"))
        if path.startswith("targets/dcu/"):
            selected.update(t for t in all_tests if t.startswith("test_dcu"))
    return selected & set(all_tests) if all_tests else selected


def select_tests(root, build, changed):
    """Returns (selected, all_tests, mode, reasons)."""
    all_tests = ctest_tests(build)
    if any(is_full_trigger(p) for p in changed):
        return set(all_tests), all_tests, "full (graph-shaping change)", {}
    graph = load_graph(root, build)
    if graph is None or not all_tests:
        return fallback_tests(root, changed, all_tests), all_tests, \
            "fallback heuristic (no build graph)", {}
    seeds, reasons = set(), {}
    for path in changed:
        owners = set(graph.owners.get(path, set()))
        if path.startswith("tests/test_") and path.endswith(".c"):
            owners.add(os.path.basename(path)[:-2])
        if not owners and path.endswith((".c", ".cc", ".cpp", ".h", ".hpp")):
            # New file, or a header whose compiler_depend.make is not built
            # yet: seed every target owning sources in the same module
            # instead of silently selecting nothing.
            parts = path.split("/")
            module = "/".join(parts[:3]) if parts[:2] == ["infra", "drivers"] \
                else "/".join(parts[:2])
            for owned, targets in graph.owners.items():
                if owned.startswith(module + "/"):
                    owners.update(targets)
            if owners:
                reasons.setdefault("(module seed)", []).append(path)
        for owner in owners:
            seeds.add(owner)
            reasons.setdefault(owner, []).append(path)
    closure = graph.reverse_closure(seeds)
    selected = {name for name, exe in all_tests.items() if exe in closure}
    # Script-driven tests have no link graph; select by name stem appearing
    # in a changed path (tests/<name>.py, scripts/<name>...).
    for path in changed:
        for name in all_tests:
            if name in path:
                selected.add(name)
    return selected, all_tests, f"build graph ({graph.source})", reasons


def select_guards(root, changed):
    """Path -> guard argv list. Guards are cheap; err on including them."""
    guards = {}

    def add(label, argv):
        guards[label] = argv

    for path in changed:
        if re.match(r"targets/[^/]+/mappings/profiles/[^/]+\.yaml$", path) \
                and os.path.isfile(os.path.join(root, path)):
            hx = os.path.join(root, ".local", "linux-x86_64", "bin", "hx")
            add(f"hx validate {path}", [hx, "schema", "validate", path])
        elif path == "targets/iems/mappings/iems_modbus_mapping.yaml":
            add("check_iems_point_mapping",
                [sys.executable, "ci/scripts/check_iems_point_mapping.py", "--root", "."])
        elif path == "targets/dcu/mappings/dcu_698_registry.yaml":
            add("check_dcu_698_registry",
                [sys.executable, "ci/scripts/check_dcu_698_registry.py", "--root", "."])
        elif PRODUCT_YAML_RE.match(path):
            add("check_backward_compat",
                [sys.executable, "ci/scripts/check_backward_compat.py", "--root", "."])
        elif path in ("tools/scaffold.py", "tools/nd.py"):
            add("scaffold --selftest", [sys.executable, "tools/scaffold.py", "--selftest"])
        elif path == "ci/scripts/run_affected.py":
            add("run_affected --selftest",
                [sys.executable, "ci/scripts/run_affected.py", "--selftest"])
        elif re.match(r"ci/scripts/check_[^/]+\.py$", path):
            add("run_guard_selftest",
                [sys.executable, "ci/scripts/run_guard_selftest.py"])
        elif path == "docs/domain-pack-spec-v1.md":
            add("check_domain_pack",
                [sys.executable, "ci/scripts/check_domain_pack.py", "--root", "."])
            add("check_doc_references",
                [sys.executable, "ci/scripts/check_doc_references.py", "--root", "."])
        elif re.match(r"catalog/seeds/[^/]+-pack/", path):
            add("check_domain_pack",
                [sys.executable, "ci/scripts/check_domain_pack.py", "--root", "."])
        elif path.startswith("docs/") and path.endswith(".md"):
            add("check_doc_references",
                [sys.executable, "ci/scripts/check_doc_references.py", "--root", "."])
        elif re.match(r"targets/[^/]+/systemd/[^/]+\.service$", path):
            add("check_systemd_units",
                [sys.executable, "ci/scripts/check_systemd_units.py", "--root", "."])
        elif re.match(r"targets/[^/]+/app/main\.c$", path):
            add("check_iems_stdout_line_buffered",
                [sys.executable, "ci/scripts/check_iems_stdout_line_buffered.py",
                 "--root", "."])
            add("check_composition_root",
                [sys.executable, "ci/scripts/check_composition_root.py", "--root", "."])
        elif path.startswith("foundation/"):
            add("check_foundation_purity",
                [sys.executable, "ci/scripts/check_foundation_purity.py", "--root", "."])
        elif path.split("/")[0] in ("domain", "components", "infra"):
            add("check_component_boundary",
                [sys.executable, "ci/scripts/check_component_boundary.py", "--root", "."])
    return guards


# --------------------------------------------------------------------- running

def execute(root, build, selected, guards):
    failures = []
    if selected and build and os.path.isdir(build):
        targets = sorted({exe for exe in
                          (ctest_tests(build).get(name, "") for name in selected) if exe})
        if targets:
            cmd = ["cmake", "--build", build, "-j", str(os.cpu_count() or 2)]
            for target in targets:
                cmd += ["--target", target]
            rc, out = run(cmd, cwd=root)
            if rc != 0:
                print(out[-4000:])
                return 1
        regex = "^(" + "|".join(re.escape(name) for name in sorted(selected)) + ")$"
        proc = subprocess.run(
            ["ctest", "--test-dir", build, "--output-on-failure", "-R", regex],
            cwd=root)
        if proc.returncode != 0:
            failures.append("ctest")
    for label, argv in sorted(guards.items()):
        rc, out = run(argv, cwd=root)
        print(f"{'✅' if rc == 0 else '❌'} [AFFECTED_GUARD] {label}")
        if rc != 0:
            print(out[-4000:])
            failures.append(label)
    return 1 if failures else 0


def selftest():
    failures = []
    graph = Graph()
    graph.add_link("test_a", "libx")
    graph.add_link("test_b", "liby")
    graph.add_link("libx", "libcore")
    if graph.reverse_closure({"libcore"}) != {"libcore", "libx", "test_a"}:
        failures.append("reverse closure must reach transitive linkers only")
    if not is_full_trigger("foundation/include/edge.h"):
        failures.append("foundation/include must fail closed to full")
    if not is_full_trigger("products/iems/product.yaml"):
        failures.append("product.yaml closure change must fail closed to full")
    if not is_full_trigger("third-party/CMakeLists.txt"):
        failures.append("subdirectory CMakeLists.txt must fail closed to full")
    if not is_full_trigger("components/edge_mgmt/cmake/flags.cmake"):
        failures.append("*.cmake must fail closed to full")
    if is_full_trigger("domain/common/src/domain_common.c"):
        failures.append("ordinary source change must not trigger full")
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(tmp, "build.ninja"), "w", encoding="utf-8") as fh:
            fh.write(
                "build CMakeFiles/libx.dir/src/x.c.o: C_COMPILER src/x.c\n"
                "build liblibx.a: STATIC_LIBRARY CMakeFiles/libx.dir/src/x.c.o\n"
                "build test_a: C_EXECUTABLE CMakeFiles/test_a.dir/tests/test_a.c.o liblibx.a\n"
                "build CMakeFiles/test_a.dir/tests/test_a.c.o: C_COMPILER tests/test_a.c\n")
        ngraph = graph_from_ninja(tmp, tmp)
        if ngraph.owners.get("src/x.c") != {"libx"}:
            failures.append(f"ninja .o owner overwritten: {ngraph.owners}")
        if "libx" not in ngraph.links.get("test_a", set()):
            failures.append(f"ninja link edge test_a->libx missing: {ngraph.links}")
    with tempfile.TemporaryDirectory() as tmp:
        profile = os.path.join(tmp, "targets/iems/mappings/profiles")
        os.makedirs(profile)
        open(os.path.join(profile, "acme_bms.yaml"), "w").close()
        guards = select_guards(tmp, ["targets/iems/mappings/profiles/acme_bms.yaml",
                                     "tools/nd.py", "docs/architecture/SECONDARY-DEV.md"])
        deleted = select_guards(tmp, ["targets/iems/mappings/profiles/gone.yaml"])
        if deleted:
            failures.append(f"deleted profile must skip hx validate: {sorted(deleted)}")
        domain_guards = select_guards(tmp, [
            "catalog/seeds/basestation-energy-pack/manifest.json",
            "docs/domain-pack-spec-v1.md",
        ])
        if "check_domain_pack" not in domain_guards:
            failures.append(
                f"domain pack paths must select check_domain_pack: {sorted(domain_guards)}")
    if len(guards) != 3:
        failures.append(f"guard mapping selected {sorted(guards)}, expected 3")
    if fallback_tests(".", ["tests/test_foo.c"], {"test_foo": "test_foo"}) != {"test_foo"}:
        failures.append("changed test source must select itself")
    if failures:
        for failure in failures:
            print(f"❌ [AFFECTED_SELFTEST] {failure}", file=sys.stderr)
        return 1
    print("✅ [AFFECTED_SELFTEST] closure, fail-closed triggers, guard map, "
          "test self-selection")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--affected", action="store_true",
                        help="select affected tests/guards (the default mode)")
    parser.add_argument("--base", default=None,
                        help="base ref for git diff <base>...HEAD (plus worktree)")
    parser.add_argument("--build-dir", default="build")
    parser.add_argument("--root", default=".")
    parser.add_argument("--changed-file", action="append", default=[],
                        help="override git changed-file detection (repeatable)")
    parser.add_argument("--list-only", action="store_true",
                        help="print the selection, run nothing")
    parser.add_argument("--json", action="store_true", help="machine-readable summary")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()

    root = os.path.abspath(args.root)
    build = args.build_dir
    if build and not os.path.isabs(build):
        build = os.path.join(root, build)
    changed = sorted(set(args.changed_file)) or changed_files(root, args.base)
    started = time.time()
    selected, all_tests, mode, _reasons = select_tests(root, build, changed)
    guards = select_guards(root, changed)
    summary = {
        "changed_files": changed,
        "mode": mode,
        "selected_tests": sorted(selected),
        "total_tests": len(all_tests),
        "guards": sorted(guards),
    }
    if args.json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"[AFFECTED] {len(changed)} changed file(s), mode={mode}")
        for path in changed:
            print(f"  changed: {path}")
        print(f"[AFFECTED] tests {len(selected)}/{len(all_tests)} selected, "
              f"{len(guards)} guard(s)")
        for name in sorted(selected):
            print(f"  test: {name}")
        for label in sorted(guards):
            print(f"  guard: {label}")
    if args.list_only:
        return 0
    rc = execute(root, build, selected, guards)
    print(f"[AFFECTED] {'PASS' if rc == 0 else 'FAIL'} in {time.time() - started:.1f}s "
          f"({len(selected)}/{len(all_tests)} tests, {len(guards)} guards)")
    return rc


if __name__ == "__main__":
    sys.exit(main())
