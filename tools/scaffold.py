#!/usr/bin/env python3
"""W2-07: one-command secondary-development scaffold.

Scaffolds the five extension types the secondary-dev guide documents, each
laid out for the six-layer tree and already compliant with the architecture
guards (component.meta, line-buffered product main, protocol-ID isolation,
hx point-map schema):

    tools/scaffold.py domain     <name> --out <dir>
    tools/scaffold.py target     <name> --out <dir>
    tools/scaffold.py profile    <name> --out <dir> [--device bms|pcs|meter]
    tools/scaffold.py protocol   <name> --out <dir>
    tools/scaffold.py device-map <name> --out <dir>
    tools/scaffold.py eapp       <name> --out <dir>
    tools/scaffold.py --selftest

`tools/nd.py new target|profile ...` is the nd-style front-end for the two
high-frequency paths. A scaffolded target is buildable as-is:
`cmake -S . -B build-<name> -DEDGEC_PRODUCT=<name>` then
`cmake --build build-<name> --target edge-<name>`. A profile is a vendor
point-mapping YAML under `targets/<product>/mappings/profiles/`; validate and
generate its `.rodata` table with `hx schema validate|gen`.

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


PRJ_CONF = """# Default EdgeC Configuration (scaffolded target; trim per product).
CONFIG_EDGEC_TIER="ENTERPRISE"
CONFIG_EDGEC_HARDENING=y
CONFIG_EDGEC_RECURSIVE_MUTEX=y
CONFIG_EDGEC_ALGO_LINALG=y
CONFIG_EDGEC_ALGO_DSP=y
CONFIG_EDGEC_ALGO_AHRS=y
CONFIG_EDGEC_ALGO_VIBRA=y
CONFIG_EDGEC_SECURITY_DPI=y
CONFIG_EDGEC_SECURITY_SIGNED_LOGS=y
CONFIG_EDGEC_WASM=y
CONFIG_EDGEC_WASM_WATCHDOG=y
CONFIG_EDGEC_JS_ENGINE=y
CONFIG_EDGEC_PROTO_MODBUS=y
CONFIG_EDGEC_PROTO_IEC104=y
CONFIG_EDGEC_PROTO_SPARKPLUG_B=y
CONFIG_EDGE_INFRA_SQLITE=y
CONFIG_EDGE_INFRA_DDS=y
CONFIG_EDGE_INFRA_MQTT=y
"""


def refuse_existing(path):
    if os.path.exists(path):
        fail(f"{path} already exists; refusing to overwrite a scaffolded unit")


def scaffold_target(name, out):
    """Composition-root skeleton that configures and builds unmodified.

    The product.yaml closure mirrors the dcu/iems shared industrial
    closure, so the whole product (including the core test suite) builds
    unmodified; a hand-trimmed closure does not (infra/core alone needs
    point_store + domain/common headers). Trim by removing declarations
    and rebuilding, never by editing shared code.
    """
    refuse_existing(os.path.join(out, "products", name))
    refuse_existing(os.path.join(out, "targets", name))
    files = []
    product = os.path.join(out, "products", name)
    write(
        os.path.join(product, "product.yaml"),
        "schema_version: 1\n"
        f"product: {name}\n"
        "runtime_profile: industrial\n"
        "domains: [common, app_governance]\n"
        "components:\n"
        "  - point_store\n"
        "  - stream_ring\n"
        "  - edge_io\n"
        "  - edge_north\n"
        "  - edge_app_host\n"
        "  - edge_bootstrap\n"
        "  - edge_core\n"
        "  - edge_api\n"
        "  - edge_mcp\n"
        "  - edge_mgmt\n"
        "  - edge_runtime\n"
        "  - edge_session\n"
        "infra:\n"
        "  - core\n"
        "  - crypto\n"
        "  - linux_platform\n"
        "  - uds_rpc\n"
        "  - io_drivers\n"
        "  - sqlite_adapters\n"
        "  - datahub_bridges\n"
        "  - edge_ports\n"
        "  - mqtt_transport\n"
        "features:\n"
        "  app_platform: false\n"
        "  rt_coprocessor: false\n"
        "  web_ui: false\n"
        "budgets:\n"
        "  main_c_max_lines: 100\n"
        "  rss_max_mib: 64\n"
        "  binary_max_kib: 2048\n",
    )
    files.append(os.path.join(product, "product.yaml"))
    target = os.path.join(out, "targets", name)
    write(
        os.path.join(target, "CMakeLists.txt"),
        f"# {name} composition root: selection + assembly + mapping only.\n"
        f"add_executable(edge-{name} app/main.c app/config_load.c)\n"
        f"target_include_directories(edge-{name} PRIVATE app)\n"
        f"target_link_libraries(edge-{name} PRIVATE\n"
        "    edge_domain_common\n"
        "    edge_common_interface\n"
        ")\n"
        f"set_target_properties(edge-{name} PROPERTIES\n"
        f"    OUTPUT_NAME edge-{name}\n"
        f'    RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/products/{name}/bin"\n'
        ")\n",
    )
    files.append(os.path.join(target, "CMakeLists.txt"))
    write(os.path.join(target, "prj.conf"), PRJ_CONF)
    files.append(os.path.join(target, "prj.conf"))
    app = os.path.join(target, "app")
    guard = f"{name.upper()}_CONFIG_LOAD_H"
    write(
        os.path.join(app, "config_load.h"),
        f"#ifndef {guard}\n#define {guard}\n\n"
        "#include <stdbool.h>\n\n"
        "/** Runtime configuration resolved once by the composition root. */\n"
        "typedef struct {\n"
        "    bool selftest; /**< host/CI self-test mode */\n"
        "} target_config_t;\n\n"
        "/** The target's single environment reader; 0 on success. */\n"
        "int config_load(target_config_t *out);\n\n"
        f"#endif /* {guard} */\n",
    )
    write(
        os.path.join(app, "config_load.c"),
        '#include "config_load.h"\n\n'
        "#include <stdlib.h>\n"
        "#include <string.h>\n\n"
        "/* The only file in this target allowed to parse the environment. */\n"
        "int config_load(target_config_t *out) {\n"
        "    if (!out) return -1;\n"
        "    memset(out, 0, sizeof(*out));\n"
        f'    const char *mode = getenv("EDGEC_{name.upper()}_SELFTEST");\n'
        '    out->selftest = mode && mode[0] && strcmp(mode, "0") != 0;\n'
        "    return 0;\n"
        "}\n",
    )
    write(
        os.path.join(app, "main.c"),
        "#include <stdio.h>\n"
        "#include <string.h>\n\n"
        '#include "config_load.h"\n\n'
        "int main(int argc, char **argv) {\n"
        "    /* Acceptance reads state lines from a pipe: stdout must be line buffered. */\n"
        "    setvbuf(stdout, NULL, _IOLBF, 0);\n"
        "    target_config_t config;\n"
        "    if (config_load(&config) != 0) return 2;\n"
        '    int selftest = config.selftest || (argc > 1 && strcmp(argv[1], "--selftest") == 0);\n'
        f'    printf("[{name.upper()}-READY] selftest=%d\\n", selftest);\n'
        "    return 0;\n"
        "}\n",
    )
    mapping = os.path.join(target, "mappings", f"{name}_point_mapping.yaml")
    write(mapping, point_mapping_yaml(name))
    files.append(mapping)
    write(
        os.path.join(target, "systemd", f"edge-{name}.service"),
        "[Unit]\n"
        f"Description=EdgeC {name} product\n"
        "After=network.target\n\n"
        "[Service]\n"
        "Type=simple\n"
        "User=edgec\n"
        "Group=edgec\n"
        f"ExecStart=/usr/bin/edge-{name}\n"
        "Restart=on-failure\n"
        "NoNewPrivileges=true\n\n"
        "[Install]\n"
        "WantedBy=multi-user.target\n",
    )
    return files + [target]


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


# Vendor profile templates: (handle, point name, value_type, access, scale,
# unit, min, max, reg_type, count). Addresses are assigned sequentially from
# --base-addr; edit addr/scale/unit from the vendor manual, then re-validate.
PROFILE_POINTS = {
    "bms": [
        (4001, "BATTERY_SOC", "F64", "RO", 0.1, "%", 0.0, 100.0, "U16", 1),
        (4002, "BATTERY_SOH", "F64", "RO", 0.1, "%", 0.0, 100.0, "U16", 1),
        (4003, "PACK_VOLTAGE", "F64", "RO", 0.1, "V", 0.0, 1500.0, "U16", 1),
        (4004, "PACK_CURRENT", "F64", "RO", 0.1, "A", -1000.0, 1000.0, "I16", 1),
        (4005, "MAX_CELL_TEMP", "F64", "RO", 0.1, "degC", -40.0, 120.0, "I16", 1),
        (4006, "CHARGE_POWER_LIMIT", "F64", "RO", 0.1, "kW", 0.0, 10000.0, "U32", 2),
        (4007, "DISCHARGE_POWER_LIMIT", "F64", "RO", 0.1, "kW", 0.0, 10000.0, "U32", 2),
        (4008, "FAULT_CODE", "U64", "RO", 1.0, "", 0.0, 65535.0, "U16", 1),
    ],
    "pcs": [
        (5001, "PCS_ACTIVE_POWER", "F64", "RO", 0.1, "kW", -10000.0, 10000.0, "I32", 2),
        (5002, "PCS_REACTIVE_POWER", "F64", "RO", 0.1, "kvar", -10000.0, 10000.0, "I32", 2),
        (5003, "PCS_DC_VOLTAGE", "F64", "RO", 0.1, "V", 0.0, 1500.0, "U16", 1),
        (5004, "PCS_STATUS", "U64", "RO", 1.0, "", 0.0, 65535.0, "U16", 1),
        (5005, "PCS_FAULT_CODE", "U64", "RO", 1.0, "", 0.0, 65535.0, "U16", 1),
        (5101, "PCS_ACTIVE_POWER_SETPOINT", "F64", "RW", 0.1, "kW", -10000.0, 10000.0, "I32", 2),
        (5102, "PCS_RUN_COMMAND", "U64", "RW", 1.0, "", 0.0, 1.0, "U16", 1),
    ],
    "meter": [
        (1001, "VOLTAGE_PHASE_A", "F64", "RO", 0.1, "V", 0.0, 500.0, "U16", 1),
        (1002, "CURRENT_PHASE_A", "F64", "RO", 0.01, "A", 0.0, 10000.0, "U32", 2),
        (1003, "GRID_POWER", "F64", "RO", 1.0, "W", -1000000.0, 1000000.0, "I32", 2),
        (1004, "GRID_FREQUENCY", "F64", "RO", 0.01, "Hz", 0.0, 100.0, "U16", 1),
        (1005, "ACTIVE_ENERGY_IMPORT", "F64", "RO", 0.01, "kWh", 0.0, 1e9, "U32", 2),
    ],
}


def profile_yaml(name, device, unit_id=1, base_addr=0, product="iems"):
    lines = [
        f"# Vendor {device.upper()} profile '{name}': declarative point mapping,",
        "# zero C code. addr/scale/unit below are UNCHECKED placeholders;",
        "# fill them from the vendor manual before shipping, then:",
        f"#   hx schema validate targets/{product}/mappings/profiles/{name}.yaml",
        f"#   hx schema gen targets/{product}/mappings/profiles/{name}.yaml -o <gen-dir>",
        "kind: edge_point_mapping",
        f"name: {name}_map",
        f"prefix: {name}",
        "protocol: modbus",
        "schema_version: 1",
        "points:",
    ]
    addr = base_addr
    for handle, point, vtype, access, scale, unit, lo, hi, reg, count in PROFILE_POINTS[device]:
        lines += [
            f"  - handle: {handle}",
            f"    name: {point}",
            f"    value_type: {vtype}",
            f"    access: {access}",
            f"    scale: {scale}",
            f'    unit: "{unit}"',
            f"    min: {lo}",
            f"    max: {hi}",
            f"    address: {{ unit_id: {unit_id}, fc: 3, addr: {addr}, reg_type: {reg}, count: {count} }}",
        ]
        addr += count
    return "\n".join(lines) + "\n"


def scaffold_profile(name, out, device="bms", product="iems", unit_id=1, base_addr=0):
    if device not in PROFILE_POINTS:
        fail(f"device {device!r} must be one of {sorted(PROFILE_POINTS)}")
    check_name(product)
    path = os.path.join(out, "targets", product, "mappings", "profiles", f"{name}.yaml")
    refuse_existing(path)
    write(path, profile_yaml(name, device, unit_id=unit_id, base_addr=base_addr, product=product))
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
    "profile": scaffold_profile,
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
        # Every device profile template must validate, not just the default.
        for device in sorted(PROFILE_POINTS):
            scaffold_profile(f"demo_{device}", os.path.join(tmp, "profile"), device=device)
        for rel in (os.path.join("target", "targets", "demo_target", "mappings",
                                 "demo_target_point_mapping.yaml"),
                    os.path.join("device-map", "targets", "demo_device_map", "mappings",
                                 "demo_device_map_point_mapping.yaml"),
                    os.path.join("profile", "targets", "iems", "mappings", "profiles",
                                 "demo_profile.yaml"),
                    os.path.join("profile", "targets", "iems", "mappings", "profiles",
                                 "demo_bms.yaml"),
                    os.path.join("profile", "targets", "iems", "mappings", "profiles",
                                 "demo_pcs.yaml"),
                    os.path.join("profile", "targets", "iems", "mappings", "profiles",
                                 "demo_meter.yaml")):
            path = os.path.join(tmp, rel)
            rc, log = run([hx, "schema", "validate", path])
            if rc != 0:
                failures.append(f"hx schema validate rejected {rel}:\n{log}")
        # A scaffolded target must carry its build integration, not just
        # sources: product manifest, CMakeLists and prj.conf are what the
        # single-product configure consumes.
        for rel in (os.path.join("target", "products", "demo_target", "product.yaml"),
                    os.path.join("target", "targets", "demo_target", "CMakeLists.txt"),
                    os.path.join("target", "targets", "demo_target", "prj.conf"),
                    os.path.join("target", "targets", "demo_target", "app", "config_load.h")):
            if not os.path.isfile(os.path.join(tmp, rel)):
                failures.append(f"scaffolded target is missing {rel}")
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
    print("✅ [SCAFFOLD_SELFTEST] all 6 templates pass hx validate + the arch guards")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kind", nargs="?", choices=sorted(SCAFFOLDERS),
                        help="extension type to scaffold")
    parser.add_argument("name", nargs="?", help="new unit name ([a-z][a-z0-9_]*)")
    parser.add_argument("--out", default=".", help="output root (default: .)")
    parser.add_argument("--device", default="bms", choices=sorted(PROFILE_POINTS),
                        help="profile device class (profile only, default: bms)")
    parser.add_argument("--product", default="iems",
                        help="owning product for a profile (default: iems)")
    parser.add_argument("--unit-id", type=int, default=1, help="Modbus unit id (profile)")
    parser.add_argument("--base-addr", type=int, default=0,
                        help="first Modbus register address (profile)")
    parser.add_argument("--selftest", action="store_true", help="scaffold every type and run the guards")
    args = parser.parse_args()

    if args.selftest or args.kind == "--selftest":
        return selftest()
    if not args.kind or not args.name:
        parser.error("provide <kind> <name> or --selftest")
    name = check_name(args.name)
    out = os.path.abspath(args.out)
    if args.kind == "profile":
        files = scaffold_profile(name, out, device=args.device, product=args.product,
                                 unit_id=args.unit_id, base_addr=args.base_addr)
    else:
        files = SCAFFOLDERS[args.kind](name, out)
    for path in files:
        print(os.path.relpath(path, out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
