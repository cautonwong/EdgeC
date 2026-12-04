#!/usr/bin/env bash
# Negative case for formal/cbmc/point_store_bounds.c: delete the write() handle
# bounds guard in a temporary copy of point_store.c. CBMC must report a pointer
# outside object bounds (or the harness's -ERANGE assertion), proving the proof
# is anchored on the guard rather than passing vacuously.
set -euo pipefail

ROOT_DIR="${ROOT_DIR:?ROOT_DIR is required}"
FORMAL_OUT_DIR="${FORMAL_OUT_DIR:?FORMAL_OUT_DIR is required}"
CBMC_BIN="${CBMC_BIN:?CBMC_BIN is required}"
ARTIFACT="${ARTIFACT:?ARTIFACT is required}"

LOG_DIR="$FORMAL_OUT_DIR/negative"
mkdir -p "$LOG_DIR"
LOG="$LOG_DIR/point_store_bounds_mutation.log"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

cp "$ROOT_DIR/components/data_plane/point_store/src/point_store.c" "$TMP_DIR/"
cp "$ROOT_DIR/components/data_plane/point_store/include/"*.h "$TMP_DIR/"
cp "$ROOT_DIR/domain/common/include/domain_common.h" "$TMP_DIR/"

python3 - "$TMP_DIR/point_store.c" <<'PY'
import sys

path = sys.argv[1]
with open(path, encoding="utf-8") as handle:
    text = handle.read()
needle = "    if (handle >= st->total_cap) {\n        return -ERANGE;\n    }\n"
if text.count(needle) < 1:
    sys.exit("mutation target not found in point_store.c")
# The first occurrence is the write() guard; read() keeps its own guard.
with open(path, "w", encoding="utf-8") as handle:
    handle.write(text.replace(needle, "", 1))
PY

rc=0
"$CBMC_BIN" "$ARTIFACT" \
    -I"$TMP_DIR" -I"$ROOT_DIR/foundation/include" \
    -DPOINT_STORE_SOURCE='"point_store.c"' \
    -DFORMAL_MAX_LEN=6 \
    --bounds-check --pointer-check --div-by-zero-check --signed-overflow-check \
    --conversion-check --unwind 7 --unwinding-assertions >"$LOG" 2>&1 || rc=$?

if [ "$rc" -eq 0 ]; then
    echo "mutation survived: CBMC still verified the guardless write path" >&2
    exit 1
fi
if ! grep -Eq 'FAILURE|VERIFICATION FAILED' "$LOG"; then
    echo "mutation failed for an unexpected reason; see $LOG" >&2
    cat "$LOG" >&2
    exit 1
fi
