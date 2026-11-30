#!/usr/bin/env python3
"""D-20: the slave engine is transport; per-point write authorization is not its job.

`slave_engine.c` used to expose `_slave_is_write_allowed(tag_id)`: it ignored the
tag, returned true, and ran after the driver's response was already sent. It was
an always-open gate on a path no production driver uses (all production slave
drivers are request-native). Authorization must sit where a denial can still be
encoded in the response: the protocol driver's per-point ACL (698 Class 20) or
the product `accept*` port, which returns EDGE_SLAVE_SRC_DENIED before the
response is built.

This guard keeps the engine from growing a write-ACL decision again. It checks
the legacy identifiers and the `static bool fn(uint32_t)` shape, and it also
requires every top-level function definition in `slave_engine.c` to be on an
explicit allowlist: a renamed gate with any return type/parameter list fails
until the new definition is registered here, and stale allowlist entries fail
too (so deleting a function cannot silently widen the allowlist).
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from c_source_scan import strip_comments

GUARD_NAME = "SLAVE_ENGINE_WRITE_ACL"
TARGET = os.path.join("modules", "edge_io", "src", "engines", "slave_engine.c")
# Identifiers that carry a write-authorization decision into the engine.
AUTH_IDENT = re.compile(
    r"\b\w*(?:is_write_allowed|write_allowed|authorize_write|can_write|"
    r"write_permitted|write_acl)\w*\b"
)
# The old hook's shape: a boolean decision keyed only by a uint32 tag.
TAG_BOOL_FN = re.compile(r"\bstatic\s+bool\s+(\w+)\s*\(\s*uint32_t\b")

# Every top-level function definition currently in slave_engine.c. A renamed
# write gate of any return type/parameter list is unregistered and fails; a
# stale entry (function deleted) also fails, so this list cannot drift silently.
FUNCTION_ALLOWLIST = frozenset({
    "_slave_io_cb",
    "_slave_on_timer",
    "_slave_attach",
    "_slave_close_cb",
    "_slave_detach",
    "_slave_run_command",
    "_slave_set_source",
    "engine_create_slave",
    "engine_slave_add_protocol",
})


def kr_definitions(source):
    """K&R-style definitions: a header ending in `)` + declaration lines + `{`.

    Any indentation is accepted for the header and declarations; declaration
    lines are consecutive `;`-terminated lines (parameter declarations or
    attributes such as `__attribute__((unused));`), separated by blank lines.
    ANSI definitions (header followed directly by `{`) are not matched.
    Returns (line_number, function_name) pairs.
    """
    lines = ["" if line.lstrip().startswith("#") else line for line in source.splitlines()]
    header = re.compile(
        r"^(?:static\s+)?(?:inline\s+)?[A-Za-z_][A-Za-z0-9_ \t*]*\s+\**"
        r"([A-Za-z_]\w*)\s*\([^(){};]*\)\s*$"
    )
    found = []
    for index, raw in enumerate(lines):
        line = raw.strip()
        if not line or line.endswith(";") or not line.endswith(")"):
            continue
        match = header.match(line)
        if not match:
            continue
        cursor = index + 1
        declarations = 0
        while cursor < len(lines):
            candidate = lines[cursor].strip()
            if not candidate:
                cursor += 1
                continue
            if candidate.endswith(";"):
                declarations += 1
                cursor += 1
                continue
            break
        if declarations == 0 or cursor >= len(lines):
            continue
        if lines[cursor].lstrip().startswith("{"):
            found.append((index + 1, match.group(1)))
    return found


def function_definitions(source):
    """Names of top-level function definitions (static/inline/any return type).

    `source` must already have comments stripped. Braced initializers (=) and
    struct/union/enum bodies have no preceding `)` header and are skipped.
    """
    text = "\n".join(
        "" if line.lstrip().startswith("#") else line for line in source.splitlines()
    )
    definitions = []
    index = 0
    depth = 0
    header_start = 0
    while index < len(text):
        char = text[index]
        if char == "{":
            if depth == 0:
                header = text[header_start:index]
                if ")" in header and "=" not in header:
                    match = re.search(r"([A-Za-z_]\w*)\s*\([^{};]*\)\s*$", header.strip(), re.S)
                    if match:
                        definitions.append(match.group(1))
            depth += 1
        elif char == "}":
            depth = max(0, depth - 1)
            if depth == 0:
                header_start = index + 1
        elif char == ";" and depth == 0:
            header_start = index + 1
        index += 1
    return definitions


def check(root):
    path = os.path.join(root, TARGET)
    if not os.path.exists(path):
        return [f"{TARGET}: target missing; update this guard if the slave engine moved"]
    with open(path, encoding="utf-8", errors="replace") as handle:
        source = strip_comments(handle.read())
    lines = source.splitlines()

    violations = []
    for idx, line in enumerate(lines, 1):
        match = AUTH_IDENT.search(line)
        if match:
            violations.append(
                f"{TARGET}:{idx}: `{match.group(0)}` in the slave engine; per-point "
                "write authorization belongs in the protocol driver ACL or the product "
                "accept port (D-20)"
            )
            continue
        match = TAG_BOOL_FN.search(line)
        if match:
            violations.append(
                f"{TARGET}:{idx}: static bool {match.group(1)}(uint32_t) in the slave "
                "engine; the engine is transport-only, authorize before the response "
                "in the driver ACL or product accept port (D-20)"
            )

    definitions = function_definitions(source)
    for name in definitions:
        if name not in FUNCTION_ALLOWLIST:
            violations.append(
                f"{TARGET}: unregistered function definition `{name}`; the slave engine "
                "is transport-only. Register the function in this guard's allowlist only "
                "if it carries no write-authorization decision (D-20)"
            )
    for lineno, name in kr_definitions(source):
        violations.append(
            f"{TARGET}:{lineno}: K&R-style function definition `{name}`; the slave "
            "engine is transport-only and must use prototype-style definitions (D-20)"
        )
    for name in sorted(FUNCTION_ALLOWLIST - set(definitions)):
        violations.append(
            f"{TARGET}: allowlist entry `{name}` not found; remove the stale entry or "
            "update this guard if the function moved (D-20)"
        )
    return violations


def main():
    parser = argparse.ArgumentParser(description="Slave engine write-ACL boundary guard")
    parser.add_argument("--root", required=True)
    args = parser.parse_args()

    violations = check(args.root)
    if violations:
        print(f"❌ [{GUARD_NAME}] {len(violations)} violation(s):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print(f"✅ [{GUARD_NAME}] slave engine is transport-only")
    return 0


if __name__ == "__main__":
    sys.exit(main())
