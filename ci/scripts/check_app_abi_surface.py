#!/usr/bin/env python3
"""Fail when the app host ABI ledger drifts from any recorded surface.

sdk/abi_status.json is the single record of every function in the
sdk/wit/app.v1.wit host interface and where it is wired: C SDK wrapper, host
dispatch status, wasm native symbol, wasm import whitelist, and conformance
vector. A `known_gap` field is a recorded, allowed divergence and prints as a
warning.
"""

import argparse
import json
import os
import re
import sys

LEDGER = "sdk/abi_status.json"
WIT = "sdk/wit/app.v1.wit"
WIT_V2 = "sdk/wit/app.v2.wit"
SPEC_V2 = "sdk/abi/functions.v2.json"
HOST_V2 = "components/edge_app_host/src/app_host_v2.c"
C_SDK = "sdk/c/edge_app_sdk.h"
HOST = "components/edge_app_host/src/app_host_server.c"
WASM_MAIN = "targets/app-host/main.c"
WHITELIST = "components/edge_mgmt/src/edge_wasm_imports.c"
VECTORS = "sdk/conformance/vectors.json"

REQUIRED_FIELDS = ("c_sdk", "host", "wasm_symbol", "whitelist")
# shortcut: surfaces are matched by their current syntax. A table-driven
# dispatch or a renamed symbol array needs these patterns updated with it.
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)
WIT_FN = re.compile(r"^\s*([a-z][a-z0-9-]*):\s*func\(", re.MULTILINE)
C_SDK_FN = re.compile(r"\b(edge_app_(?:point_[a-z0-9_]+|log|now))\s*\(")
HOST_FN = re.compile(r'strcmp\(fn->valuestring,\s*"([^"]+)"\)')
ENV_IMPORT = re.compile(r'\{\s*"env"\s*,\s*"([^"]+)"\s*\}')


def read(root, rel):
    with open(os.path.join(root, rel), "r", encoding="utf-8") as handle:
        return handle.read()


def strip_comments(text):
    return COMMENTS.sub(lambda match: "\n" * match.group(0).count("\n"), text)


def braced_block(text, marker):
    start = text.index("{", text.index(marker))
    depth = 0
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1:index]
    raise ValueError(f"unbalanced braces after {marker!r}")


def parse_wit(root):
    host = braced_block(read(root, WIT), "interface host")
    return {match.group(1) for match in WIT_FN.finditer(host)}


def parse_wit_v2(root):
    """Additive v2 host-v2 names; absent in legacy guard fixtures."""
    path = os.path.join(root, WIT_V2)
    if not os.path.isfile(path):
        return set()
    host = braced_block(read(root, WIT_V2), "interface host-v2")
    return {match.group(1) for match in WIT_FN.finditer(host)}


def parse_v2_spec(root):
    path = os.path.join(root, SPEC_V2)
    if not os.path.isfile(path):
        return None
    document = json.loads(read(root, SPEC_V2))
    functions = document.get("functions")
    if not isinstance(functions, list):
        raise ValueError(f"{SPEC_V2} needs a functions list")
    spec = {}
    for entry in functions:
        if not isinstance(entry, dict):
            raise ValueError(f"{SPEC_V2} has a non-object function entry")
        name = entry.get("name")
        wit = entry.get("wit")
        status = entry.get("status")
        if not isinstance(name, str) or not isinstance(wit, str) or status not in (
            "implemented",
            "not_supported",
        ):
            raise ValueError(f"{SPEC_V2} has an invalid function entry: {entry!r}")
        if wit.replace("-", "_") != name:
            raise ValueError(f"{SPEC_V2} '{name}': wit is {wit!r}")
        spec[name] = status
    return spec


def parse_v2_wasm_symbols(root):
    path = os.path.join(root, SPEC_V2)
    if not os.path.isfile(path):
        return set()
    document = json.loads(read(root, SPEC_V2))
    symbols = set()
    for entry in document.get("functions", []):
        symbol = entry.get("wasm_symbol")
        if isinstance(symbol, str) and symbol:
            symbols.add(symbol)
    return symbols


def parse_v2_host(root):
    """Return (handler functions, dispatched names) from app_host_v2.c."""
    path = os.path.join(root, HOST_V2)
    if not os.path.isfile(path):
        return set(), set()
    text = strip_comments(read(root, HOST_V2))
    handlers = set(re.findall(r"\bstatic\s+void\s+handle_([a-z0-9_]+)\s*\(", text))
    try:
        dispatch = braced_block(text, "app_host_v2_dispatch(")
    except ValueError:
        return handlers, set()
    names = set(re.findall(r'strcmp\(\s*fn\s*,\s*"([^"]+)"\s*\)', dispatch))
    if names:
        return handlers, names
    # Table-driven dispatch: accept routes from a table the dispatch body
    # references, so new functions register entries instead of editing a chain.
    for table in re.findall(r"\b(\w+)\s*\[\s*\]\s*=\s*\{", text):
        if not re.search(r"\b" + re.escape(table) + r"\b", dispatch):
            continue
        try:
            body = braced_block(text, table + "[] =")
        except ValueError:
            continue
        names |= {
            match.group(1)
            for match in re.finditer(r'\{\s*"([^"]+)"\s*,\s*handle_[a-z0-9_]+', body)
        }
    return handlers, names


def parse_c_sdk(root):
    return {match.group(1) for match in C_SDK_FN.finditer(read(root, C_SDK))}


def parse_host(root):
    """Map dispatch name to 'implemented' or 'not_supported' per branch body."""
    lines = strip_comments(read(root, HOST)).splitlines()
    branches = {}
    index = 0
    while index < len(lines):
        names = HOST_FN.findall(lines[index])
        if not names:
            index += 1
            continue
        while index < len(lines) and ") {" not in lines[index]:
            index += 1
            if index < len(lines):
                names += HOST_FN.findall(lines[index])
        if index >= len(lines):
            raise ValueError("unterminated host dispatch condition")
        body = next((line for line in lines[index + 1:] if line.strip()), "")
        status = "not_supported" if "not_supported" in body else "implemented"
        for name in names:
            branches[name] = status
        index += 1
    return branches


def parse_wasm_symbols(root):
    symbols = braced_block(strip_comments(read(root, WASM_MAIN)), "kSymbols[]")
    return {match.group(1) for match in re.finditer(r'\{\s*"([^"]+)"\s*,', symbols)}


def parse_whitelist(root):
    return set(ENV_IMPORT.findall(read(root, WHITELIST)))


def parse_vectors(root):
    document = json.loads(read(root, VECTORS))
    names = set()

    def walk(node):
        if isinstance(node, dict):
            for key, value in node.items():
                if key == "fn" and isinstance(value, str):
                    names.add(value)
                else:
                    walk(value)
        elif isinstance(node, list):
            for item in node:
                walk(item)

    walk(document)
    return names


def check(root):
    ledger = json.loads(read(root, LEDGER))
    functions = ledger.get("functions")
    extra = ledger.get("extra_host_json", {})
    if not isinstance(functions, dict) or not isinstance(extra, dict):
        return ["sdk/abi_status.json needs `functions` and `extra_host_json` objects"], []

    wit = parse_wit(root)
    v2_dispatch = {name.replace("-", "_") for name in parse_wit_v2(root)}
    c_sdk = parse_c_sdk(root)
    host = parse_host(root)
    wasm_symbols = parse_wasm_symbols(root)
    whitelist = parse_whitelist(root)
    vector_fns = parse_vectors(root)

    errors = []
    warnings = []

    for name in sorted(wit - functions.keys()):
        errors.append(f"WIT host function '{name}' is missing from sdk/abi_status.json")
    for name in sorted(functions.keys() - wit):
        errors.append(f"sdk/abi_status.json records '{name}', which is not a WIT host function")

    claimed_symbols = set()
    for name, entry in sorted(functions.items()):
        missing = [field for field in REQUIRED_FIELDS if field not in entry]
        if missing:
            errors.append(f"'{name}': ledger entry is missing {', '.join(missing)}")
            continue

        expected_c = "edge_app_" + name.replace("-", "_")
        if entry["c_sdk"] != expected_c:
            errors.append(f"'{name}': ledger c_sdk is {entry['c_sdk']!r}, expected {expected_c!r}")
        if expected_c not in c_sdk:
            errors.append(f"'{name}': sdk/c/edge_app_sdk.h does not declare {expected_c}()")

        status = host.get(name.replace("-", "_"))
        if status is None:
            errors.append(f"'{name}': components/edge_app_host/src/app_host_server.c has no dispatch branch")
        elif entry["host"] != status:
            errors.append(f"'{name}': ledger host is {entry['host']!r}, dispatch is {status!r}")

        symbol = entry["wasm_symbol"]
        if symbol is not None:
            claimed_symbols.add(symbol)
        if symbol is not None and symbol not in wasm_symbols:
            errors.append(f"'{name}': ledger wasm_symbol is {symbol!r}, but targets/app-host/main.c does not register it")
        if entry["whitelist"] != (symbol in whitelist if symbol else False):
            errors.append(
                f"'{name}': ledger whitelist is {entry['whitelist']!r}, "
                f"components/edge_mgmt/src/edge_wasm_imports.c entry for {symbol!r} is "
                f"{'present' if symbol in whitelist else 'absent'}"
            )

        if entry["host"] == "implemented" and (symbol is None or not entry["whitelist"]):
            errors.append(f"'{name}': host is implemented but the wasm path is missing")

        if (
            entry["host"] == "not_supported"
            and entry.get("conformance_expects") == "success"
            and not entry.get("known_gap")
        ):
            errors.append(
                f"'{name}': not_supported but conformance expects success without a known_gap"
            )

        if entry.get("conformance_expects") is not None and name.replace("-", "_") not in vector_fns:
            errors.append(f"'{name}': ledger records conformance_expects but sdk/conformance/vectors.json never calls it")

        if entry.get("known_gap"):
            warnings.append(f"known gap [{name}]: {entry['known_gap']}")

    # An implemented extra_host_json name is a hand-written wasm import too, so
    # it claims the native symbol and whitelist entry like a WIT function does.
    claimed_symbols |= {name for name, status in extra.items() if status == "implemented"}
    v2_symbols = parse_v2_wasm_symbols(root)
    claimed_symbols |= v2_symbols
    for symbol in sorted(v2_symbols):
        if symbol not in wasm_symbols:
            errors.append(
                f"{SPEC_V2} wasm_symbol '{symbol}' is not registered in targets/app-host/main.c"
            )
        if symbol not in whitelist:
            errors.append(
                f"{SPEC_V2} wasm_symbol '{symbol}' is not whitelisted in components/edge_mgmt/src/edge_wasm_imports.c"
            )

    for symbol in sorted(wasm_symbols - claimed_symbols):
        errors.append(f"targets/app-host/main.c registers '{symbol}', which no ledger function claims")
    for name in sorted(whitelist - claimed_symbols):
        # The whitelist also serves legacy host_*/ext_* imports; only app ABI
        # names (point_*, app_*) must be claimed by the ledger.
        if name.startswith(("point_", "app_")):
            errors.append(
                f"components/edge_mgmt/src/edge_wasm_imports.c whitelists '{name}', which no ledger function claims"
            )
    abi_imports = {name.replace("-", "_") for name in functions}

    wit_dispatch = {name.replace("-", "_") for name in wit}
    for name, status in sorted(extra.items()):
        if name in wit_dispatch:
            errors.append(f"'{name}': recorded under extra_host_json but it is a WIT host function")
        elif name not in host:
            errors.append(f"'{name}': extra_host_json records a name that app_host_server.c does not dispatch")
        elif extra[name] != host[name]:
            errors.append(f"'{name}': ledger extra_host_json is {status!r}, dispatch is {host[name]!r}")
    for name, status in sorted(host.items()):
        if name in v2_dispatch:
            continue
        if name not in wit_dispatch and name not in extra:
            errors.append(f"host dispatch branch '{name}' is in neither WIT nor extra_host_json")

    v2_spec = parse_v2_spec(root)
    if v2_spec is not None:
        if "app_host_v2_dispatch(" not in strip_comments(read(root, HOST)):
            errors.append(f"{HOST} does not call app_host_v2_dispatch()")
        wit_v2 = {name.replace("-", "_") for name in parse_wit_v2(root)}
        if wit_v2 != set(v2_spec):
            errors.append(
                f"{SPEC_V2}/{WIT_V2} mismatch; missing={sorted(wit_v2 - set(v2_spec))} "
                f"extra={sorted(set(v2_spec) - wit_v2)}"
            )
        handlers, v2_handled = parse_v2_host(root)
        for name, status in sorted(v2_spec.items()):
            if status == "implemented":
                if name not in v2_handled:
                    errors.append(f"v2 '{name}': implemented in {SPEC_V2} but not dispatched")
                if name not in handlers:
                    errors.append(f"v2 '{name}': implemented but {HOST_V2} has no handle_{name}()")
            elif name in v2_handled:
                errors.append(
                    f"v2 '{name}': {HOST_V2} dispatches it but {SPEC_V2} marks it not_supported"
                )
        for name in sorted(v2_handled - set(v2_spec)):
            errors.append(f"v2 dispatch branch '{name}' is not in {SPEC_V2}")
        for name in sorted(handlers - set(v2_spec)):
            errors.append(f"v2 handler handle_{name}() is not in {SPEC_V2}")

    for name in sorted(vector_fns):
        if name not in abi_imports:
            errors.append(f"sdk/conformance/vectors.json calls '{name}', which is missing from sdk/abi_status.json")

    return errors, warnings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    root = os.path.abspath(parser.parse_args().root)
    try:
        errors, warnings = check(root)
    except (OSError, ValueError, json.JSONDecodeError) as exc:
        print(f"check_app_abi_surface: {exc}")
        return 1

    for warning in warnings:
        print(f"check_app_abi_surface: warning: {warning}")
    if errors:
        print(f"check_app_abi_surface: {len(errors)} drift(s)")
        for error in errors:
            print(f"  - {error}")
        return 1
    print(f"check_app_abi_surface: ok ({len(json.loads(read(root, LEDGER))['functions'])} functions)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
