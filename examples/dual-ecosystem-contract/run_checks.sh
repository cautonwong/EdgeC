#!/bin/sh
# Stage 3B dual-ecosystem contract: one-shot verification.
#   1. generator unit tests (validation negative cases)
#   2. regenerate artefacts + --check (checked-in copies are fresh)
#   3. cross-artefact consistency (source vs 3 outputs)
#   4. shared CRC16 host test (independent known-answer vectors)
#   5. shared header vs foundation header output diff (no drift)
#   6. modular-001 style inclusion probe: -std=c11 -Wall -Wextra
#      -Werror -pedantic, no OS headers, nm -u empty (zero malloc/IO)
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

echo "== 1. generator unit tests"
python3 "$ROOT/tools/point_table/test_gen_point_table.py"

echo "== 2. regenerate + freshness check"
python3 "$ROOT/tools/point_table/gen_point_table.py" \
    "$HERE/points.yaml" --out-dir "$HERE/generated"
python3 "$ROOT/tools/point_table/gen_point_table.py" \
    "$HERE/points.yaml" --out-dir "$HERE/generated" --check

echo "== 3. cross-artefact consistency"
python3 "$HERE/check_consistency.py"

echo "== 4. shared CRC16 host test"
"$CC" -std=c11 -Wall -Wextra -Werror -pedantic \
    "$HERE/shared_codec/test_edge_crc16.c" -o "$TMP/test_edge_crc16"
"$TMP/test_edge_crc16" | tee "$TMP/shared.out"

echo "== 5. shared vs foundation header (drift diff)"
"$CC" -std=c11 -Wall -Wextra -Werror -pedantic \
    -I"$ROOT/foundation/include" \
    "$HERE/shared_codec/crc_probe_foundation.c" -o "$TMP/crc_probe_foundation"
"$TMP/crc_probe_foundation" > "$TMP/foundation.out"
grep -E '^crc16_' "$TMP/shared.out" > "$TMP/shared.lines"
diff -u "$TMP/foundation.out" "$TMP/shared.lines"
echo "no drift: shared header matches foundation original"

echo "== 6. modular-001 style inclusion probe"
# -fno-stack-protector mirrors the bare-metal toolchain: the host
# default would otherwise inject __stack_chk_fail, an OS-runtime symbol
# that says nothing about the shared sources themselves.
"$CC" -std=c11 -Wall -Wextra -Werror -pedantic -fno-stack-protector -c \
    "$HERE/shared_codec/fw_include_probe.c" -o "$TMP/fw_include_probe.o"
if nm -u "$TMP/fw_include_probe.o" | grep -q .; then
    echo "FAIL: firmware probe has undefined symbols:" >&2
    nm -u "$TMP/fw_include_probe.o" >&2
    exit 1
fi
echo "nm -u empty: zero malloc, zero OS/IO symbols"
# No OS headers in the shared component or generated firmware table.
if grep -E '#include[[:space:]]*<(stdio|stdlib|pthread|unistd|sys/)' \
        "$HERE/shared_codec/edge_crc16.h" \
        "$HERE/shared_codec/fw_include_probe.c" \
        "$HERE/generated/point_table_fw.h"; then
    echo "FAIL: OS header leaked into firmware-side sources" >&2
    exit 1
fi
echo "no OS headers in firmware-side sources"
echo "run_checks: ALL PASSED"
