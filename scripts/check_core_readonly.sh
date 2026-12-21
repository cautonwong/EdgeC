#!/usr/bin/env bash
# ==============================================================================
# EdgeOS Anti-Entropy Gate: Check Read-Only Core Violations
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

valid_ref() {
    git -C "${ROOT_DIR}" rev-parse --verify --quiet "${1}^{commit}" >/dev/null 2>&1
}

if [ "$#" -eq 0 ]; then
    BASE_REF=""
    for candidate in origin/main HEAD~1; do
        if valid_ref "$candidate"; then
            BASE_REF="$candidate"
            break
        fi
    done
    if [ -z "$BASE_REF" ]; then
        echo "❌ [ARCH-GATE FAIL] No usable base ref (origin/main or HEAD~1) found." >&2
        exit 2
    fi
else
    BASE_REF="$1"
    if [ -z "$BASE_REF" ] || [[ "$BASE_REF" =~ ^0+$ ]]; then
        # CI sends an empty/zero GitHub event.before for new refs; fall back
        # only to a validated commit instead of silently masking diffs.
        if valid_ref "HEAD~1"; then
            echo "ℹ️  [ARCH-GATE] Empty/all-zero BASE_REF; using validated fallback HEAD~1"
            BASE_REF="HEAD~1"
        else
            echo "❌ [ARCH-GATE FAIL] Empty BASE_REF and HEAD~1 is not a valid commit." >&2
            exit 2
        fi
    elif ! valid_ref "$BASE_REF"; then
        echo "❌ [ARCH-GATE FAIL] BASE_REF '${BASE_REF}' is not a valid commit; refusing to skip the gate." >&2
        exit 2
    fi
fi

echo "🔍 Checking PR diff against ${BASE_REF} for protected core modifications..."

WHITELIST_FILE="${ROOT_DIR}/contracts/schema/core_readonly_whitelist.txt"

CHANGED_CORE_FILES=$(git -C "${ROOT_DIR}" diff --name-only "${BASE_REF}"...HEAD -- components/edge_core/ foundation/include/contract_data_types.h foundation/include/edge_common.h foundation/include/edge_tlv.h foundation/include/edge_version.h)

UNAUTHORIZED_CHANGES=()
if [ -n "$CHANGED_CORE_FILES" ]; then
    while IFS= read -r file; do
        [ -z "$file" ] && continue
        if [ -f "$WHITELIST_FILE" ] && sed 's/#.*//; s/[[:space:]]*$//' "$WHITELIST_FILE" | grep -v '^[[:space:]]*$' | grep -Fxq "$file"; then
            echo "ℹ️  [ARCH-GATE INFO] Approved whitelist exemption for: $file"
        else
            UNAUTHORIZED_CHANGES+=("$file")
        fi
    done <<< "$CHANGED_CORE_FILES"
fi

if [ ${#UNAUTHORIZED_CHANGES[@]} -gt 0 ]; then
    echo "⚠️  [ARCH-GATE WARNING] The following unauthorized protected core files were modified:"
    for f in "${UNAUTHORIZED_CHANGES[@]}"; do
        echo "   ❌ $f"
    done
    echo ""
    echo "🚨 Rule R-08 Violation: 'components/edge_core' and 'foundation/include/contract_data_types.h foundation/include/edge_common.h foundation/include/edge_tlv.h foundation/include/edge_version.h' are read-only assets."
    echo "👉 Modifications require explicit Architecture Committee double sign-off in contracts/schema/core_readonly_whitelist.txt."
    if [ "${STRICT_CORE_GATE:-0}" = "1" ]; then
        echo "❌ Strict mode enabled: Failing build!"
        exit 1
    fi
else
    echo "✅ [ARCH-GATE PASS] No unauthorized protected core files were modified (all diffs match approved whitelist)."
fi
