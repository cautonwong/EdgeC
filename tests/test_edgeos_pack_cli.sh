#!/usr/bin/env bash
# CLI journey: keygen, build, verify, determinism and rejection of the wrong key.
set -euo pipefail

pack="$1"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

"$pack" keygen --out-dir "$work/keys" >/dev/null
test -f "$work/keys/edgec-eapp.seed"
test -f "$work/keys/edgec-eapp.pub"

cat > "$work/app.json" <<'JSON'
{"abi":1,"id":"demo-app","version":"1.2.3","language":"c","execution_profile":"wasm","entry":"app.wasm","limits":{"heapKb":1,"storageKb":1,"cpuMsPerSec":1,"callsPerSec":1,"publishPerSec":1}}
JSON
printf '\x00asm\x01\x00\x00\x00' > "$work/app.wasm"

"$pack" build --manifest "$work/app.json" --wasm "$work/app.wasm" \
    --seed "$work/keys/edgec-eapp.seed" --out "$work/app.eapp"
"$pack" verify --package "$work/app.eapp" --pubkey "$work/keys/edgec-eapp.pub" |
    grep -q 'id=demo-app version=1.2.3'

"$pack" build --manifest "$work/app.json" --wasm "$work/app.wasm" \
    --seed "$work/keys/edgec-eapp.seed" --out "$work/app2.eapp"
cmp "$work/app.eapp" "$work/app2.eapp"

"$pack" keygen --out-dir "$work/other" >/dev/null
if "$pack" verify --package "$work/app.eapp" --pubkey "$work/other/edgec-eapp.pub" 2>/dev/null; then
    echo "wrong key accepted" >&2
    exit 1
fi

if "$pack" keygen --out-dir "$work/keys" 2>/dev/null; then
    echo "keygen overwrote an existing key" >&2
    exit 1
fi

{ printf '%062s' '' | tr ' ' '0'; printf 'zz'; } > "$work/bad.seed"
if "$pack" build --manifest "$work/app.json" --wasm "$work/app.wasm" \
    --seed "$work/bad.seed" --out "$work/bad.eapp" 2>/dev/null; then
    echo "non-hex seed accepted" >&2
    exit 1
fi

# Script profile: --payload accepts stripped JS and enforces entry_sha256.
printf "const value = 1;\n" > "$work/main.js"
script_sha="$(sha256sum "$work/main.js" | awk '{print $1}')"
cat > "$work/script.json" <<JSON
{"abi":2,"id":"script-app","version":"1.0.0","language":"ts","execution_profile":"script","entry":"main.js","entry_sha256":"$script_sha","limits":{"heapKb":64,"storage_kb":16,"cpuMsPerSec":500},"capabilities":{"tags":{"read":["U_A"]},"points":{"publish":["app.script-app.value"]},"log":true}}
JSON
"$pack" build --manifest "$work/script.json" --payload "$work/main.js" \
    --seed "$work/keys/edgec-eapp.seed" --out "$work/script.eapp"
"$pack" verify --package "$work/script.eapp" --pubkey "$work/keys/edgec-eapp.pub" |
    grep -q 'id=script-app version=1.0.0'

cat > "$work/script_bad.json" <<JSON
{"abi":2,"id":"script-app","version":"1.0.0","language":"ts","execution_profile":"script","entry":"main.js","entry_sha256":"0000000000000000000000000000000000000000000000000000000000000000","limits":{"heapKb":64,"storage_kb":16},"capabilities":{"tags":{"read":["U_A"]},"log":true}}
JSON
if "$pack" build --manifest "$work/script_bad.json" --payload "$work/main.js" \
    --seed "$work/keys/edgec-eapp.seed" --out "$work/script_bad.eapp" 2>/dev/null; then
    echo "script entry_sha256 mismatch accepted" >&2
    exit 1
fi

echo "cli ok"
