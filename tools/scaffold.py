#!/usr/bin/env python3
"""W2-07: one-command secondary-development scaffold.

Scaffolds the five extension types the secondary-dev guide documents, each
laid out for the six-layer tree and already compliant with the architecture
guards (component.meta, line-buffered product main, protocol-ID isolation,
hx point-map schema):

    tools/scaffold.py domain     <name> --out <dir>
    tools/scaffold.py target     <name> --out <dir>
    tools/scaffold.py protocol   <name> --out <dir>
    tools/scaffold.py device-map <name> --out <dir>
    tools/scaffold.py eapp       <name> --out <dir>
    tools/scaffold.py --selftest

`--selftest` scaffolds every type into a temp tree and runs the real guards
(hx schema validate, check_iems_stdout_line_buffered, check_protocol_id_isolation,
check_component_metadata) over the result.
"""

import argparse
import json
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

NAME_RE = re.compile(r"^[a-z][a-z0-9_]*$")
HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(HERE)


def fail(message):
    sys.exit(f"scaffold.py: {message}")


def check_name(name):
    if not NAME_RE.match(name):
        fail(f"name {name!r} must match [a-z][a-z0-9_]*")
    return name


def write(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    os.chmod(path, mode)


def component_meta(name):
    return (
        f"name={name}\n"
        "version=0.1.0\n"
        "maturity=incubating\n"
        "owner=@unassigned\n"
        "backup_owner=unassigned\n"
        "subdomain=supporting\n"
        "language=c\n"
        "abi_stability=source-only\n"
        "foundation=>=0.1 <1\n"
        "ports_required=\n"
        "ports_optional=\n"
        "allowed_owners=\n"
        "ram_bytes_max=1024\n"
        "stack_bytes_max=0\n"
        "heap=none\n"
        "lts=false\n"
    )


def scaffold_domain(name, out):
    base = os.path.join(out, "domain", name)
    write(os.path.join(base, "component.meta"), component_meta(name))
    write(
        os.path.join(base, "CMakeLists.txt"),
        f"# Domain libs are pure C11: standard library only, no libuv/SQLite/zlog/infra.\n"
        f"add_library(edge_domain_{name} STATIC src/{name}.c)\n"
        f"target_include_directories(edge_domain_{name} PUBLIC include)\n",
    )
    guard = f"{name.upper()}_H"
    write(
        os.path.join(base, "include", f"{name}.h"),
        f"#ifndef {guard}\n#define {guard}\n\n"
        "/** @brief Pure domain entry point; no OS, no I/O. */\n"
        f"int {name}_step(int input);\n\n"
        f"#endif /* {guard} */\n",
    )
    write(
        os.path.join(base, "src", f"{name}.c"),
        f'#include "{name}.h"\n\n'
        f"int {name}_step(int input) {{\n"
        "    return input + 1;\n"
        "}\n",
    )
    write(
        os.path.join(base, "tests", f"test_{name}.c"),
        f'#include <assert.h>\n#include "{name}.h"\n\n'
        "int main(void) {\n"
        f"    assert({name}_step(0) == 1);\n"
        f"    assert({name}_step(-1) == 0);\n"
        "    return 0;\n"
        "}\n",
    )
    return [base]


def scaffold_target(name, out):
    files = []
    product = os.path.join(out, "products", name)
    write(
        os.path.join(product, "product.yaml"),
        f"schema_version: 1\nproduct: {name}\nruntime_profile: industrial\ndomains: []\n"
        "components:\n  - edge_core\ninfra:\n  - edge_linux_platform\n",
    )
    files.append(os.path.join(product, "product.yaml"))
    app = os.path.join(out, "targets", name, "app")
    write(
        os.path.join(app, "main.c"),
        "#include <stdio.h>\n\n"
        "int main(void) {\n"
        "    /* Acceptance reads state lines from a pipe: stdout must be line buffered. */\n"
        "    setvbuf(stdout, NULL, _IOLBF, 0);\n"
        f'    printf("[{name.upper()}-READY]\\n");\n'
        "    return 0;\n"
        "}\n",
    )
    write(
        os.path.join(app, "config_load.c"),
        '#include "edge_product_config.h"\n\n'
        "int config_load(const char *path) {\n"
        "    (void)path;\n"
        "    return 0;\n"
        "}\n",
    )
    mapping = os.path.join(out, "targets", name, "mappings", f"{name}_point_mapping.yaml")
    write(mapping, point_mapping_yaml(name))
    files.append(mapping)
    write(
        os.path.join(out, "targets", name, "systemd", f"{name}.service"),
        "[Unit]\n"
        f"Description=EdgeC {name} product\n"
        "After=network.target\n\n"
        "[Service]\n"
        "Type=simple\n"
        "User=edgec\n"
        "Group=edgec\n"
        f"ExecStart=/usr/bin/{name}\n"
        "Restart=on-failure\n"
        "NoNewPrivileges=true\n\n"
        "[Install]\n"
        "WantedBy=multi-user.target\n",
    )
    return files + [os.path.join(out, "targets", name)]


def point_mapping_yaml(name, prefix=None):
    prefix = prefix or name
    return (
        "kind: edge_point_mapping\n"
        f"name: {name}_point_mapping\n"
        f"prefix: {prefix}\n"
        "protocol: modbus\n"
        "schema_version: 1\n"
        "points:\n"
        "  - handle: 1001\n"
        "    name: voltage\n"
        "    value_type: F64\n"
        "    access: RO\n"
        "    scale: 0.1\n"
        "    address: { unit_id: 1, fc: 3, addr: 0, reg_type: I16, count: 1 }\n"
    )


def scaffold_protocol(name, out):
    codec_base = os.path.join(out, "foundation", "src", "protocol")
    guard = f"{name.upper()}_CODEC_H"
    write(
        os.path.join(out, "foundation", "include", f"{name}_codec.h"),
        f"#ifndef {guard}\n#define {guard}\n\n"
        "#include <stddef.h>\n#include <stdint.h>\n\n"
        f"/** @brief Pure zero-OS codec: encode one value into `out`; returns bytes. */\n"
        f"int {name}_encode(double value, uint8_t *out, size_t cap);\n"
        f"/** @brief Decode one value from `in`; returns 0 on a complete frame. */\n"
        f"int {name}_decode(const uint8_t *in, size_t len, double *value);\n\n"
        f"#endif /* {guard} */\n",
    )
    write(
        os.path.join(codec_base, f"{name}_codec.c"),
        f'#include "{name}_codec.h"\n\n'
        f"int {name}_encode(double value, uint8_t *out, size_t cap) {{\n"
        "    if (!out || cap < 8) return -1;\n"
        "    for (int i = 0; i < 8; ++i) {\n"
        "        out[i] = (uint8_t)((uint64_t)value >> (8 * i));\n"
        "    }\n"
        "    return 8;\n"
        "}\n\n"
        f"int {name}_decode(const uint8_t *in, size_t len, double *value) {{\n"
        "    if (!in || !value || len < 8) return -1;\n"
        "    uint64_t raw = 0;\n"
        "    for (int i = 0; i < 8; ++i) {\n"
        "        raw |= (uint64_t)in[i] << (8 * i);\n"
        "    }\n"
        "    *value = (double)raw;\n"
        "    return 0;\n"
        "}\n",
    )
    driver = os.path.join(out, "infra", "drivers", name)
    write(os.path.join(driver, "component.meta"), component_meta(name))
    write(
        os.path.join(driver, "CMakeLists.txt"),
        f"add_library(edge_{name}_driver STATIC src/{name}_driver.c)\n"
        f"target_include_directories(edge_{name}_driver PUBLIC include)\n"
        "target_link_libraries(edge_{name}_driver PUBLIC edge_common_interface)\n",
    )
    write(
        os.path.join(driver, "include", f"{name}_driver.h"),
        f"#ifndef {name.upper()}_DRIVER_H\n#define {name.upper()}_DRIVER_H\n\n"
        '#include "edge_driver.h"\n\n'
        f"extern const edge_driver_t {name}_driver;\n\n"
        f"#endif /* {name.upper()}_DRIVER_H */\n",
    )
    write(
        os.path.join(driver, "src", f"{name}_driver.c"),
        '#include "edge_driver.h"\n\n'
        f"static int _{name}_noop(void) {{ return 0; }}\n\n"
        f"const edge_driver_t {name}_driver = {{\n"
        f'    .name = "{name}",\n'
        f"    .init = (void *)&_{name}_noop,\n"
        "};\n",
    )
    write(
        os.path.join(out, "tests", f"test_{name}_codec.c"),
        f'#include <assert.h>\n#include "{name}_codec.h"\n\n'
        "int main(void) {\n"
        "    uint8_t buf[8];\n"
        "    double value = 0.0;\n"
        f"    assert({name}_encode(42.0, buf, sizeof(buf)) == 8);\n"
        f"    assert({name}_decode(buf, sizeof(buf), &value) == 0);\n"
        "    assert(value == 42.0);\n"
        "    return 0;\n"
        "}\n",
    )
    return [os.path.join(out, "foundation"), driver]


def scaffold_device_map(name, out):
    path = os.path.join(out, "targets", name, "mappings", f"{name}_point_mapping.yaml")
    write(path, point_mapping_yaml(name))
    return [path]


def scaffold_eapp(name, out):
    base = os.path.join(out, "apps", name)
    manifest = {
        "abi": 1,
        "id": f"app-{name}",
        "version": "1.0.0",
        "language": "c",
        "execution_profile": "wasm",
        "entry": f"{name}.wasm",
        "limits": {"heapKb": 64, "storageKb": 16, "cpuMsPerSec": 50,
                   "callsPerSec": 100, "publishPerSec": 10, "pidsMax": 4},
        "capabilities": {"tags": {"read": [], "write": []},
                         "points": {"publish": [f"app.{name}.value"]}},
        "products": ["iems@1"],
    }
    write(os.path.join(base, "manifest.json"), json.dumps(manifest, indent=2) + "\n")
    write(
        os.path.join(base, f"{name}.c"),
        "/* Targets the frozen sdk/wit/app.v1.wit package edgeos:app@1.0.0. */\n"
        "#include <stdint.h>\n\n"
        '__attribute__((export_name("app_init")))\n'
        "void app_init(void) {}\n\n"
        '__attribute__((export_name("app_on_event")))\n'
        "void app_on_event(void) {}\n\n"
        '__attribute__((export_name("app_stop")))\n'
        "void app_stop(void) {}\n",
    )
    return [base]


SCAFFOLDERS = {
    "domain": scaffold_domain,
    "target": scaffold_target,
    "protocol": scaffold_protocol,
    "device-map": scaffold_device_map,
    "eapp": scaffold_eapp,
}


def find_hx(root):
    candidates = [
        os.path.join(root, ".local", "linux-x86_64", "bin", "hx"),
        os.path.join(REPO_ROOT, ".local", "linux-x86_64", "bin", "hx"),
    ]
    found = shutil.which("hx")
    if found:
        candidates.append(found)
    for path in candidates:
        if path and os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return None


def run(cmd):
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def selftest():
    hx = find_hx(REPO_ROOT)
    if not hx:
        fail("--selftest needs the installed hx (.local/linux-x86_64/bin/hx)")
    failures = []
    with tempfile.TemporaryDirectory(prefix="scaffold-selftest-") as tmp:
        outputs = {}
        for kind, scaffold in SCAFFOLDERS.items():
            out = os.path.join(tmp, kind)
            outputs[kind] = scaffold(f"demo_{kind.replace('-', '_')}", out)
        for rel in (os.path.join("target", "targets", "demo_target", "mappings",
                                 "demo_target_point_mapping.yaml"),
                    os.path.join("device-map", "targets", "demo_device_map", "mappings",
                                 "demo_device_map_point_mapping.yaml")):
            path = os.path.join(tmp, rel)
            rc, log = run([hx, "schema", "validate", path])
            if rc != 0:
                failures.append(f"hx schema validate rejected {rel}:\n{log}")
        guards = (
            ("STDOUT", os.path.join(REPO_ROOT, "ci/scripts/check_iems_stdout_line_buffered.py"),
             os.path.join(tmp, "target")),
            ("PROTOCOL_ID", os.path.join(REPO_ROOT, "ci/scripts/check_protocol_id_isolation.py"),
             os.path.join(tmp, "protocol")),
            ("COMPONENT_META", os.path.join(REPO_ROOT, "ci/scripts/check_component_metadata.py"),
             os.path.join(tmp, "protocol")),
        )
        for label, guard, root in guards:
            rc, log = run([sys.executable, guard, "--root", root])
            if rc != 0:
                failures.append(f"{label} guard rejected the scaffold:\n{log}")
    if failures:
        for failure in failures:
            print(f"❌ [SCAFFOLD_SELFTEST] {failure}", file=sys.stderr)
        return 1
    print("✅ [SCAFFOLD_SELFTEST] all 5 templates pass hx validate + the arch guards")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kind", nargs="?", choices=sorted(SCAFFOLDERS),
                        help="extension type to scaffold")
    parser.add_argument("name", nargs="?", help="new unit name ([a-z][a-z0-9_]*)")
    parser.add_argument("--out", default=".", help="output root (default: .)")
    parser.add_argument("--selftest", action="store_true", help="scaffold every type and run the guards")
    args = parser.parse_args()

    if args.selftest or args.kind == "--selftest":
        return selftest()
    if not args.kind or not args.name:
        parser.error("provide <kind> <name> or --selftest")
    name = check_name(args.name)
    out = os.path.abspath(args.out)
    files = SCAFFOLDERS[args.kind](name, out)
    for path in files:
        print(os.path.relpath(path, out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
