#!/usr/bin/env python3
"""IEMS command egress guard: bus writes and raw IO leave through the allowed doors.

The aggregate boundary guard's WRITE_PATH rule only scans cmd/ and only the
`edge_api_write_tag(` spelling, so an adapter or a new `_ex`/raw-io caller can
reach the bus without review (P1-08a c1). This guard counts every occurrence of
an egress symbol in git-tracked .c files after backslash-newline folding and
comment/string blanking. A macro alias, a function pointer, a `#if 0` body, an
identifier split by a line continuation, a symlinked source and an inline-asm
string are all real references. Allowance is the exact file+symbol+occurrence
count table below rather than a "this file defines the symbol" skip, so a fake
definition cannot blind the rest of a file. Pure extern prototype lines are
declarations, not egress, and are exempt.

--selftest replays seven round-2 bypass cases in memory plus a real symlink:
`#if 0` fake definition, macro alias/function pointer, line continuation, second
call in a whitelisted file, symlinked source, inline-asm string, and a
targets/iems call to edge_api_raw_io_ex. The baseline also covers the
definition file with a nonstandard return type and extern prototypes outside
the whitelist.

8005 rule: execution.write_tag with IEMS_TAG_PCS_CONTROL/8005 must sit inside
iems_node_apply_pcs_command; the 8005 pipe_msg_init_scalar publish must sit
inside _iems_node_publish_pcs_control. Tag variables are not resolved statically.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from c_source_scan import strip_comments

# path -> {symbol: allowed occurrence count}. Adding a reference means editing
# this table on purpose, with a review record in the ticket.
ALLOWED_COUNTS = {
    "components/edge_api/src/edge_api.c": {
        # Definition plus the legacy wrapper's internal delegation.
        "edge_api_write_tag_ex": 2,
        "edge_api_write_tag": 1,
        "edge_api_raw_io": 1,
        "edge_api_raw_io_ex": 1,
    },
    "targets/iems/app/iems_execution_adapter.c": {"edge_api_write_tag_ex": 1},
    "infra/uds_rpc/src/rest_server.c": {
        "edge_api_write_tag": 1,
        "edge_api_raw_io_ex": 1,
    },
    "targets/dcu/app/dcu_node.c": {"edge_api_raw_io": 1},
}

SYMBOLS = ("edge_api_raw_io", "edge_api_raw_io_ex", "edge_api_write_tag",
           "edge_api_write_tag_ex")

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

# One declaration statement, no braces and no initializer, is a prototype: it
# binds the name but is not an egress site.
EXTERN_DECL_RE = re.compile(r"^[ \t]*extern\b[^;{}=]*;[ \t]*$")
ASM_RE = re.compile(r"\b(?:__asm__|__asm|asm)\b")

# P5-03b c20: 8005 must have one execution write site and one shadow publisher.
PORT_CALL_RE = re.compile(r"\bexecution\s*\.\s*write_tag\s*\(")
PUBLISH_8005_RE = re.compile(r"\bpipe_msg_init_scalar\s*\([^;]*\bIEMS_TAG_PCS_CONTROL\b")
PCS_TAG_ARGS = ("IEMS_TAG_PCS_CONTROL", "8005")
SINK_FUNC = "iems_node_apply_pcs_command"
PUBLISH_HELPER = "_iems_node_publish_pcs_control"
NODE_FILE = "targets/iems/app/iems_node.c"


def fold_continuations(text):
    """Join backslash-newline pairs; keep a folded-line -> original-line map."""
    folded = []
    origins = []
    pending = ""
    start = 1
    for lineno, line in enumerate(text.split("\n"), 1):
        if not pending:
            start = lineno
        if line.endswith("\\"):
            pending += line[:-1]
            continue
        folded.append(pending + line)
        origins.append(start)
        pending = ""
    if pending:
        folded.append(pending)
        origins.append(start)
    return "\n".join(folded), origins


def blank_literals(text):
    """Blank string/char literals so a symbol inside one is not a reference; newlines stay."""
    return STRING_RE.sub(lambda match: re.sub(r"[^\n]", " ", match.group(0)), text)


def allowed_paths(symbol):
    return sorted(path for path, counts in ALLOWED_COUNTS.items() if symbol in counts)


def symbol_hits(stripped, blanked, origins):
    """Return (symbol, original line) for every egress reference in the file."""
    hits = []
    for index, line in enumerate(blanked.split("\n")):
        if EXTERN_DECL_RE.match(line):
            continue
        for symbol in SYMBOLS:
            for _match in re.finditer(rf"\b{re.escape(symbol)}\b", line):
                hits.append((symbol, origins[index]))
    # The assembler sees inline-asm string text, so a symbol there is a real
    # reference even though ordinary strings are blanked above.
    for literal in STRING_RE.finditer(stripped):
        boundary = max(stripped.rfind(char, 0, literal.start()) for char in ";{}")
        if not ASM_RE.search(stripped, boundary + 1, literal.start()):
            continue
        line = origins[stripped.count("\n", 0, literal.start())]
        for symbol in SYMBOLS:
            for _match in re.finditer(rf"\b{re.escape(symbol)}\b", literal.group(0)):
                hits.append((symbol, line))
    return hits


def body_range(blanked, name):
    """Return (open brace, close brace) offsets of name's definition body."""
    for match in re.finditer(rf"\b{re.escape(name)}\s*\(", blanked):
        depth = 0
        close_paren = -1
        for index in range(match.end() - 1, len(blanked)):
            if blanked[index] == "(":
                depth += 1
            elif blanked[index] == ")":
                depth -= 1
                if depth == 0:
                    close_paren = index
                    break
        if close_paren < 0:
            continue
        index = close_paren + 1
        while index < len(blanked) and blanked[index].isspace():
            index += 1
        if index >= len(blanked) or blanked[index] != "{":
            continue
        depth = 0
        for end in range(index, len(blanked)):
            if blanked[end] == "{":
                depth += 1
            elif blanked[end] == "}":
                depth -= 1
                if depth == 0:
                    return index, end
    return None


def port_tag_argument(blanked, open_paren):
    """Return the fourth call argument (tag) of an execution.write_tag call."""
    depth = 0
    argument = 0
    start = open_paren + 1
    for index in range(open_paren, len(blanked)):
        char = blanked[index]
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
            if depth == 0:
                if argument == 3:
                    return blanked[start:index].strip()
                break
        elif char == "," and depth == 1:
            if argument == 3:
                return blanked[start:index].strip()
            argument += 1
            start = index + 1
    return ""


def check_pcs_sink(rel, stripped, blanked, origins, passes, failures):
    """P5-03b c20: one 8005 execution writer and one shadow publisher."""
    body = body_range(blanked, SINK_FUNC) if rel == NODE_FILE else None
    helper = body_range(blanked, PUBLISH_HELPER) if rel == NODE_FILE else None
    for match in PORT_CALL_RE.finditer(blanked):
        line = origins[blanked.count("\n", 0, match.start())]
        if rel != NODE_FILE:
            failures.append(("execution.write_tag", rel, line,
                             f"only {NODE_FILE} may hold the execution port"))
            continue
        tag = port_tag_argument(blanked, match.end() - 1)
        if tag not in PCS_TAG_ARGS:
            continue  # generic tag-parameter call in iems_node_write_tag
        if body and body[0] <= match.start() <= body[1]:
            passes.append(("execution.write_tag", rel, line))
        else:
            failures.append(("execution.write_tag", rel, line,
                             f"only {SINK_FUNC} may write 8005"))
    for match in PUBLISH_8005_RE.finditer(blanked):
        line = origins[blanked.count("\n", 0, match.start())]
        if helper and helper[0] <= match.start() <= helper[1]:
            passes.append(("IEMS_TAG_PCS_CONTROL", rel, line))
        else:
            failures.append(("IEMS_TAG_PCS_CONTROL", rel, line,
                             f"only {PUBLISH_HELPER} may publish 8005"))
    if rel == NODE_FILE:
        if body is None:
            failures.append(("execution.write_tag", rel, 1, f"{SINK_FUNC} sink is missing"))
        if helper is None:
            failures.append(("IEMS_TAG_PCS_CONTROL", rel, 1,
                             f"{PUBLISH_HELPER} publisher is missing"))


def evaluate_sources(sources):
    """Return (pass lines, fail lines) for [(repository-relative path, text)]."""
    passes = []
    failures = []
    for rel, text in sources:
        folded, origins = fold_continuations(text)
        stripped = strip_comments(folded)
        blanked = blank_literals(stripped)
        counts = {}
        for symbol, line in symbol_hits(stripped, blanked, origins):
            counts[symbol] = counts.get(symbol, 0) + 1
            limit = ALLOWED_COUNTS.get(rel, {}).get(symbol, 0)
            if counts[symbol] <= limit:
                passes.append((symbol, rel, line))
            elif limit:
                failures.append(
                    (symbol, rel, line, f"expected at most {limit} occurrence(s) in this file")
                )
            else:
                failures.append(
                    (symbol, rel, line,
                     f"expected one of [{', '.join(allowed_paths(symbol))}]")
                )
        check_pcs_sink(rel, stripped, blanked, origins, passes, failures)
    return passes, failures


def render(passes, failures, symlinks):
    lines = [f"PASS {symbol} {rel}:{line}" for symbol, rel, line in sorted(passes)]
    lines += [
        f"FAIL {symbol} {rel}:{line} {reason}"
        for symbol, rel, line, reason in sorted(failures)
    ]
    lines += [
        f"FAIL SYMLINK {rel}:1 egress source must not be a symbolic link"
        for rel in sorted(symlinks)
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


def read_sources(root, rel_paths):
    """Read tracked sources; return (sources, symlinked paths). Symlinks fail closed."""
    sources = []
    symlinks = []
    for rel in rel_paths:
        if any(part in PRUNE_PARTS for part in rel.split("/")):
            continue
        path = os.path.join(root, rel)
        if os.path.islink(path):
            symlinks.append(rel)
            continue
        try:
            with open(path, encoding="utf-8", errors="replace") as handle:
                sources.append((rel, handle.read()))
        except OSError:
            continue
    return sources, symlinks


def print_rules():
    print("IEMS_COMMAND_EGRESS rules (file + symbol + allowed occurrences):")
    for rel in sorted(ALLOWED_COUNTS):
        pairs = ", ".join(
            f"{symbol}={count}" for symbol, count in sorted(ALLOWED_COUNTS[rel].items())
        )
        print(f"  {rel}: {pairs}")


# Round-2 positives: the definition file and extern prototypes are not calls.
SELFTEST_BASELINE = {
    "components/edge_api/src/edge_api.c": (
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
        "\n"
        "int edge_api_raw_io_ex(int bus_id) {\n"
        "    return bus_id;\n"
        "}\n"
    ),
    "targets/iems/app/iems_execution_adapter.c": (
        "void execute_write(void) {\n"
        '    edge_api_write_tag_ex(0, "ModbusRTU");\n'
        "}\n"
    ),
    "infra/uds_rpc/src/rest_server.c": (
        "void rest_write(void) {\n"
        '    edge_api_write_tag(0, "ModbusRTU");\n'
        "}\n"
        "\n"
        "void rest_raw(void) {\n"
        "    edge_api_raw_io_ex(0);\n"
        "}\n"
    ),
    "targets/dcu/app/dcu_node.c": (
        "void dcu_raw(void) {\n"
        "    edge_api_raw_io(0);\n"
        "}\n"
    ),
    "targets/iems/app/notes.c": (
        "/* edge_api_write_tag(0); */\n"
        'const char *note = "edge_api_raw_io(0);";\n'
    ),
    "targets/iems/app/externs.c": (
        "extern int edge_api_write_tag_ex(int bus_id);\n"
        "extern int edge_api_raw_io(int bus_id);\n"
        "extern int edge_api_write_tag(int bus_id);\n"
    ),
    "targets/iems/app/iems_node.c": (
        "static void _iems_node_publish_pcs_control(void *node) {\n"
        "    pipe_msg_init_scalar(node, IEMS_TAG_PCS_CONTROL, 0.0, 0);\n"
        "}\n"
        "\n"
        "int iems_node_apply_pcs_command(void *node) {\n"
        "    return node->execution.write_tag(0, 1, 2, IEMS_TAG_PCS_CONTROL, 1.0, \"x\", 0, 0);\n"
        "}\n"
        "\n"
        "int iems_node_write_tag(void *node, uint32_t tag_id) {\n"
        "    return node->execution.write_tag(0, 1, 2, tag_id, 1.0, \"x\", 0, 0);\n"
        "}\n"
    ),
}

SELFTEST_EXPECTED_PASSES = [
    ("execution.write_tag", "targets/iems/app/iems_node.c", 6),
    ("edge_api_raw_io_ex", "infra/uds_rpc/src/rest_server.c", 6),
    ("edge_api_raw_io", "targets/dcu/app/dcu_node.c", 2),
    ("edge_api_raw_io", "components/edge_api/src/edge_api.c", 9),
    ("edge_api_raw_io_ex", "components/edge_api/src/edge_api.c", 13),
    ("edge_api_write_tag", "infra/uds_rpc/src/rest_server.c", 2),
    ("edge_api_write_tag", "components/edge_api/src/edge_api.c", 5),
    ("edge_api_write_tag_ex", "targets/iems/app/iems_execution_adapter.c", 2),
    ("edge_api_write_tag_ex", "components/edge_api/src/edge_api.c", 1),
    ("edge_api_write_tag_ex", "components/edge_api/src/edge_api.c", 6),
    ("IEMS_TAG_PCS_CONTROL", "targets/iems/app/iems_node.c", 2),
]

# Each case overlays SELFTEST_BASELINE and must be rejected (rc=1) with every
# expected FAIL line, so a rule deleted later cannot stay green for another fix.
SELFTEST_CASES = [
    (
        "if0_fake_definition",
        {
            "targets/iems/app/blind.c": (
                "#if 0\n"
                "int edge_api_write_tag_ex(int bus_id) { return bus_id; }\n"
                "#endif\n"
                "int blind_call(void) { return edge_api_write_tag_ex(0); }\n"
            )
        },
        ["FAIL edge_api_write_tag_ex targets/iems/app/blind.c:4"],
    ),
    (
        "macro_and_function_pointer",
        {
            "targets/iems/app/alias.c": (
                "#define WRITE_TAG edge_api_write_tag\n"
                "static int (*const egress_fn)(int) = edge_api_raw_io;\n"
            )
        },
        [
            "FAIL edge_api_write_tag targets/iems/app/alias.c:1",
            "FAIL edge_api_raw_io targets/iems/app/alias.c:2",
        ],
    ),
    (
        "line_continuation",
        {
            "targets/iems/app/continued.c": (
                "void continued(void) {\n"
                "    edge_api_write_\\\n"
                "tag(0);\n"
                "}\n"
            )
        },
        ["FAIL edge_api_write_tag targets/iems/app/continued.c:2"],
    ),
    (
        "second_call_in_whitelisted_file",
        {
            "targets/iems/app/iems_execution_adapter.c": (
                "void execute_write(void) {\n"
                '    edge_api_write_tag_ex(0, "ModbusRTU");\n'
                "}\n"
                "void execute_write_again(void) {\n"
                '    edge_api_write_tag_ex(0, "ModbusRTU");\n'
                "}\n"
            )
        },
        ["FAIL edge_api_write_tag_ex targets/iems/app/iems_execution_adapter.c:5"],
    ),
    (
        "asm_string",
        {
            "targets/iems/app/asm_escape.c": (
                "void asm_call(void) {\n"
                '    __asm__ volatile("call edge_api_raw_io");\n'
                "}\n"
            )
        },
        ["FAIL edge_api_raw_io targets/iems/app/asm_escape.c:2"],
    ),
    (
        # The `_ex` raw-io entry must be whitelisted the same way as the
        # legacy symbol; a targets/ call is egress and fails closed.
        "raw_io_ex_from_target",
        {
            "targets/iems/app/raw_io_ex.c": (
                "void raw_io_ex(void *tx) {\n"
                "    edge_api_raw_io_ex(0, tx, NULL, NULL);\n"
                "}\n"
            )
        },
        ["FAIL edge_api_raw_io_ex targets/iems/app/raw_io_ex.c:2"],
    ),
    (
        # P5-03b c20: the 8005 sink is the only execution.write_tag caller.
        "execution_port_outside_sink",
        {
            "targets/iems/app/rogue.c": (
                "void rogue(struct iems_node_s *node) {\n"
                "    node->execution.write_tag(0, 1, 2, 8005, 1.0, \"ModbusRTU\", NULL, NULL);\n"
                "}\n"
            )
        },
        ["FAIL execution.write_tag targets/iems/app/rogue.c:2"],
    ),
    (
        # P5-03b c20: the 8005 DataHub publish has one publisher function.
        "pcs_publish_outside_helper",
        {
            "targets/iems/app/publisher.c": (
                "void publish(void *msg) {\n"
                "    pipe_msg_init_scalar(msg, IEMS_TAG_PCS_CONTROL, 1.0, 0);\n"
                "}\n"
            )
        },
        ["FAIL IEMS_TAG_PCS_CONTROL targets/iems/app/publisher.c:2"],
    ),
]

SELFTEST_SYMLINK = "targets/iems/app/symlinked.c"


def run_selftest():
    failed = 0
    passes, failures = evaluate_sources(list(SELFTEST_BASELINE.items()))
    missing_passes = [entry for entry in SELFTEST_EXPECTED_PASSES if entry not in passes]
    if failures or missing_passes or len(passes) != len(SELFTEST_EXPECTED_PASSES):
        failed += 1
        print("SELFTEST FAIL baseline is not rc=0 with the expected allowed occurrences:")
        for line in render(passes, failures, []):
            print(f"  {line}")
        for entry in missing_passes:
            print(f"  missing PASS {entry[0]} {entry[1]}:{entry[2]}")
    else:
        print(f"SELFTEST PASS baseline rc=0 ({len(passes)} allowed occurrences)")

    for name, files, expected in SELFTEST_CASES:
        tree = dict(SELFTEST_BASELINE)
        tree.update(files)
        _passes, case_failures = evaluate_sources(list(tree.items()))
        case_lines = render([], case_failures, [])
        missing = [
            line for line in expected
            if not any(actual.startswith(line) for actual in case_lines)
        ]
        if missing:
            failed += 1
            print(f"SELFTEST FAIL case={name} missing {missing!r}, got {case_lines}")
        else:
            print(f"SELFTEST PASS case={name} rc=1 {expected[0]}")

    with tempfile.TemporaryDirectory() as tmp:
        target = os.path.join(tmp, "clean_target.c")
        with open(target, "w", encoding="utf-8") as handle:
            handle.write("int clean(void) { return 0; }\n")
        link_dir = os.path.join(tmp, "targets", "iems", "app")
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

    sources, symlinks = read_sources(root, rel_paths)
    passes, failures = evaluate_sources(sources)
    print_rules()
    for line in render(passes, failures, symlinks):
        print(line)
    if failures or symlinks:
        print(
            f"❌ [IEMS_COMMAND_EGRESS] {len(failures)} command egress violation(s), "
            f"{len(symlinks)} symlinked source(s)"
        )
        return 1
    print(f"✅ [IEMS_COMMAND_EGRESS] {len(passes)} allowed egress occurrence(s); no bypass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
