#!/usr/bin/env python3
"""Translate products/<product>/product.yaml into a CMake include file.

The generated file is the single source of the product's build closure:
top-level CMakeLists.txt adds exactly these module/adapter directories and
tests/CMakeLists.txt selects the matching suite. Keeping the closure in the
declarative manifest replaces the hand-maintained per-product target lists.
"""

import argparse
import os
import re
import sys

try:
    import yaml
except ImportError:  # Configure-time Python need not carry the dev deps.
    yaml = None

SCHEMA_VERSION = 1
# Any products/<name>/product.yaml is a valid product: scaffolding a new
# target must not require editing this generator (name shape is checked
# in load_manifest; the manifest itself is the registration).
RUNTIME_PROFILES = {"industrial", "robotics"}
REQUIRED_KEYS = (
    "schema_version",
    "product",
    "runtime_profile",
    "domains",
    "components",
    "infra",
    "features",
    "budgets",
)
FEATURE_KEYS = ("app_platform", "rt_coprocessor", "web_ui")
BUDGET_KEYS = ("main_c_max_lines", "rss_max_mib", "binary_max_kib")

# Product-facing component names map onto the module directories that own them.
COMPONENT_DIRS = {
    "point_store": "components/data_plane/point_store",
    "stream_ring": "components/data_plane/stream_ring",
    "script_eapp_host": "components/data_plane/script_eapp_host",
    "edge_infra": "infra/core",
    "edge_infra_security": "infra/crypto",
    "edge_bootstrap": "targets/common",
}
# Adapter names map onto the adapter target directories.
INFRA_DIRS = {
    "linux_platform": "infra/platform",
    "uds_rpc": "infra/uds_rpc",
    "io_drivers": "infra/drivers/io_drivers",
    "sqlite_adapters": "infra/storage/sqlite_adapters",
    "mqtt_transport": "infra/drivers/mqtt_transport",
    "mcp_industry": "infra/mcp_industry",
    "datahub_bridges": "infra/datahub_bridges",
    "edge_ports": "infra/edge_ports",
}


def fail(message):
    sys.exit(f"gen_product_cmake.py: {message}")


def _scalar(token):
    token = token.strip()
    if token in ("true", "false"):
        return token == "true"
    if token.startswith("[") and token.endswith("]"):
        body = token[1:-1].strip()
        return [item.strip().strip("'\"") for item in body.split(",") if item.strip()]
    if token.isdigit():
        return int(token)
    return token.strip("'\"")


def parse_manifest_text(text):
    """Parse the restricted product.yaml schema without PyYAML.

    Supports top-level scalars, inline lists, block lists and one level of
    nested maps - exactly the shape this manifest is allowed to have.
    """
    data = {}
    current = None
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.split("#", 1)[0].rstrip()
        if not line.strip():
            continue
        indent = len(line) - len(line.lstrip())
        stripped = line.strip()
        if stripped.startswith("- "):
            if current is None:
                fail(f"line {lineno}: list item without a key")
            if data[current] is None:
                data[current] = []
            if not isinstance(data[current], list):
                fail(f"line {lineno}: mixed map/list under '{current}'")
            data[current].append(_scalar(stripped[2:]))
            continue
        key, sep, value = stripped.partition(":")
        if not sep:
            fail(f"line {lineno}: expected 'key: value'")
        if indent == 0:
            if value.strip():
                data[key] = _scalar(value)
                current = None
            else:
                data[key] = None
                current = key
        else:
            if current is None:
                fail(f"line {lineno}: nested entry without a parent mapping")
            if data[current] is None:
                data[current] = {}
            if not isinstance(data[current], dict):
                fail(f"line {lineno}: mixed list/map under '{current}'")
            data[current][key] = _scalar(value)
    return data


def load_yaml(path, handle):
    text = handle.read()
    if yaml is None:
        return parse_manifest_text(text)
    try:
        return yaml.safe_load(text)
    except yaml.YAMLError as error:
        fail(f"{path}: invalid YAML: {error}")


def module_dir(root, name):
    rel = COMPONENT_DIRS.get(name, f"components/{name}")
    if not os.path.isdir(os.path.join(root, rel)):
        fail(f"component '{name}' has no directory {rel}")
    return rel


def infra_dir(root, name):
    rel = INFRA_DIRS.get(name, f"infra/{name}")
    if not os.path.isdir(os.path.join(root, rel)):
        fail(f"infra '{name}' has no directory {rel}")
    return rel


def load_manifest(root, product):
    path = os.path.join(root, "products", product, "product.yaml")
    if not os.path.isfile(path):
        fail(f"missing product manifest {path}")
    with open(path, encoding="utf-8") as handle:
        data = load_yaml(path, handle)
    if not isinstance(data, dict):
        fail(f"{path}: manifest must be a mapping")
    missing = [key for key in REQUIRED_KEYS if key not in data]
    if missing:
        fail(f"{path}: missing keys: {', '.join(missing)}")
    unknown = sorted(set(data) - set(REQUIRED_KEYS))
    if unknown:
        fail(f"{path}: unknown keys: {', '.join(unknown)}")
    if data["schema_version"] != SCHEMA_VERSION:
        fail(f"{path}: unsupported schema_version {data['schema_version']!r}")
    if data["product"] != product:
        fail(f"{path}: product is {data['product']!r}, expected {product!r}")
    if not re.fullmatch(r"[a-z][a-z0-9_-]*", data["product"]):
        fail(f"{path}: product {data['product']!r} must match [a-z][a-z0-9_-]*")
    if data["runtime_profile"] not in RUNTIME_PROFILES:
        fail(f"{path}: unknown runtime_profile {data['runtime_profile']!r}")
    for key in ("domains", "components", "infra"):
        value = data[key]
        if not isinstance(value, list) or not all(isinstance(v, str) for v in value):
            fail(f"{path}: {key} must be a list of strings")
    features = data["features"]
    if not isinstance(features, dict) or set(features) != set(FEATURE_KEYS):
        fail(f"{path}: features must be exactly {', '.join(FEATURE_KEYS)}")
    for key in FEATURE_KEYS:
        if not isinstance(features[key], bool):
            fail(f"{path}: features.{key} must be a boolean")
    budgets = data["budgets"]
    if not isinstance(budgets, dict) or set(budgets) != set(BUDGET_KEYS):
        fail(f"{path}: budgets must be exactly {', '.join(BUDGET_KEYS)}")
    for key in BUDGET_KEYS:
        if not isinstance(budgets[key], int) or isinstance(budgets[key], bool):
            fail(f"{path}: budgets.{key} must be an integer")
    return data


def cmake_list(values):
    return ";".join(values)


def cmake_bool(value):
    return "ON" if value else "OFF"


def render(root, data):
    product = data["product"]
    dirs = [module_dir(root, name) for name in data["components"]]
    dirs += [infra_dir(root, name) for name in data["infra"]]
    # Keep the first occurrence: a manifest may cite a directory through both
    # its product-facing and target-facing name.
    seen = set()
    unique_dirs = [d for d in dirs if not (d in seen or seen.add(d))]
    lines = [
        f"# Generated from products/{product}/product.yaml; do not edit.",
        f'set(EDGEC_PRODUCT_NAME "{product}")',
        f'set(EDGEC_PRODUCT_RUNTIME_PROFILE "{data["runtime_profile"]}")',
        f'set(EDGEC_PRODUCT_DOMAINS "{cmake_list(data["domains"])}")',
        f'set(EDGEC_PRODUCT_COMPONENTS "{cmake_list(data["components"])}")',
        f'set(EDGEC_PRODUCT_INFRA "{cmake_list(data["infra"])}")',
        f'set(EDGEC_PRODUCT_MODULE_DIRS "{cmake_list(unique_dirs)}")',
    ]
    for key in FEATURE_KEYS:
        lines.append(
            f"set(EDGEC_PRODUCT_FEATURE_{key.upper()} {cmake_bool(data['features'][key])})"
        )
    for key in BUDGET_KEYS:
        lines.append(f"set(EDGEC_PRODUCT_BUDGET_{key.upper()} {data['budgets'][key]})")
    lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--product", required=True, help="product name (dcu, iems, ...)")
    parser.add_argument("--output", required=True, help="generated CMake include path")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    data = load_manifest(root, args.product)
    text = render(root, data)
    out_dir = os.path.dirname(os.path.abspath(args.output))
    os.makedirs(out_dir, exist_ok=True)
    with open(args.output, "w", encoding="utf-8") as handle:
        handle.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
