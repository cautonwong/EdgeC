#!/usr/bin/env bash
# Complete non-WSL real-Linux CI window in one command.
#
# Mirrors .github/workflows/ci.yml (x86_64 matrix) plus the privileged and
# architecture/formal gates that WSL cannot run: COVERAGE=ON, ASan, strict
# UBSan (halt_on_error=1), TSan (vm.mmap_rnd_bits=28), privileged
# app_platform_e2e + test_edge_launcher (mount-ns / cgroup v2), arch gates,
# strict formal + negative, and the guard refutation suite.
#
# Usage (verbatim on a real Linux host/runner, from anywhere):
#   ./ci/scripts/run_real_linux_verification.sh
#
# Environment:
#   BASE_REF   diff base for the core-readonly gate (default: origin/main)
#   LOG_DIR    evidence directory (default: /tmp/edgec-real-linux-<UTC stamp>)
#   JOBS       build/test parallelism (default: nproc)
#
# Exit code 0 only when every step passed. WSL is refused: TSan and mount
# namespaces are environment-blocked there, so a WSL run would not be evidence.

set -uo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BASE_REF="${BASE_REF:-origin/main}"
JOBS="${JOBS:-$(nproc)}"
STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
LOG_DIR="${LOG_DIR:-/tmp/edgec-real-linux-$STAMP}"
# Builds stay out of the checkout: an in-tree build dir is a stray the source
# guards reject and leaves the worktree dirty.
BUILD_ROOT="${BUILD_ROOT:-/tmp/edgec-build/real-linux-$STAMP}"
mkdir -p "$LOG_DIR" "$BUILD_ROOT"

if grep -qi microsoft /proc/version 2>/dev/null; then
    echo "refusing WSL: run this window on a real Linux host (TSan/mount-ns are WSL-blocked)" >&2
    exit 2
fi

cd "$ROOT_DIR" || exit 2
# ci.yml exports the vendored libs before every test step; without this the
# tests and the privileged sudo step (which expands $LD_LIBRARY_PATH under
# `set -u`) fail on a real host.
case "$(uname -m)" in
    x86_64) LOCAL_LIB="$ROOT_DIR/.local/linux-x86_64/lib" ;;
    aarch64) LOCAL_LIB="$ROOT_DIR/.local/linux-aarch64/lib" ;;
    *) LOCAL_LIB="" ;;
esac
if [ -n "$LOCAL_LIB" ] && [ -d "$LOCAL_LIB" ]; then
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$LOCAL_LIB"
else
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
fi
SUMMARY="$LOG_DIR/summary.txt"
: >"$SUMMARY"
FAIL=0

note() { echo "$1" | tee -a "$SUMMARY"; }
mark() {
    note "$1 rc=$2"
    [ "$2" -eq 0 ] || FAIL=1
}
run_step() { # $1 = label, rest = command
    local label="$1"
    shift
    local log="$LOG_DIR/${label}.log"
    "$@" >"$log" 2>&1
    local rc=$?
    mark "$label" "$rc"
    [ "$rc" -eq 0 ] || tail -30 "$log" >&2
    return 0
}

note "WINDOW start $(date -u +%FT%TZ) head=$(git rev-parse HEAD) base=$BASE_REF jobs=$JOBS"
note "LAYOUT: builds at $BUILD_ROOT/{cov,asan,ubsan,tsan} (out-of-tree; source stays clean)"

# TSAN needs the documented ASLR entropy; Ubuntu runners allow sudo.
if [ -e /proc/sys/vm/mmap_rnd_bits ]; then
    if ! sudo -n sysctl -w vm.mmap_rnd_bits=28 >"$LOG_DIR/tsan-sysctl.log" 2>&1; then
        sudo sysctl -w vm.mmap_rnd_bits=28 >>"$LOG_DIR/tsan-sysctl.log" 2>&1
    fi
    mark tsan_sysctl $?
    note "tsan_mmap_rnd_bits=$(cat /proc/sys/vm/mmap_rnd_bits 2>/dev/null || echo unknown)"
fi

# ---------------------------------------------------------------------------
# Sanitizer + coverage matrix (same configure args as ci.yml)
# ---------------------------------------------------------------------------
declare -A CMAKE_ARGS=(
    [cov]="-DCOVERAGE=ON"
    [asan]="-DENABLE_ASAN=ON"
    [ubsan]="-DENABLE_UBSAN=ON"
    [tsan]="-DENABLE_TSAN=ON"
)
declare -A TEST_ENV=(
    [cov]=""
    [asan]="ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:exitcode=66"
    [ubsan]="UBSAN_OPTIONS=halt_on_error=1:exitcode=66"
    [tsan]="TSAN_OPTIONS=halt_on_error=1:exitcode=66"
)
for cfg in cov asan ubsan tsan; do
    b="$BUILD_ROOT/$cfg"
    rm -rf "$b"
    run_step "${cfg}_configure" cmake -S "$ROOT_DIR" -B "$b" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON ${CMAKE_ARGS[$cfg]}
    run_step "${cfg}_build" cmake --build "$b" -j"$JOBS"
    # shellcheck disable=SC2086
    if [ -f "$b/CMakeCache.txt" ]; then
        ( cd "$b" && env ${TEST_ENV[$cfg]} ctest -E '^app_platform_e2e$' \
            --output-on-failure -j"$JOBS" ) >"$LOG_DIR/${cfg}_ctest.log" 2>&1
        mark "${cfg}_ctest" $?
    else
        mark "${cfg}_ctest" 99
    fi
done

# Warning gate against the coverage build log (x86_64 only in ci.yml).
python3 ci/scripts/check_build_warnings.py --log "$LOG_DIR/cov_build.log" --root . \
    >"$LOG_DIR/build_warnings.log" 2>&1
mark build_warnings $?

# GCC static analyzer: the ledger must stay empty (ci.yml x86_64 step).
python3 ci/scripts/run_fanalyzer.py --build "$BUILD_ROOT/cov" --jobs "$JOBS" \
    >"$LOG_DIR/fanalyzer.log" 2>&1
mark fanalyzer $?

# Coverage capture + six-layer floor.
COV="$BUILD_ROOT/cov"
lcov --capture --directory "$COV" --output-file "$COV/coverage.info" \
    --ignore-errors gcov,source >"$LOG_DIR/lcov_capture.log" 2>&1
mark lcov_capture $?
lcov --remove "$COV/coverage.info" '/usr/*' '*/tests/*' '*/third-party/*' \
    --output-file "$COV/coverage_clean.info" --ignore-errors gcov,source \
    >"$LOG_DIR/lcov_remove.log" 2>&1
mark lcov_remove $?
lcov --list "$COV/coverage_clean.info" >"$LOG_DIR/coverage_table.log" 2>&1
mark lcov_list $?
python3 ci/scripts/check_coverage.py --info "$COV/coverage_clean.info" --root . \
    >"$LOG_DIR/coverage_check.log" 2>&1
mark coverage_check $?

# ---------------------------------------------------------------------------
# Privileged surfaces: real launcher sandbox (mount ns / cgroup v2).
# ---------------------------------------------------------------------------
if [ -f "$COV/CMakeCache.txt" ]; then
    ( cd "$COV" && sudo -E env PATH="$PATH" LD_LIBRARY_PATH="$LD_LIBRARY_PATH" \
        ASAN_OPTIONS=detect_leaks=0:halt_on_error=1:exitcode=66 \
        ctest -R '^(app_platform_e2e|test_edge_launcher)$' --output-on-failure ) \
        >"$LOG_DIR/privileged_e2e.log" 2>&1
    mark privileged_e2e $?
else
    mark privileged_e2e 99
fi

# ---------------------------------------------------------------------------
# Architecture + formal + guard refutation (strict).
# ---------------------------------------------------------------------------
FORMAL_STRICT=1 BASE_REF="$BASE_REF" FORMAL_OUT_DIR="$LOG_DIR/formal-arch" \
    ./ci/scripts/run_arch_gates.sh "$COV" "$BASE_REF" >"$LOG_DIR/arch_gates.log" 2>&1
mark arch_gates $?
FORMAL_OUT_DIR="$LOG_DIR/formal" ./ci/scripts/check_formal.sh --strict \
    >"$LOG_DIR/formal_strict.log" 2>&1
mark formal_strict $?
FORMAL_OUT_DIR="$LOG_DIR/formal-negative" ./ci/scripts/check_formal_negative.sh --strict \
    >"$LOG_DIR/formal_negative.log" 2>&1
mark formal_negative $?
python3 ci/scripts/run_guard_selftest.py >"$LOG_DIR/guard_selftest.log" 2>&1
mark guard_selftest $?

note "WINDOW end $(date -u +%FT%TZ) head=$(git rev-parse HEAD) fail=$FAIL"
note "evidence: $LOG_DIR"
exit "$FAIL"
