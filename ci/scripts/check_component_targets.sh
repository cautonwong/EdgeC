#!/bin/sh
# Build each reusable component target on its own. This catches a component that
# only builds because a sibling target happened to be built first.
#
# The component set comes from the shared six-layer layout table in
# ci/scripts/c_source_scan.py (component.meta under the four reusable layers);
# the pre-W2-01b modules/ and adapters/ globs matched nothing after the layout
# move and this gate failed on the dead roots instead of building anything.
set -eu
BUILD_DIR="${1:-build}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

metas=$(python3 - "$ROOT" <<'PY'
import os
import sys

root = sys.argv[1]
sys.path.insert(0, os.path.join(root, "ci", "scripts"))
from c_source_scan import NON_TARGET_LAYERS, SHARED_PRUNE_DIRS  # noqa: E402

found = []
for layer in NON_TARGET_LAYERS:
    base = os.path.join(root, layer)
    if not os.path.isdir(base):
        continue
    for dirpath, dirnames, filenames in os.walk(base):
        dirnames[:] = [d for d in dirnames if d not in SHARED_PRUNE_DIRS]
        if "component.meta" in filenames:
            found.append(os.path.relpath(dirpath, root))
print("\n".join(sorted(found)))
PY
)
if [ -z "$metas" ]; then
    echo "[component-target] no component.meta under the six-layer roots" >&2
    exit 1
fi

for rel in $metas; do
    dir="$ROOT/$rel"
    target=$(sed -n 's/^add_library(\([A-Za-z0-9_]*\).*/\1/p' "$dir/CMakeLists.txt" | head -1)
    if [ -z "$target" ]; then
        echo "[component-target] $dir: no add_library target" >&2
        exit 1
    fi
    echo "[component-target] $target"
    cmake --build "$BUILD_DIR" --target "$target" -j "${JOBS:-4}"
done
echo "[component-target] all targets built"
