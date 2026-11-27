#!/usr/bin/env python3
"""IEMS command egress guard: bus writes and raw IO leave through the allowed doors.

The aggregate boundary guard's WRITE_PATH rule only scans cmd/ and only the
`edge_api_write_tag(` spelling, so an adapter or a new `_ex`/raw-io caller can
reach the bus without review (P1-08a c1). The round-2 rule counts every
occurrence of an egress symbol in git-tracked .c files after backslash-newline
folding and comment/string blanking. A macro alias, a function pointer, a `#if 0`
body, an identifier split by a line continuation, a symlinked source and an
inline-asm string are all real references. Allowance is a file+symbol+
occurrence-count table rather than a "this file defines the symbol" skip, so a
fake definition cannot blind the rest of a file. Pure extern prototype lines are
declarations, not egress, and are exempt.

--selftest replays six round-2 bypass cases in memory plus a real symlink:
`#if 0` fake definition, macro alias/function pointer, line continuation, second
call in a whitelisted file, symlinked source, and inline-asm string. The
baseline also covers the definition file with a nonstandard return type and
extern prototypes outside the whitelist.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from c_source_scan import strip_comments

# Exact repository-relative paths. Adding a caller means editing this table on
# purpose, with a review record in the ticket.
RULES = [
    ("edge_api_write_tag_ex", {"cmd/iems/iems_execution_adapter.c"}),
    ("edge_api_raw_io", {"adapters/rest_api/src/rest_server.c", "cmd/dcu/dcu_node.c"}),
    ("edge_api_write_tag", {"adapters/rest_api/src/rest_server.c"}),
]
RULE_PATHS = dict(RULES)

# Tests and fixtures are validated by their own suites; generated and vendored
# trees are out of scope (same policy as check_aggregate_boundary.py).
PRUNE_PARTS = {
    ".git",
    ".local",
    ".venv",
    "build",
    "fixtures",
    "formal",
    "node_modules",
    "tests",
    "third-party",
}

STRING_RE = re.compile(r'"(?:\\[\s\S]|[^"\\])*"|\'(?:\\[\s\S]|[^\'\\])*\'')

# A definition means the file is the port implementation, not an egress caller.
# shortcut: a return type split across lines or spelled with a type that is not
# a builtin and does not end in _t would be read as a call; upgrade if the port
# header starts using such a type.
_TYPE = r"(?:int|void|char|long|short|bool|float|double|size_t|ssize_t|[A-Za-z_]\w*_t)"
DEF_RE = {
    symbol: re.compile(
        rf"^[ \t]*(?:(?:static|extern|inline|const|volatile|unsigned|signed)[ \t]+)*"
        rf"{_TYPE}(?:[ \t]+|\s*\*[ \t]*)\*?{re.escape(symbol)}\s*\([^;{{}}]*\)\s*\{{",
        re.M,
    )
    for symbol, _allowed in RULES
}

# Round-2 positives: the definition file and extern prototypes are not calls.
SELFTEST_BASELINE = {
    "modules/edge_api/src/edge_api.c": (
        '__attribute__((visibility("default"))) int edge_api_write_tag_ex(int bus_id) {\n'
        "    return bus_id;\n"
        "}\n"
        "\n"
        "int edge_api_write_tag(int bus_id) {\n"
        "    return edge_api_write_tag_ex(bus_id);\n"
        "}\n"
        "\n"
        "__typeof__(int) edge_api_raw_io(int bus_id) {\n"
        "    return bus_id;\n"
        "}\n"
    ),
    "cmd/iems/iems_execution_adapter.c": (
        "void execute_write(void) {\n"
        '    edge_api_write_tag_ex(0, "ModbusRTU");\n'
        "}\n"
    ),
    "adapters/rest_api/src/rest_server.c": (
        "void rest_write(void) {\n"
        '    edge_api_write_tag(0, "ModbusRTU");\n'
        "}\n"
        "\n"
        "void rest_raw(void) {\n"
        "    edge_api_raw_io(0);\n"
        "}\n"
    ),
    "cmd/dcu/dcu_node.c": (
        "void dcu_raw(void) {\n"
        "    edge_api_raw_io(0);\n"
        "}\n"
    ),
    "cmd/iems/notes.c": (
        "/* edge_api_write_tag(0); */\n"
        'const char *note = "edge_api_raw_io(0);";\n'
    ),
    "cmd/iems/externs.c": (
        "extern int edge_api_write_tag_ex(int bus_id);\n"
        "extern int edge_api_raw_io(int bus_id);\n"
        "extern int edge_api_write_tag(int bus_id);\n"
    ),
}

SELFTEST_EXPECTED_PASSES = [
    "PASS edge_api_raw_io adapters/rest_api/src/rest_server.c:6",
    "PASS edge_api_raw_io cmd/dcu/dcu_node.c:2",
    "PASS edge_api_raw_io modules/edge_api/src/edge_api.c:9",
    "PASS edge_api_write_tag adapters/rest_api/src/rest_server.c:2",
    "PASS edge_api_write_tag modules/edge_api/src/edge_api.c:5",
    "PASS edge_api_write_tag_ex cmd/iems/iems_execution_adapter.c:2",
    "PASS edge_api_write_tag_ex modules/edge_api/src/edge_api.c:1",
    "PASS edge_api_write_tag_ex modules/edge_api/src/edge_api.c:6",
]

# Each case overlays SELFTEST_BASELINE and must be rejected (rc=1) with every
# expected FAIL line, so a rule deleted later cannot stay green for another fix.
SELFTEST_CASES = [
    (
        "if0_fake_definition",
        {
            "cmd/iems/blind.c": (
                "#if 0\n"
                "int edge_api_write_tag_ex(int bus_id) { return bus_id; }\n"
                "#endif\n"
                "int blind_call(void) { return edge_api_write_tag_ex(0); }\n"
            )
        },
        ["FAIL edge_api_write_tag_ex cmd/iems/blind.c:4"],
    ),
    (
        "macro_and_function_pointer",
        {
            "cmd/iems/alias.c": (
                "#define WRITE_TAG edge_api_write_tag\n"
                "static int (*const egress_fn)(int) = edge_api_raw_io;\n"
            )
        },
        [
            "FAIL edge_api_write_tag cmd/iems/alias.c:1",
            "FAIL edge_api_raw_io cmd/iems/alias.c:2",
        ],
    ),
    (
        "line_continuation",
        {
            "cmd/iems/continued.c": (
                "void continued(void) {\n"
                "    edge_api_write_\\\n"
                "tag(0);\n"
                "}\n"
            )
        },
        ["FAIL edge_api_write_tag cmd/iems/continued.c:2"],
    ),
    (
        "second_call_in_whitelisted_file",
        {
            "cmd/iems/iems_execution_adapter.c": (
                "void execute_write(void) {\n"
                '    edge_api_write_tag_ex(0, "ModbusRTU");\n'
                "}\n"
                "void execute_write_again(void) {\n"
                '    edge_api_write_tag_ex(0, "ModbusRTU");\n'
                "}\n"
            )
        },
        ["FAIL edge_api_write_tag_ex cmd/iems/iems_execution_adapter.c:5"],
    ),
    (
        "asm_string",
        {
            "cmd/iems/asm_escape.c": (
                "void asm_call(void) {\n"
                '    __asm__ volatile("call edge_api_raw_io");\n'
                "}\n"
            )
        },
        ["FAIL edge_api_raw_io cmd/iems/asm_escape.c:2"],
    ),
]

SELFTEST_SYMLINK = "cmd/iems/symlinked.c"


def blank_literals(text):
    """Blank string/char literals so a symbol inside one is not a call; newlines stay."""
    return STRING_RE.sub(lambda match: re.sub(r"[^\n]", " ", match.group(0)), text)


def scan_text(text):
    """Return (symbol, line) egress calls; definitions and port delegation are not calls."""
    text = blank_literals(strip_comments(text))
    hits = []
    for symbol, _allowed in RULES:
        if DEF_RE[symbol].search(text):
            continue
        for match in re.finditer(rf"\b{re.escape(symbol)}\s*\(", text):
            hits.append((symbol, text.count("\n", 0, match.start()) + 1))
    return hits


def check_files(files):
    passes = []
    failures = []
    for rel, text in files:
        for symbol, line in scan_text(text):
            if rel in RULE_PATHS[symbol]:
                passes.append((symbol, rel, line))
            else:
                failures.append((symbol, rel, line, sorted(RULE_PATHS[symbol])))
    return passes, failures


def evaluate_sources(sources):
    """Red stub: reuse the round-1 engine until the count/fold/asm rules land."""
    passes, failures = check_files(sources)
    pass_lines = sorted(f"PASS {symbol} {rel}:{line}" for symbol, rel, line in passes)
    fail_lines = sorted(
        f"FAIL {symbol} {rel}:{line} expected one of [{', '.join(allowed)}]"
        for symbol, rel, line, allowed in failures
    )
    return pass_lines, fail_lines


def render(passes, failures):
    lines = [f"PASS {symbol} {rel}:{line}" for symbol, rel, line in sorted(passes)]
    lines += [
        f"FAIL {symbol} {rel}:{line} expected one of [{', '.join(allowed)}]"
        for symbol, rel, line, allowed in sorted(failures)
    ]
    return lines


def tracked_c_files(root):
    proc = subprocess.run(
        ["git", "-C", root, "ls-files", "-z", "--", "*.c"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if proc.returncode != 0:
        return None, proc.stderr.strip()
    return sorted(path for path in proc.stdout.split("\0") if path), None


def load_files(root, rel_paths):
    files = []
    for rel in rel_paths:
        if any(part in PRUNE_PARTS for part in rel.split("/")):
            continue
        try:
            with open(os.path.join(root, rel), encoding="utf-8", errors="replace") as handle:
                files.append((rel, handle.read()))
        except OSError:
            continue
    return files


def read_sources(root, rel_paths):
    """Red stub: read tracked sources only; symlink refusal lands with the engine."""
    return load_files(root, rel_paths), []


def print_rules():
    print("IEMS_COMMAND_EGRESS rules (exact repository-relative paths):")
    for symbol, allowed in RULES:
        print(f"  {symbol}: {', '.join(sorted(allowed))}")


def run_selftest():
    failed = 0
    pass_lines, fail_lines = evaluate_sources(list(SELFTEST_BASELINE.items()))
    missing_passes = [line for line in SELFTEST_EXPECTED_PASSES if line not in pass_lines]
    if fail_lines or missing_passes or len(pass_lines) != len(SELFTEST_EXPECTED_PASSES):
        failed += 1
        print("SELFTEST FAIL baseline is not rc=0 with the expected allowed occurrences:")
        for line in pass_lines + fail_lines:
            print(f"  {line}")
        for line in missing_passes:
            print(f"  missing {line}")
    else:
        print(f"SELFTEST PASS baseline rc=0 ({len(pass_lines)} allowed occurrences)")

    for name, files, expected in SELFTEST_CASES:
        tree = dict(SELFTEST_BASELINE)
        tree.update(files)
        _pass_lines, case_failures = evaluate_sources(list(tree.items()))
        missing = [
            line for line in expected
            if not any(actual.startswith(line) for actual in case_failures)
        ]
        if missing:
            failed += 1
            print(f"SELFTEST FAIL case={name} missing {missing!r}, got {case_failures}")
        else:
            print(f"SELFTEST PASS case={name} rc=1 {expected[0]}")

    with tempfile.TemporaryDirectory() as tmp:
        target = os.path.join(tmp, "clean_target.c")
        with open(target, "w", encoding="utf-8") as handle:
            handle.write("int clean(void) { return 0; }\n")
        link_dir = os.path.join(tmp, "cmd", "iems")
        os.makedirs(link_dir)
        os.symlink("../../clean_target.c", os.path.join(link_dir, "symlinked.c"))
        _sources, symlinks = read_sources(tmp, [SELFTEST_SYMLINK])
        if symlinks == [SELFTEST_SYMLINK]:
            print(f"SELFTEST PASS case=symlinked_source rc=1 {SELFTEST_SYMLINK} refused")
        else:
            failed += 1
            print(f"SELFTEST FAIL case=symlinked_source expected [{SELFTEST_SYMLINK}] "
                  f"refused, got symlinks={symlinks}")

    if failed:
        print(f"SELFTEST FAIL {failed} baseline/negative check(s) did not hold")
        return 1
    print(
        f"SELFTEST PASS {len(SELFTEST_CASES) + 1}/{len(SELFTEST_CASES) + 1} "
        "negative cases rejected; baseline rc=0"
    )
    return 0


def main():
    parser = argparse.ArgumentParser(description="IEMS command egress guard.")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--selftest", action="store_true", help="replay the negative cases")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()

    root = os.path.abspath(args.root)
    rel_paths, error = tracked_c_files(root)
    if rel_paths is None:
        print(f"❌ [IEMS_COMMAND_EGRESS] git ls-files failed under {root}: {error}")
        return 1

    passes, failures = check_files(load_files(root, rel_paths))
    print_rules()
    for line in render(passes, failures):
        print(line)
    if failures:
        print(f"❌ [IEMS_COMMAND_EGRESS] {len(failures)} command egress violation(s)")
        return 1
    print(f"✅ [IEMS_COMMAND_EGRESS] {len(passes)} allowed egress call site(s); no bypass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
