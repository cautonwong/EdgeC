#!/usr/bin/env python3
"""IEMS command egress guard: bus writes and raw IO leave through the allowed doors.

The aggregate boundary guard's WRITE_PATH rule only scans cmd/ and only the
`edge_api_write_tag(` spelling, so an adapter or a new `_ex`/raw-io caller can
reach the bus without review (P1-08a c1). This guard scans every git-tracked .c
file with comments and string literals blanked, and allows each egress symbol
only in the exact repository-relative paths listed in RULES. A file that defines
an egress symbol is the port implementation itself, not an egress caller, so its
definitions and internal delegation are not hits.

--selftest replays the negative cases in memory: a new `_ex` caller under
adapters/, a new raw-io caller under cmd/, and a write_tag caller outside the
REST adapter must each be rejected, while whitelisted callers, definitions and
comment/string mentions must pass.
"""

import argparse
import os
import subprocess
import sys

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

SELFTEST_FILES = {
    "cmd/iems/iems_execution_adapter.c": (
        "int execute_write(unsigned native_id, double value) {\n"
        '    return edge_api_write_tag_ex(0, "ModbusRTU", 1, native_id, value, NULL, 0, NULL);\n'
        "}\n"
    ),
    "adapters/rest_api/src/rest_server.c": (
        "int rest_write_tag(unsigned tag_id, double value) {\n"
        '    return edge_api_write_tag(0, "ModbusRTU", 1, tag_id, value, NULL, NULL);\n'
        "}\n"
        "\n"
        "int rest_raw_io(void *tx) {\n"
        "    return edge_api_raw_io(0, tx, NULL);\n"
        "}\n"
    ),
    "cmd/dcu/dcu_node.c": (
        "int dcu_raw_io(void *tx) {\n"
        "    return edge_api_raw_io(1, tx, NULL);\n"
        "}\n"
    ),
    "cmd/iems/notes.c": (
        '/* edge_api_write_tag(0, "ModbusRTU", 1, 2, 3.0, NULL, NULL); */\n'
        'const char *egress_note = "edge_api_raw_io(0, tx, NULL);";\n'
    ),
    "modules/edge_api/src/edge_api.c": (
        "int edge_api_write_tag_ex(int bus_id, const char *protocol, unsigned slave_id,\n"
        "                          unsigned native_id, double value, const char *desc,\n"
        "                          unsigned desc_len, void *cb) {\n"
        "    (void)bus_id; (void)protocol; (void)slave_id; (void)native_id;\n"
        "    (void)value; (void)desc; (void)desc_len; (void)cb;\n"
        "    return 0;\n"
        "}\n"
        "\n"
        "int edge_api_write_tag(int bus_id, const char *protocol, unsigned slave_id,\n"
        "                       unsigned native_id, double value, const char *desc,\n"
        "                       unsigned desc_len, void *cb) {\n"
        "    return edge_api_write_tag_ex(bus_id, protocol, slave_id, native_id, value,\n"
        "                                 desc, desc_len, cb);\n"
        "}\n"
        "\n"
        "int edge_api_raw_io(int bus_id, void *tx_buf, void *cb) {\n"
        "    (void)bus_id; (void)tx_buf; (void)cb;\n"
        "    return 0;\n"
        "}\n"
    ),
}

SELFTEST_EXPECTED_PASSES = [
    "PASS edge_api_write_tag_ex cmd/iems/iems_execution_adapter.c:2",
    "PASS edge_api_write_tag adapters/rest_api/src/rest_server.c:2",
    "PASS edge_api_raw_io adapters/rest_api/src/rest_server.c:6",
    "PASS edge_api_raw_io cmd/dcu/dcu_node.c:2",
]

SELFTEST_MUTATIONS = [
    (
        "write_tag_ex_in_adapters",
        "adapters/rest_api/src/new_endpoint.c",
        'void rest_endpoint(void) {\n'
        '    edge_api_write_tag_ex(0, "ModbusRTU", 1, 2, 3.0, NULL, 0, NULL);\n'
        "}\n",
        "FAIL edge_api_write_tag_ex adapters/rest_api/src/new_endpoint.c:2",
    ),
    (
        "raw_io_in_cmd",
        "cmd/iems/cmd_path.c",
        "void command_path(void *tx) {\n"
        "    edge_api_raw_io(0, tx, NULL);\n"
        "}\n",
        "FAIL edge_api_raw_io cmd/iems/cmd_path.c:2",
    ),
    (
        "write_tag_outside_rest",
        "cmd/dcu/writer.c",
        'void dcu_write(unsigned tag_id, double value) {\n'
        '    edge_api_write_tag(0, "ModbusRTU", 1, tag_id, value, NULL, NULL);\n'
        "}\n",
        "FAIL edge_api_write_tag cmd/dcu/writer.c:2",
    ),
]


def scan_text(text):
    """RED: rule engine not implemented yet, so every file looks clean."""
    return []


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


def print_rules():
    print("IEMS_COMMAND_EGRESS rules (exact repository-relative paths):")
    for symbol, allowed in RULES:
        print(f"  {symbol}: {', '.join(sorted(allowed))}")


def run_selftest():
    passes, failures = check_files(list(SELFTEST_FILES.items()))
    lines = render(passes, failures)
    missing = [expected for expected in SELFTEST_EXPECTED_PASSES if expected not in lines]
    if failures or missing or len(passes) != len(SELFTEST_EXPECTED_PASSES):
        print("SELFTEST FAIL baseline is not rc=0 with the 4 whitelisted call sites:")
        for line in lines:
            print(f"  {line}")
        for expected in missing:
            print(f"  missing {expected}")
        return 1
    print(f"SELFTEST PASS baseline rc=0 ({len(passes)} whitelisted call sites)")
    failed = 0
    for name, rel, text, expected in SELFTEST_MUTATIONS:
        candidate = dict(SELFTEST_FILES)
        candidate[rel] = text
        mutation_passes, mutation_failures = check_files(list(candidate.items()))
        lines = render(mutation_passes, mutation_failures)
        if expected in lines:
            print(f"SELFTEST PASS mutation={name} rc=1 {expected}")
        else:
            failed += 1
            print(f"SELFTEST FAIL mutation={name} expected {expected!r}, got {lines}")
    if failed:
        print(f"SELFTEST FAIL {failed}/{len(SELFTEST_MUTATIONS)} negative cases were not rejected")
        return 1
    print(
        f"SELFTEST PASS {len(SELFTEST_MUTATIONS)}/{len(SELFTEST_MUTATIONS)} "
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
