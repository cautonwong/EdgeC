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
the legacy identifiers, and it tokenizes the (comment/preprocessor-stripped)
source to find every top-level function definition, including multi-line and
K&R-style headers, then requires the name to be on an explicit allowlist:
unregistered definitions fail, and stale allowlist entries fail too.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from c_source_scan import strip_comments

GUARD_NAME = "SLAVE_ENGINE_WRITE_ACL"
TARGET = os.path.join("components", "edge_io", "src", "engines", "slave_engine.c")
# Identifiers that carry a write-authorization decision into the engine.
AUTH_IDENT = re.compile(
    r"\b\w*(?:is_write_allowed|write_allowed|authorize_write|can_write|"
    r"write_permitted|write_acl)\w*\b"
)

# Every top-level function definition currently in slave_engine.c. A renamed
# write gate of any return type/parameter list fails until registered here; a
# stale entry (function deleted) also fails, so this list cannot drift silently.
FUNCTION_ALLOWLIST = frozenset({
    "_rx_acc_consume",
    "_slave_io_cb",
    "_slave_on_timer",
    "_slave_attach",
    "_slave_close_cb",
    "_slave_detach",
    "_slave_run_command",
    "_slave_set_guard",
    "_slave_set_source",
    "engine_create_slave",
    "engine_slave_add_protocol",
})

# Keywords/type words that must never be mistaken for a function name.
NOT_A_FUNCTION = frozenset({
    "if", "else", "for", "while", "switch", "case", "return", "sizeof",
    "struct", "union", "enum", "typedef", "static", "inline", "const",
    "volatile", "extern", "register", "auto", "signed", "unsigned", "long",
    "short", "int", "char", "float", "double", "void", "bool", "_Bool",
})


def _strip_preprocessor(text):
    """Blank preprocessor directives (including `\\` continuations)."""
    lines = []
    skipping = False
    for line in text.splitlines():
        if skipping:
            skipping = line.rstrip().endswith("\\")
            lines.append("")
            continue
        if line.lstrip().startswith("#"):
            skipping = line.rstrip().endswith("\\")
            lines.append("")
            continue
        lines.append(line)
    return "\n".join(lines)


def _tokens(text):
    """(kind, text, line) tokens; strings/chars are skipped so braces inside them
    never affect the top-level brace depth."""
    tokens = []
    index = 0
    line = 1
    while index < len(text):
        char = text[index]
        if char == "\n":
            line += 1
            index += 1
        elif char.isspace():
            index += 1
        elif char in "\"'":
            quote = char
            index += 1
            while index < len(text):
                if text[index] == "\\":
                    index += 2
                    continue
                if text[index] == quote:
                    index += 1
                    break
                if text[index] == "\n":
                    line += 1
                index += 1
        elif char.isalpha() or char == "_":
            end = index + 1
            while end < len(text) and (text[end].isalnum() or text[end] == "_"):
                end += 1
            tokens.append(("ident", text[index:end], line))
            index = end
        elif char.isdigit():
            end = index + 1
            while end < len(text) and (text[end].isalnum() or text[end] in ".xX"):
                end += 1
            tokens.append(("number", text[index:end], line))
            index = end
        else:
            tokens.append(("punct", char, line))
            index += 1
    return tokens


def _matching_paren(tokens, open_index):
    depth = 0
    for index in range(open_index, len(tokens)):
        kind, text, _line = tokens[index]
        if kind != "punct":
            continue
        if text == "(":
            depth += 1
        elif text == ")":
            depth -= 1
            if depth == 0:
                return index
    return None


def _definition_before_brace(tokens, start, brace_index):
    """Last function-like declarator in tokens[start:brace_index], or None.

    A definition's `{` is preceded by `)` (ANSI) or `;` (K&R parameter or
    attribute lines); struct/union/enum bodies and `= { ... }` initializers are
    preceded by something else and are ignored.
    """
    if brace_index == 0:
        return None
    prev_kind, prev_text, _ = tokens[brace_index - 1]
    if prev_kind != "punct" or prev_text not in (")", ";"):
        return None
    candidate = None
    for index in range(start, brace_index):
        kind, text, line = tokens[index]
        if kind != "ident" or text in NOT_A_FUNCTION:
            continue
        if index + 1 >= brace_index or tokens[index + 1][:2] != ("punct", "("):
            continue
        if index == 0:
            continue
        before = tokens[index - 1]
        if not (before[0] == "ident" or (before[0] == "punct" and before[1] == "*")):
            continue
        close = _matching_paren(tokens, index + 1)
        if close is None or close >= brace_index:
            continue
        if any(t[0] == "punct" and t[1] == "=" for t in tokens[close + 1:brace_index]):
            continue
        candidate = (text, line)
    return candidate


def function_definitions(source):
    tokens = _tokens(_strip_preprocessor(strip_comments(source)))
    definitions = []
    depth = 0
    segment_start = 0
    for index, (kind, text, _line) in enumerate(tokens):
        if kind != "punct":
            continue
        if text == "{":
            if depth == 0:
                candidate = _definition_before_brace(tokens, segment_start, index)
                if candidate:
                    definitions.append(candidate)
                depth = 1
            else:
                depth += 1
        elif text == "}" and depth > 0:
            depth -= 1
            if depth == 0:
                segment_start = index + 1
    return definitions


def check(root):
    path = os.path.join(root, TARGET)
    if not os.path.exists(path):
        return [f"{TARGET}: target missing; update this guard if the slave engine moved"]
    with open(path, encoding="utf-8", errors="replace") as handle:
        source = strip_comments(handle.read())

    violations = []
    for idx, line in enumerate(source.splitlines(), 1):
        match = AUTH_IDENT.search(line)
        if match:
            violations.append(
                f"{TARGET}:{idx}: `{match.group(0)}` in the slave engine; per-point "
                "write authorization belongs in the protocol driver ACL or the product "
                "accept port (D-20)"
            )

    definitions = function_definitions(source)
    for name, line in definitions:
        if name not in FUNCTION_ALLOWLIST:
            violations.append(
                f"{TARGET}:{line}: unregistered function definition `{name}`; the slave "
                "engine is transport-only. Register the function in this guard's "
                "allowlist only if it carries no write-authorization decision (D-20)"
            )
    for name in sorted(FUNCTION_ALLOWLIST - {name for name, _line in definitions}):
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
