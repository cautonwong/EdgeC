#!/bin/sh
# Dual-ecosystem contract verification (scheme B, Stage 3 review fix).
# Point tables: hx (cautonwong/eureka) + edge_point_mapping is the
# single source; the Stage 3 gen_point_table.py dialect was retired.
# Semantics: catalog/semantic-dict is the object-semantics source;
# firmware aligns to dict IDs, existence-checked here and in CI.
#   1. fw dict ID alignment (+ mutation self-test)
#   2. hx validates the real edge_point_mapping files targets consume
#   3. shared CRC16 host test (foundation/include single source)
#   4. production path reaches same header; exactly one copy exists
#   5. modular-001 style inclusion probe: -std=c11 -Wall -Wextra
#      -Werror -pedantic, no OS headers, nm -u empty
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

echo "== 1. fw dict ID alignment"
python3 "$HERE/check_dict_ids.py" --root "$ROOT" --self-test

echo "== 2. hx edge_point_mapping single source"
HX="$ROOT/.local/linux-x86_64/bin/hx"
if [ -x "$HX" ]; then
    "$HX" schema validate "$ROOT/targets/iems/mappings/iems_modbus_mapping.yaml"
    for profile in "$ROOT"/targets/iems/mappings/profiles/*.yaml; do
        "$HX" schema validate "$profile"
    done
    echo "hx validates iems mapping + profiles"
else
    echo "WARNING: hx not present at $HX (x86_64 pinned tool); edge_point_mapping NOT validated by hx in this run" >&2
    if [ "${EDGEC_REQUIRE_HX:-0}" = "1" ]; then
        echo "ERROR: EDGEC_REQUIRE_HX=1 but hx missing; failing closed" >&2
        exit 1
    fi
fi

echo "== 3. shared CRC16 host test (foundation single source)"
"$CC" -std=c11 -Wall -Wextra -Werror -pedantic \
    -I"$ROOT/foundation/include" \
    "$HERE/shared_codec/test_edge_crc16.c" -o "$TMP/test_edge_crc16"
"$TMP/test_edge_crc16" | tee "$TMP/shared.out"

echo "== 4. production path + single-copy assertion"
"$CC" -std=c11 -Wall -Wextra -Werror -pedantic \
    -I"$ROOT/foundation/include" \
    "$HERE/shared_codec/crc_probe_foundation.c" -o "$TMP/crc_probe_foundation"
"$TMP/crc_probe_foundation" > "$TMP/foundation.out"
grep -E '^crc16_' "$TMP/shared.out" > "$TMP/shared.lines"
diff -u "$TMP/foundation.out" "$TMP/shared.lines"
copies=$(grep -rl --include="*.h" --include="*.c" "crc ^= 0xA001" \
    "$ROOT/foundation/include" "$HERE" | wc -l)
[ "$copies" -eq 1 ] || { echo "FAIL: $copies CRC16 copies" >&2; exit 1; }
echo "single CRC16 source: foundation/include/edge_crc16.h"

echo "== 5. modular-001 style inclusion probe"
# -fno-stack-protector mirrors the bare-metal toolchain: the host
# default would otherwise inject __stack_chk_fail, an OS-runtime symbol
# that says nothing about the shared sources themselves.
"$CC" -std=c11 -Wall -Wextra -Werror -pedantic -fno-stack-protector \
    -I"$ROOT/foundation/include" -c \
    "$HERE/shared_codec/fw_include_probe.c" -o "$TMP/fw_include_probe.o"
if nm -u "$TMP/fw_include_probe.o" | grep -q .; then
    echo "FAIL: firmware probe has undefined symbols:" >&2
    nm -u "$TMP/fw_include_probe.o" >&2
    exit 1
fi
echo "nm -u empty: zero malloc, zero OS/IO symbols"
if grep -E '#include[[:space:]]*<(stdio|stdlib|pthread|unistd|sys/)' \
        "$ROOT/foundation/include/edge_crc16.h" \
        "$HERE/shared_codec/fw_include_probe.c"; then
    echo "FAIL: OS header leaked into firmware-side sources" >&2
    exit 1
fi
echo "no OS headers in firmware-side sources"
echo "run_checks: ALL PASSED"
