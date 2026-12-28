#!/usr/bin/env python3
"""Foundation include purity guard.

`foundation/include/` is a shared low-level surface: core PODs/utilities,
universal primitive ports, pure wire codecs and pure math. Business or
component ports belong to the consumer that defines them. This guard pins the
exact allowlist so a domain header cannot be re-added to the foundation
surface unnoticed.
"""

import argparse
import os
import sys

ALLOWED = frozenset(
    """
    edge_common.h
    edge_common_types.h
    edge_crc16.h
    edge_version.h
    edge_tlv.h
    queue.h
    net_buf.h
    edge_allocator_port.h
    edge_clock_port.h
    edge_log.h
    hal_crypto.h
    edge_thread_port.h
    can_codec.h
    cia402.h
    dlms_codec.h
    dlms_cosem.h
    dlms_hdlc.h
    dlt645_codec.h
    dlt698_codec.h
    iec101_link.h
    iec104_apci.h
    iec_asdu.h
    iec_cp56time.h
    ipc_binary_flow_codec.h
    modbus_codec.h
    sparkplug_b.h
    ydt1363_codec.h
    simd_cdd_codec.h
    edge_linalg.h
    edge_dsp.h
    edge_motor.h
    """.split()
)


def scan(root):
    include_dir = os.path.join(root, "foundation", "include")
    violations = []
    # W2-01b: the six-layer tree has no root include/ dumping ground. Ports
    # belong to their consumer component/domain include dirs.
    if os.path.isdir(os.path.join(root, "include")):
        violations.append("TOP_LEVEL_INCLUDE include/ (root port surface is forbidden)")
    for dirpath, dirnames, filenames in os.walk(include_dir):
        dirnames[:] = sorted(d for d in dirnames if d != ".git")
        for name in sorted(filenames):
            if not name.endswith(".h"):
                continue
            rel = os.path.relpath(os.path.join(dirpath, name), root).replace("\\", "/")
            if name not in ALLOWED:
                violations.append(f"FOUNDATION_IMPURITY {rel}")
    return violations


def main():
    parser = argparse.ArgumentParser(description="Check foundation/include allowlist.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    include_dir = os.path.join(root, "foundation", "include")
    if not os.path.isdir(include_dir):
        print(f"❌ [FOUNDATION_PURITY] missing directory {include_dir}")
        return 1
    violations = scan(root)
    if violations:
        print("❌ [FOUNDATION_PURITY] forbidden header placement:")
        for item in violations:
            print(f"   - {item}")
        return 1
    print("✅ [FOUNDATION_PURITY] foundation/include matches the strict allowlist.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
