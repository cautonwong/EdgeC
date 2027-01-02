#!/usr/bin/env bash
# Mirror the x86_64 architecture gate step from .github/workflows/ci.yml.
# Usage: ci/scripts/run_arch_gates.sh [--selftest | build-dir [base-ref]]
#
# One shot per build: a build directory that already ran these gates can leave
# the Web UI phony targets pending (ninja keeps reporting "Building Web UI for
# iems/dcu"), so BUILD_FRESHNESS rejects a second run. Rebuild the build
# directory before running the arch gates again.
set -euo pipefail

BUILD_DIR="${1:-build}"
BASE_REF="${2:-origin/main}"
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

# check_binary_sizes.sh hardcodes <root>/build, so this runner links it to the
# chosen build. Accept nothing that already exists: a real in-repo build dir is
# a stray (its hardcoded consumers fail later with a missing library), and a
# symlink we did not create this run belongs to someone else's build.
create_build_link() { # $1 = build directory target
    if [ -e build ] || [ -L build ]; then
        echo "stray build dir in repo" >&2
        return 1
    fi
    ln -s "$1" build
}

run_build_link_selftest() {
    local err
    SELFTEST_TMP="$(mktemp -d)"
    trap 'rm -rf "$SELFTEST_TMP"' EXIT
    mkdir "$SELFTEST_TMP/target"

    if ! ( cd "$SELFTEST_TMP" && create_build_link "$SELFTEST_TMP/target" ); then
        echo "selftest: clean tree was rejected" >&2
        return 1
    fi
    if [ ! -L "$SELFTEST_TMP/build" ] || [ "$(readlink "$SELFTEST_TMP/build")" != "$SELFTEST_TMP/target" ]; then
        echo "selftest: clean tree was not linked to the build dir" >&2
        return 1
    fi
    rm "$SELFTEST_TMP/build"

    mkdir "$SELFTEST_TMP/build"
    if ( cd "$SELFTEST_TMP" && create_build_link "$SELFTEST_TMP/target" ) 2>"$SELFTEST_TMP/err"; then
        echo "selftest: stray build dir was accepted" >&2
        return 1
    fi
    if ! grep -q "stray build dir in repo" "$SELFTEST_TMP/err"; then
        echo "selftest: stray build dir failed without the expected message" >&2
        return 1
    fi
    rmdir "$SELFTEST_TMP/build"

    ln -s "$SELFTEST_TMP/missing" "$SELFTEST_TMP/build"
    if ( cd "$SELFTEST_TMP" && create_build_link "$SELFTEST_TMP/target" ) 2>"$SELFTEST_TMP/err"; then
        echo "selftest: stray build symlink was accepted" >&2
        return 1
    fi
    if ! grep -q "stray build dir in repo" "$SELFTEST_TMP/err"; then
        echo "selftest: stray build symlink failed without the expected message" >&2
        return 1
    fi
    echo "✅ [ARCH_SELFTEST] clean tree linked; stray build dir and symlink rejected"
}

if [ "${1:-}" = "--selftest" ]; then
    run_build_link_selftest
    exit $?
fi

: "${FORMAL_OUT_DIR:?FORMAL_OUT_DIR is required; point it at a log directory outside the repository}"

echo "note: arch gates run once per build; rebuild before rerunning (Web UI phony targets stay pending on a used build)" >&2

# First gate: a sparse/no-checkout commit records a one-file tree; refuse it
# before any build-dependent check (incident d6d6f0ed/c87e5943, see script).
python3 ci/scripts/check_head_tree_completeness.py --root .

if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
    echo "build directory is not configured: $BUILD_DIR" >&2
    exit 2
fi

python3 ci/scripts/check_build_freshness.py --root . --build "$BUILD_DIR"
python3 ci/scripts/check_binary_hardening.py --build "$BUILD_DIR"
python3 ci/scripts/check_systemd_units.py --root .
python3 ci/scripts/check_foundation_purity.py --root .
python3 ci/scripts/check_port_bindings.py --root .
python3 ci/scripts/check_management_plane.py --root .
python3 ci/scripts/check_tsan_policy.py --root .
python3 ci/scripts/check_codeowners.py --root .
python3 ci/scripts/check_plaintext_secrets.py --root .
python3 ci/scripts/check_global_state_placement.py --root . --build "$BUILD_DIR"
python3 ci/scripts/check_uds_bind_security.py --root .
python3 ci/scripts/check_product_symbol_isolation.py --build "$BUILD_DIR"

# check_binary_sizes.sh hardcodes <root>/build, so point it at the chosen build.
create_build_link "$BUILD_DIR"
cleanup() {
    rm -f build
}
trap cleanup EXIT

python3 ci/scripts/run_guard_selftest.py
python3 ci/scripts/check_no_legacy_contract_docs.py --root .
python3 catalog/semantic-dict/validate_dict.py --self-test
python3 catalog/semantic-dict/generate_dict.py --root . --check
python3 catalog/assembly/assemble.py --self-test
python3 catalog/check_catalog.py --root . --selftest
python3 catalog/check_catalog.py --root .
python3 ci/scripts/check_eapp_ci.py --root . --selftest
python3 ci/scripts/check_eapp_ci.py --root .
python3 ci/scripts/check_domain_pack.py --root . --selftest
python3 ci/scripts/check_domain_pack.py --root .
python3 ci/scripts/check_e2e_domain_sample.py --root . --selftest
python3 ci/scripts/check_e2e_domain_sample.py --root .
python3 catalog/importers/import_catalog.py --selftest
python3 examples/dual-ecosystem-contract/check_dict_ids.py --root . --self-test
sh examples/dual-ecosystem-contract/run_checks.sh
python3 tools/rt/rt_detect.py > /dev/null
python3 tools/free/dict_search.py --self-test
python3 tools/free/profile_check.py --self-test
python3 tools/free/profile_check.py
python3 catalog/soc/check_soc.py --root . --selftest
python3 catalog/soc/check_soc.py --root .
python3 ci/scripts/check_hx_ci.py --root . --selftest
python3 ci/scripts/check_hx_ci.py --root .
python3 ci/scripts/run_mutation_guards.py --build "$BUILD_DIR"
python3 ci/scripts/check_architecture_graph.py --root . --compile-commands "$BUILD_DIR/compile_commands.json"
python3 ci/scripts/check_ci_gate_parity.py --root .
python3 ci/scripts/check_dcu_698_catalog.py --root .
python3 ci/scripts/check_dcu_698_registry.py --root .
python3 ci/scripts/check_dcu_product_line.py --root . --selftest
python3 ci/scripts/check_iems_point_mapping.py --root .
python3 ci/scripts/check_backward_compat.py --root .
python3 ci/scripts/check_protocol_id_isolation.py --root .
python3 ci/scripts/check_sbom.py --out "$BUILD_DIR/sbom"
python3 ci/generate_sbom.py --root . --out "$BUILD_DIR/sbom"
python3 ci/scripts/check_component_budgets.py --root . --build "$BUILD_DIR"
python3 ci/scripts/check_product_budgets.py --root . --build "$BUILD_DIR"
python3 ci/scripts/check_resource_discipline.py --root .
./ci/scripts/check_component_targets.sh "$BUILD_DIR"
./scripts/check_no_old_src.sh
./scripts/check_symbols_baseline.sh
STRICT_CORE_GATE=1 ./scripts/check_core_symbols.sh
STRICT_CORE_GATE=1 ./scripts/check_core_readonly.sh "$BASE_REF"
./scripts/check_binary_sizes.sh | tee "$BUILD_DIR/size_report.txt"
./ci/scripts/check_formal.sh ${FORMAL_STRICT:+--strict}
./ci/scripts/check_formal_negative.sh ${FORMAL_STRICT:+--strict}
python3 ci/scripts/check_formal_sync.py --root . --strict
python3 ci/scripts/check_formal_isolation.py --root .
