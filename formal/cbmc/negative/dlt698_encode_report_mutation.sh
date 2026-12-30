#!/usr/bin/env bash
set -euo pipefail

: "${ROOT_DIR:?ROOT_DIR is required}"
: "${FORMAL_OUT_DIR:?FORMAL_OUT_DIR is required}"
: "${CBMC_BIN:?CBMC_BIN is required}"
: "${ARTIFACT:?ARTIFACT is required}"

SOURCE="components/dlt698_codec/src/dlt698_codec.c"
LOG_DIR="$FORMAL_OUT_DIR/negative"
LOG="$LOG_DIR/$(basename "${BASH_SOURCE[0]}" .sh).log"
mkdir -p "$LOG_DIR"

tmp_dir="$(mktemp -d)"
trap 'rm -rf "$tmp_dir"' EXIT
cp "$ROOT_DIR/$SOURCE" "$tmp_dir/dlt698_codec.c"
python3 - "$tmp_dir/dlt698_codec.c" <<'PY'
import sys

path = sys.argv[1]
text = open(path, encoding="utf-8").read()
guard = "    if (need > cap) return -1;\n\n    size_t off = 0;"
replace = "\n    size_t off = 0;"
if text.count(guard) != 1:
    sys.exit(f"guard occurrence count is {text.count(guard)}, expected 1")
open(path, "w", encoding="utf-8").write(text.replace(guard, replace, 1))
PY

INCLUDES=(-I"$ROOT_DIR/foundation/include" -I"$ROOT_DIR/components/dlt698_codec/include")
for dep_include in "$ROOT_DIR/.local/linux-x86_64/include" "$ROOT_DIR/.local/linux-aarch64/include"; do
    [ -d "$dep_include" ] && INCLUDES+=(-I"$dep_include")
done

rc=0
timeout 60 "$CBMC_BIN" "$ROOT_DIR/$ARTIFACT" \
    -DDLT698_CODEC_SOURCE="\"$tmp_dir/dlt698_codec.c\"" -DFORMAL_MAX_LEN=12 \
    "${INCLUDES[@]}" --bounds-check --pointer-check --div-by-zero-check \
    --signed-overflow-check --conversion-check --unwind 13 --unwinding-assertions \
    >"$LOG" 2>&1 || rc=$?
[ "$rc" -ne 124 ] || { echo "CBMC timed out on the mutated copy: $LOG" >&2; exit 1; }
[ "$rc" -ne 0 ] || { echo "mutated copy still verified; the guard is not load-bearing: $LOG" >&2; exit 1; }
grep -qE '\[dlt698_encode_report_notification\.(pointer_dereference|array_bounds)\.[0-9]+\].*: FAILURE' "$LOG" || {
    echo "expected dlt698_encode_report_notification out-of-bounds FAILURE not found: $LOG" >&2
    exit 1
}
