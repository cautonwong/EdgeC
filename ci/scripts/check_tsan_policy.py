#!/usr/bin/env python3
"""check_tsan_policy.py - TSan must fail closed unless a named test is exempt.

The shared test environment in tests/CMakeLists.txt must run TSan with
``halt_on_error=1:exitcode=66`` plus the global ``ci/tsan.supp`` suppression
file so a data race turns the test red instead of being reported and ignored
while SQLite/third-party noise is filtered by a reviewed, narrow allowlist.
Any ``TSAN_OPTIONS`` containing ``halt_on_error=0`` or ``exitcode=0`` fails
unless the enclosing ``set_tests_properties(<name> ...)`` names only tests
recorded in EXEMPT_TESTS below (with the reason); every fail-closed
``TSAN_OPTIONS`` must also carry the canonical suppression path. Exemptions
are therefore bound to concrete test names, never a blanket file allowlist.
"""

import argparse
import os
import re
import sys

MARKER = "TSAN_POLICY_VIOLATION"
DEFAULT_VAR = "EDGE_TEST_ENV"
REQUIRED_SUPPRESSIONS = "${CMAKE_SOURCE_DIR}/ci/tsan.supp"
TSAN_OPT_RE = re.compile(r'TSAN_OPTIONS=([^"\'\s)]+)')
COMMAND_RE = re.compile(r"\b(set_tests_properties|list)\s*\(")
TOKEN_RE = re.compile(r'"[^"]*"|\S+')

# The only named fail-open exemptions: Cyclone DDS third-party socket/teardown
# races outside this repository. Keep the rationale terse; the CMake call site
# carries the full comment with the 豁免登记 marker.
EXEMPT_TESTS = {
    "test_datahub_dds_mesh": "Cyclone DDS third-party socket/teardown race",
    "test_dds_qos_matrix": "Cyclone DDS third-party teardown race",
}


def strip_cmake_comments(text):
    """Blank out CMake comments while preserving offsets and newlines."""
    chars = list(text)
    in_string = False
    i = 0
    while i < len(text):
        c = text[i]
        if c == '"' and (i == 0 or text[i - 1] != "\\"):
            in_string = not in_string
        elif c == "#" and not in_string:
            end = text.find("\n", i)
            if end == -1:
                end = len(text)
            for k in range(i, end):
                chars[k] = " "
            i = end
            continue
        i += 1
    return "".join(chars)


def command_spans(text):
    """Balanced command spans: (start, end, kind, body)."""
    spans = []
    for match in COMMAND_RE.finditer(text):
        i = match.end()
        depth = 1
        while i < len(text) and depth:
            if text[i] == "(":
                depth += 1
            elif text[i] == ")":
                depth -= 1
            i += 1
        body = text[match.end():i - 1]
        spans.append((match.start(), i, match.group(1), body))
    return spans


def parse_options(raw):
    options = {}
    for part in raw.split(":"):
        if "=" in part:
            key, value = part.split("=", 1)
            options[key] = value
    return options


def parse_names(body):
    tokens = [token.strip('"') for token in TOKEN_RE.findall(body)]
    if not tokens:
        return []
    lowered = [token.upper() for token in tokens]
    if "PROPERTIES" in lowered:
        return tokens[:lowered.index("PROPERTIES")]
    return []


def is_default_list(body):
    tokens = [token.strip('"') for token in TOKEN_RE.findall(body)]
    return len(tokens) >= 2 and tokens[0].upper() == "APPEND" and tokens[1] == DEFAULT_VAR


def scan_file(path, rel, violations):
    with open(path, encoding="utf-8", errors="replace") as handle:
        raw = handle.read()
    text = strip_cmake_comments(raw)
    spans = command_spans(text)
    occurrences = 0
    defaults = 0
    exemptions = 0
    for match in TSAN_OPT_RE.finditer(text):
        occurrences += 1
        offset = match.start()
        line_no = text.count("\n", 0, offset) + 1
        options = parse_options(match.group(1))
        fail_open = options.get("halt_on_error") == "0" or options.get("exitcode") == "0"
        enclosing = None
        for span in spans:
            if span[0] <= offset < span[1]:
                enclosing = span
                break
        names = []
        default_entry = False
        if enclosing is not None:
            kind, body = enclosing[2], enclosing[3]
            if kind == "set_tests_properties":
                names = parse_names(body)
            elif kind == "list" and is_default_list(body):
                default_entry = True
        fail_closed = (
            not fail_open
            and options.get("halt_on_error") == "1"
            and options.get("exitcode") == "66"
        )
        context = (
            "tests=" + ",".join(names)
            if names else ("default" if default_entry else "unattributed")
        )
        if fail_closed:
            if options.get("suppressions") != REQUIRED_SUPPRESSIONS:
                violations.append(
                    f"{MARKER}: {rel}:{line_no}: fail-closed TSAN_OPTIONS missing "
                    f"suppressions={REQUIRED_SUPPRESSIONS} for {context}: "
                    f"TSAN_OPTIONS={match.group(1)}"
                )
            elif default_entry:
                defaults += 1
        if fail_open:
            exempt = bool(names) and all(name in EXEMPT_TESTS for name in names)
            if exempt:
                exemptions += 1
                continue
            violations.append(
                f"{MARKER}: {rel}:{line_no}: fail-open TSAN_OPTIONS "
                f"(halt_on_error=0 or exitcode=0) for {context}: TSAN_OPTIONS={match.group(1)}"
            )
    return occurrences, defaults, exemptions


def check(root):
    violations = []
    files = []
    default_cmake = os.path.join(root, "tests", "CMakeLists.txt")
    if not os.path.isfile(default_cmake):
        violations.append(
            f"{MARKER}: tests/CMakeLists.txt is missing; cannot verify the shared TSan policy"
        )
    else:
        files.append(default_cmake)
    suites_dir = os.path.join(root, "tests", "suites")
    if os.path.isdir(suites_dir):
        for name in sorted(os.listdir(suites_dir)):
            if name.endswith(".cmake"):
                files.append(os.path.join(suites_dir, name))

    occurrences = 0
    defaults = 0
    exemptions = 0
    for path in files:
        rel = os.path.relpath(path, root).replace("\\", "/")
        count, default_count, exempt_count = scan_file(path, rel, violations)
        occurrences += count
        defaults += default_count
        exemptions += exempt_count

    if not violations and defaults == 0:
        violations.append(
            f"{MARKER}: no fail-closed default in {DEFAULT_VAR}: the shared "
            "add_edge_test TSan policy must contain "
            "TSAN_OPTIONS=halt_on_error=1:...:exitcode=66:suppressions="
            f"{REQUIRED_SUPPRESSIONS}"
        )
    return violations, occurrences, defaults, exemptions, len(files)


def main():
    parser = argparse.ArgumentParser(description="TSan fail-closed policy guard")
    parser.add_argument("--root", default=".", help="Repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    violations, occurrences, defaults, exemptions, files = check(root)
    if violations:
        print(f"❌ [TSAN_POLICY] {len(violations)} violation(s):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print(
        f"✅ [TSAN_POLICY] {occurrences} TSAN_OPTIONS occurrence(s) in {files} file(s), "
        f"{defaults} fail-closed default(s), {exemptions} registered exemption(s) "
        f"({', '.join(sorted(EXEMPT_TESTS))})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
