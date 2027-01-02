#!/bin/sh
# verify_package.sh - Orange Pi 5 Plus (RK3588, arm64) EdgeOS package checks.
#
# Batch L / issue #650 preparation only: this script has NOT been run on the
# target board in this batch.  It is written so that `check` runs the static
# subset on an x86_64 development host and reports real-board checks as SKIP.
#
# Subcommands:
#   check   read-only checks: architecture, package sha256 manifest, package
#           layout, ldd, unit files + systemd-analyze verify, default configs
#           and permissions, SBOM JSON; also observes current service state
#           and boot-journal errors read-only when the package is installed.
#   start   enable + start edgeos-launcher-helper, edgeos-launcher, edge-iems,
#           edge-dcu (helper before launcher); wait for is-active, MainPID and
#           the four UDS sockets; check journal.
#   stop    stop the four units in reverse order; wait for inactive, process
#           and socket cleanup (idempotent).
#   status  read-only unit/socket status report.
#
# Options:
#   --root DIR          Installed root to inspect (default /).
#   --package FILE      Inspect an EdgeOS .tar.gz/.tgz or .deb artifact for
#                       `check` (extracted to a temporary directory).
#   --sha256-file FILE  sha256sum-format manifest containing the package digest.
#   --sha256 HEX        Expected sha256 digest of --package (alternative to
#                       --sha256-file).
#
# Exit codes: 0 = no FAIL (SKIP allowed), 1 = at least one FAIL, 2 = usage or
# unreadable input.  Every check prints PASS/FAIL/SKIP plus an evidence line.
#
# Paths are the package layout verified by ci/scripts/check_package_contents.py
# and installed by cmake/EdgePackaging.cmake, packaging/debian/postinst and
# targets/*/systemd/edge-*.service.

set -eu

UNITS="edgeos-launcher-helper.service edgeos-launcher.service edge-iems.service edge-dcu.service"
UNIT_DIR="/usr/lib/systemd/system"
REQUIRED_BINS="/usr/bin/iems /usr/bin/dcu /usr/libexec/edgeos/edgeos-launcher-helper /usr/libexec/edgeos/edgeos-launcher /usr/libexec/edgeos/app-host /usr/bin/appctl"
REQUIRED_DOCS="/usr/share/doc/edgec/LICENSE /usr/share/doc/edgec/NOTICE /usr/share/doc/edgec/README.md /usr/lib/sysusers.d/edgec.conf /usr/lib/tmpfiles.d/edgec.conf"
CONFIGS="/etc/edgec/iems.json /etc/edgec/dcu.json /etc/edgec/zlog.conf /etc/edgec/README.md /etc/edgeos/launcher-peers.conf /etc/edgeos/README.md"
SBOMS="/usr/share/doc/edgec/sbom.spdx.json /usr/share/doc/edgec/sbom.cyclonedx.json"
SOCKETS="/run/edgeos-helper/helper.sock /run/edgeos/launcher.sock /run/edgec/iems.sock /run/edgec/dcu.sock"

PASS=0
FAIL=0
SKIP=0

ROOT=/
ROOT_EXPLICIT=0
PACKAGE=
SHA256_FILE=
SHA256_EXPECT=
CMD=
TMP_CLEAN=
SRC_MODE=0
REPO=
MODE=installed
JSON_TOOL=

usage() {
    cat >&2 <<'EOF'
usage: verify_package.sh [options] <check|start|stop|status>
  --root DIR         installed root to inspect (default /)
  --package FILE     inspect EdgeOS-*.tar.gz/.tgz or EdgeOS-*.deb (check only)
  --sha256-file FILE sha256sum-format manifest for --package
  --sha256 HEX       expected sha256 of --package
EOF
    exit 2
}

cleanup() {
    if [ -n "$TMP_CLEAN" ] && [ -d "$TMP_CLEAN" ]; then
        rm -rf "$TMP_CLEAN"
    fi
}
trap cleanup 0 1 2 15

pass() { PASS=$((PASS + 1)); printf 'PASS  %-32s %s\n' "$1" "$2"; }
fail() { FAIL=$((FAIL + 1)); printf 'FAIL  %-32s %s\n' "$1" "$2"; }
skip() { SKIP=$((SKIP + 1)); printf 'SKIP  %-32s %s\n' "$1" "$2"; }

finish() {
    printf '\nSummary: PASS=%d FAIL=%d SKIP=%d mode=%s\n' "$PASS" "$FAIL" "$SKIP" "$MODE"
    if [ "$FAIL" -gt 0 ]; then
        exit 1
    fi
    exit 0
}

rootpath() {
    rel=$1
    if [ "$ROOT" = "/" ]; then
        printf '%s' "$rel"
    else
        printf '%s%s' "${ROOT%/}" "$rel"
    fi
}

map_unit() {
    if [ "$SRC_MODE" = 1 ]; then
        case "$1" in
            edgeos-launcher-helper.service) printf '%s/deploy/systemd/edgeos-launcher-helper.service' "$REPO" ;;
            edgeos-launcher.service) printf '%s/deploy/systemd/edgeos-launcher.service' "$REPO" ;;
            edge-iems.service) printf '%s/targets/iems/systemd/edge-iems.service' "$REPO" ;;
            edge-dcu.service) printf '%s/targets/dcu/systemd/edge-dcu.service' "$REPO" ;;
            *) return 1 ;;
        esac
    else
        rootpath "$UNIT_DIR/$1"
    fi
}

map_config() {
    if [ "$SRC_MODE" = 1 ]; then
        case "$1" in
            /etc/edgec/iems.json) printf '%s/packaging/etc/edgec/iems.json' "$REPO" ;;
            /etc/edgec/dcu.json) printf '%s/packaging/etc/edgec/dcu.json' "$REPO" ;;
            /etc/edgec/zlog.conf) printf '%s/config/zlog.conf' "$REPO" ;;
            /etc/edgec/README.md) printf '%s/packaging/etc/edgec/README.md' "$REPO" ;;
            /etc/edgeos/launcher-peers.conf) printf '%s/packaging/etc/edgeos/launcher-peers.conf' "$REPO" ;;
            /etc/edgeos/README.md) printf '%s/packaging/etc/edgeos/README.md' "$REPO" ;;
            *) return 1 ;;
        esac
    else
        rootpath "$1"
    fi
}

detect_json_tool() {
    if command -v python3 >/dev/null 2>&1; then
        if python3 -c 'import json' >/dev/null 2>&1; then
            JSON_TOOL=python3
            return 0
        fi
    fi
    if command -v jq >/dev/null 2>&1; then
        JSON_TOOL=jq
        return 0
    fi
    JSON_TOOL=
    return 1
}

json_valid() {
    file=$1
    if [ "$JSON_TOOL" = "python3" ]; then
        python3 -m json.tool "$file" >/dev/null 2>&1
    elif [ "$JSON_TOOL" = "jq" ]; then
        jq empty "$file" >/dev/null 2>&1
    else
        return 2
    fi
}

sha256_of() {
    file=$1
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$file" | awk '{print tolower($1)}'
        return 0
    fi
    if command -v python3 >/dev/null 2>&1; then
        python3 -c 'import hashlib,sys;print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$file"
        return 0
    fi
    return 1
}

# ---------------------------------------------------------------- argument parse

while [ $# -gt 0 ]; do
    case "$1" in
        --root)
            [ $# -ge 2 ] || usage
            ROOT=$2
            ROOT_EXPLICIT=1
            shift 2
            ;;
        --package)
            [ $# -ge 2 ] || usage
            PACKAGE=$2
            shift 2
            ;;
        --sha256-file)
            [ $# -ge 2 ] || usage
            SHA256_FILE=$2
            shift 2
            ;;
        --sha256)
            [ $# -ge 2 ] || usage
            SHA256_EXPECT=$2
            shift 2
            ;;
        -h|--help)
            usage
            ;;
        check|start|stop|status)
            if [ -n "$CMD" ]; then
                usage
            fi
            CMD=$1
            shift
            ;;
        *)
            echo "verify_package.sh: unknown argument: $1" >&2
            usage
            ;;
    esac
done

if [ -z "$CMD" ]; then
    usage
fi

# ------------------------------------------------------------ root/mode resolution

if [ -n "$PACKAGE" ]; then
    if [ ! -f "$PACKAGE" ]; then
        echo "verify_package.sh: package not found: $PACKAGE" >&2
        exit 2
    fi
    if [ "$CMD" != "check" ]; then
        echo "verify_package.sh: --package is only valid with check" >&2
        exit 2
    fi
    TMP_CLEAN=$(mktemp -d "${TMPDIR:-/tmp}/edgec-opi5.XXXXXX")
    case "$PACKAGE" in
        *.tar.gz|*.tgz)
            if ! command -v tar >/dev/null 2>&1; then
                echo "verify_package.sh: tar is required to inspect $PACKAGE" >&2
                exit 2
            fi
            tar -xzf "$PACKAGE" -C "$TMP_CLEAN"
            ;;
        *.deb)
            if ! command -v dpkg-deb >/dev/null 2>&1; then
                echo "verify_package.sh: dpkg-deb is required to inspect $PACKAGE" >&2
                exit 2
            fi
            dpkg-deb -x "$PACKAGE" "$TMP_CLEAN"
            ;;
        *)
            echo "verify_package.sh: unsupported package type: $PACKAGE" >&2
            exit 2
            ;;
    esac
    # CPack TGZ archives carry a single top-level EdgeOS-* directory.
    set -- "$TMP_CLEAN"/*
    if [ $# -eq 1 ] && [ -d "$1" ]; then
        ROOT=$1
    else
        ROOT=$TMP_CLEAN
    fi
    MODE=package
    ROOT_EXPLICIT=1
elif [ "$ROOT_EXPLICIT" = 0 ] && [ ! -f /usr/bin/iems ] && [ ! -f "$UNIT_DIR/edge-iems.service" ]; then
    script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
    candidate=$(CDPATH= cd -- "$script_dir/../.." 2>/dev/null && pwd || true)
    if [ -n "$candidate" ] && [ -f "$candidate/CMakeLists.txt" ] &&
        [ -f "$candidate/deploy/orangepi5plus/verify_package.sh" ]; then
        SRC_MODE=1
        REPO=$candidate
        MODE=source
        ROOT=/
    fi
else
    if [ "$ROOT" = "/" ]; then
        MODE=installed
    else
        MODE=root
    fi
fi

detect_json_tool || true

# ------------------------------------------------------------------ static checks

check_arch() {
    arch=$(uname -m)
    if [ "$arch" = "aarch64" ]; then
        if [ "$SRC_MODE" = 1 ]; then
            pass arch "uname -m=aarch64 (source-tree mode; board identity not verified)"
        else
            pass arch "uname -m=aarch64"
        fi
    else
        skip arch "uname -m=$arch (expected aarch64 on Orange Pi 5 Plus; real-board check)"
    fi
}

check_sha256() {
    if [ -z "$PACKAGE" ]; then
        skip package.sha256 "no --package artifact supplied; artifact digest not checked"
        return
    fi
    expected=
    if [ -n "$SHA256_EXPECT" ]; then
        expected=$SHA256_EXPECT
    elif [ -n "$SHA256_FILE" ]; then
        if [ ! -f "$SHA256_FILE" ]; then
            fail package.sha256 "checksum file missing: $SHA256_FILE"
            return
        fi
        base=$(basename "$PACKAGE")
        expected=$(awk -v b="$base" -v p="$PACKAGE" '
            NF == 1 && NR == 1 { print tolower($1); exit }
            NF >= 2 {
                f = $2
                sub(/^\*/, "", f)
                n = f
                sub(/^.*\//, "", n)
                if (n == b || f == p) { print tolower($1); exit }
            }' "$SHA256_FILE")
        if [ -z "$expected" ]; then
            fail package.sha256 "no entry for $base in $SHA256_FILE"
            return
        fi
    else
        skip package.sha256 "no --sha256 or --sha256-file given; artifact digest not checked"
        return
    fi
    if ! printf '%s\n' "$expected" | grep -Eq '^[0-9a-fA-F]{64}$'; then
        fail package.sha256 "expected digest is not 64 hex chars: $expected"
        return
    fi
    expected=$(printf '%s' "$expected" | tr 'A-F' 'a-f')
    if ! actual=$(sha256_of "$PACKAGE"); then
        skip package.sha256 "sha256sum/python3 unavailable; cannot compute digest"
        return
    fi
    if [ "$actual" = "$expected" ]; then
        pass package.sha256 "sha256=$actual file=$PACKAGE"
    else
        fail package.sha256 "sha256 mismatch: got $actual expected $expected file=$PACKAGE"
    fi
}

check_package_layout() {
    if [ "$SRC_MODE" = 1 ]; then
        skip package.layout "source-tree mode has no installed package root"
        return
    fi
    missing=
    count=0
    for rel in $REQUIRED_BINS; do
        p=$(rootpath "$rel")
        count=$((count + 1))
        if [ ! -f "$p" ]; then
            missing="$missing missing:$rel"
        elif [ ! -x "$p" ]; then
            missing="$missing not-executable:$rel"
        fi
    done
    for rel in $REQUIRED_DOCS; do
        p=$(rootpath "$rel")
        count=$((count + 1))
        if [ ! -s "$p" ]; then
            missing="$missing missing-or-empty:$rel"
        fi
    done
    if [ -z "$missing" ]; then
        pass package.layout "$count required files present under ${ROOT%/}/"
    else
        fail package.layout "package file problems:$missing"
    fi
}

check_units() {
    missing=
    found=0
    for unit in $UNITS; do
        p=$(map_unit "$unit")
        if [ ! -f "$p" ] || [ ! -s "$p" ]; then
            missing="$missing $unit($p)"
        else
            found=$((found + 1))
        fi
    done
    if [ -z "$missing" ]; then
        pass systemd.units "$found/4 unit files present ($UNITS)"
    else
        fail systemd.units "missing/empty unit file(s):$missing"
    fi
    if [ "$SRC_MODE" = 1 ]; then
        skip systemd.forbidden_unit "source tree keeps deploy/systemd/edge-webd@.service intentionally; package must not ship it"
    else
        forbidden=$(rootpath "$UNIT_DIR/edge-webd@.service")
        if [ -e "$forbidden" ]; then
            fail systemd.forbidden_unit "edge-webd@.service must not be shipped: $forbidden"
        else
            pass systemd.forbidden_unit "edge-webd@.service absent as required (no edge-webd binary in package)"
        fi
    fi
}

check_systemd_verify() {
    if [ "$SRC_MODE" = 1 ]; then
        skip systemd.verify "requires installed root / with ExecStart binaries; run on board"
        return
    fi
    if [ "$MODE" != "installed" ] || [ "$ROOT" != "/" ]; then
        skip systemd.verify "requires installed root / (ExecStart paths resolve on the board)"
        return
    fi
    if ! command -v systemd-analyze >/dev/null 2>&1; then
        skip systemd.verify "systemd-analyze not installed"
        return
    fi
    out=
    for unit in $UNITS; do
        p=$(map_unit "$unit")
        if ! unit_out=$(systemd-analyze verify --man=no "$p" 2>&1); then
            out="$out [$unit: $unit_out]"
        fi
    done
    if [ -z "$out" ]; then
        pass systemd.verify "systemd-analyze verify --man=no passed for 4 units"
    else
        fail systemd.verify "systemd-analyze verify failed:$out"
    fi
}

check_ldd() {
    if [ "$SRC_MODE" = 1 ]; then
        skip package.ldd "source-tree mode has no installed ELF binaries"
        return
    fi
    if [ ! -f "$(rootpath /usr/bin/iems)" ]; then
        skip package.ldd "installed binaries absent under ${ROOT%/}/"
        return
    fi
    arch=$(uname -m)
    if [ "$arch" != "aarch64" ]; then
        skip package.ldd "host uname -m=$arch; ldd of aarch64 ELFs requires an aarch64 host/qemu"
        return
    fi
    if ! command -v ldd >/dev/null 2>&1; then
        skip package.ldd "ldd not installed"
        return
    fi
    bad=
    checked=0
    for rel in $REQUIRED_BINS; do
        p=$(rootpath "$rel")
        [ -f "$p" ] || continue
        checked=$((checked + 1))
        if ! out=$(ldd "$p" 2>&1); then
            bad="$bad $rel(ldd-failed)"
            continue
        fi
        if printf '%s\n' "$out" | grep -q 'not found'; then
            bad="$bad $rel($(printf '%s\n' "$out" | grep 'not found' | head -2 | tr '\n' ';'))"
        fi
    done
    if [ -z "$bad" ] && [ "$checked" -gt 0 ]; then
        pass package.ldd "$checked ELFs on $arch: no 'not found' in ldd"
    elif [ "$checked" -eq 0 ]; then
        fail package.ldd "no ELF binaries found under ${ROOT%/}/usr/bin or /usr/libexec/edgeos"
    else
        fail package.ldd "ldd unresolved:$bad"
    fi
}

check_configs() {
    missing=
    for rel in $CONFIGS; do
        p=$(map_config "$rel")
        if [ ! -f "$p" ] || [ ! -s "$p" ]; then
            missing="$missing $rel($p)"
        fi
    done
    if [ -z "$missing" ]; then
        pass config.files "6/6 default config files present"
    else
        fail config.files "missing/empty config(s):$missing"
    fi

    if [ "$SRC_MODE" = 1 ]; then
        skip config.perms "source-tree modes are mount-dependent; package install uses 0644 root:root"
    elif ! command -v stat >/dev/null 2>&1; then
        skip config.perms "stat not available"
    else
        bad=
        for rel in $CONFIGS; do
            p=$(map_config "$rel")
            if [ ! -f "$p" ]; then
                bad="$bad $rel(missing)"
                continue
            fi
            mode=$(stat -c '%a' "$p" 2>/dev/null || true)
            if [ "$mode" != "644" ]; then
                bad="$bad $rel(mode=$mode, want 644)"
            fi
            if [ "$MODE" = "installed" ] && [ "$ROOT" = "/" ]; then
                owner=$(stat -c '%u:%g' "$p" 2>/dev/null || true)
                if [ "$owner" != "0:0" ]; then
                    bad="$bad $rel(owner=$owner, want 0:0)"
                fi
            fi
        done
        if [ -z "$bad" ]; then
            pass config.perms "6 configs mode 0644 (root:root on installed root)"
        else
            fail config.perms "config permission issue(s):$bad"
        fi
    fi

    # JSON configs parse
    if [ -z "$JSON_TOOL" ]; then
        skip config.json "neither python3 (json) nor jq available"
    else
        bad=
        for rel in /etc/edgec/iems.json /etc/edgec/dcu.json; do
            p=$(map_config "$rel")
            if [ ! -f "$p" ]; then
                bad="$bad $rel(missing)"
            elif ! json_valid "$p"; then
                bad="$bad $rel"
            fi
        done
        if [ -z "$bad" ]; then
            pass config.json "iems.json, dcu.json valid JSON ($JSON_TOOL)"
        else
            fail config.json "invalid JSON:$bad"
        fi
    fi

    # zlog / README / peers content
    bad=
    zlog=$(map_config /etc/edgec/zlog.conf)
    if [ ! -f "$zlog" ]; then
        bad="$bad zlog(missing)"
    else
        grep -q '^\[global\]' "$zlog" || bad="$bad zlog:[global]"
        grep -q '^\[rules\]' "$zlog" || bad="$bad zlog:[rules]"
    fi
    eos_readme=$(map_config /etc/edgeos/README.md)
    if [ ! -f "$eos_readme" ]; then
        bad="$bad edgeos-README(missing)"
    else
        grep -q 'launcher-ed25519.pub' "$eos_readme" || bad="$bad edgeos-README:launcher-ed25519.pub"
    fi
    peers=$(map_config /etc/edgeos/launcher-peers.conf)
    peer_count=0
    if [ ! -f "$peers" ]; then
        bad="$bad peers(missing)"
    else
        while IFS= read -r line; do
            line=${line%%#*}
            # trim leading/trailing whitespace (POSIX parameter expansion)
            line=$(printf '%s' "$line" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')
            [ -n "$line" ] || continue
            case "$line" in
                *[!0-9]*)
                    bad="$bad peers:non-numeric($line)"
                    ;;
                *)
                    peer_count=$((peer_count + 1))
                    ;;
            esac
        done < "$peers"
    fi
    if [ -z "$bad" ]; then
        pass config.content "zlog.conf sections + edgeos README + peers grammar ok (peers=$peer_count)"
        if [ "$peer_count" -eq 0 ]; then
            skip launcher.peers_uid "shipped allowlist empty: eapp spawn requests denied until operator adds 'id -u edge-iems'"
        else
            pass launcher.peers_uid "$peer_count allowlisted peer UID(s) present (verify edge-iems is listed on board)"
        fi
    else
        fail config.content "content issue(s):$bad"
    fi

    # operator-injected launcher public key (never shipped by the package)
    pubkey=$(rootpath /etc/edgeos/launcher-ed25519.pub)
    if [ "$SRC_MODE" = 1 ]; then
        skip launcher.pubkey "not shipped; operator injects /etc/edgeos/launcher-ed25519.pub (0644)"
    elif [ -e "$pubkey" ]; then
        mode=$(stat -c '%a' "$pubkey" 2>/dev/null || true)
        if [ "$mode" = "644" ]; then
            pass launcher.pubkey "present mode=0644 ($pubkey)"
        else
            fail launcher.pubkey "present mode=${mode:-unknown}, want 0644 ($pubkey)"
        fi
    elif [ "$MODE" = "package" ]; then
        pass launcher.pubkey "absent in package as required (operator-injected key material)"
    else
        skip launcher.pubkey "absent; operator must inject /etc/edgeos/launcher-ed25519.pub (0644) for .eapp verify"
    fi
}

check_sbom() {
    if [ "$SRC_MODE" = 1 ]; then
        skip sbom.files "SBOM is generated at package build (ci/generate_sbom.py); verify on package/board"
        skip sbom.json "SBOM is generated at package build; verify on package/board"
        return
    fi
    missing=
    sizes=
    for rel in $SBOMS; do
        p=$(rootpath "$rel")
        if [ ! -s "$p" ]; then
            missing="$missing $rel"
        else
            size=$(wc -c < "$p" | tr -d ' ')
            sizes="$sizes $(basename "$rel")=${size}B"
        fi
    done
    if [ -z "$missing" ]; then
        pass sbom.files "present and non-empty:$sizes"
    else
        fail sbom.files "missing/empty SBOM:$missing"
    fi

    if [ -z "$JSON_TOOL" ]; then
        skip sbom.json "neither python3 (json) nor jq available"
        return
    fi
    bad=
    for rel in $SBOMS; do
        p=$(rootpath "$rel")
        if [ ! -f "$p" ]; then
            bad="$bad $rel(missing)"
        elif ! json_valid "$p"; then
            bad="$bad $rel"
        fi
    done
    if [ -z "$bad" ]; then
        pass sbom.json "SPDX + CycloneDX JSON parse ok ($JSON_TOOL)"
    else
        fail sbom.json "SBOM JSON parse failed:$bad"
    fi
}

# ------------------------------------------------------------- runtime checks

is_systemd_host() {
    [ "$SRC_MODE" = 0 ] && [ "$MODE" = "installed" ] && [ "$ROOT" = "/" ] &&
        [ -d /run/systemd/system ] && command -v systemctl >/dev/null 2>&1 &&
        [ -f "$UNIT_DIR/edgeos-launcher-helper.service" ] &&
        [ -f "$UNIT_DIR/edgeos-launcher.service" ] && [ -f "$UNIT_DIR/edge-iems.service" ] &&
        [ -f "$UNIT_DIR/edge-dcu.service" ]
}

check_runtime_state() {
    if ! is_systemd_host; then
        skip service.state "not an installed systemd host (source-tree/x86/package-extract mode)"
        skip journal.errors "not an installed systemd host"
        skip service.sockets "not an installed systemd host"
        return
    fi
    states=
    any_active=0
    any_failed=0
    for unit in $UNITS; do
        st=$(systemctl is-active "$unit" 2>/dev/null || true)
        states="$states $unit=$st"
        [ "$st" = "active" ] && any_active=1
        [ "$st" = "failed" ] && any_failed=1
    done
    if [ "$any_failed" = 1 ]; then
        fail service.state "failed unit(s):$states"
    elif [ "$any_active" = 1 ] && [ "$(printf '%s' "$states" | grep -o '=active' | wc -l | tr -d ' ')" = "4" ]; then
        pass service.state "all 4 units active:$states"
    else
        skip service.state "units not all active (run 'start'):$states"
    fi

    if [ "$any_active" = 0 ]; then
        skip journal.errors "no active unit in this boot"
    elif ! command -v journalctl >/dev/null 2>&1; then
        skip journal.errors "journalctl not installed"
    else
        errs=0
        pats=0
        first=
        for unit in $UNITS; do
            st=$(systemctl is-active "$unit" 2>/dev/null || true)
            [ "$st" = "active" ] || continue
            n=$(journalctl -b -u "$unit" -p err --no-pager -q 2>/dev/null | grep -vc '^--' || true)
            errs=$((errs + n))
            p=$(journalctl -b -u "$unit" --no-pager -q 2>/dev/null |
                grep -Eic 'Failed with result|watchdog timeout|core dumped|segfault|\[ERROR\]|\[FATAL\]' || true)
            pats=$((pats + p))
            if [ -z "$first" ]; then
                first=$(journalctl -b -u "$unit" -p err --no-pager -q 2>/dev/null | head -1 || true)
            fi
        done
        if [ "$errs" -eq 0 ] && [ "$pats" -eq 0 ]; then
            pass journal.errors "this boot: 0 err-priority lines, 0 failure/watchdog patterns"
        else
            fail journal.errors "this boot: err_lines=$errs failure_patterns=$pats first='$first'"
        fi
    fi

    missing=
    for sock in $SOCKETS; do
        [ -e "$sock" ] || missing="$missing $sock"
    done
    if [ "$any_active" = 1 ] && [ -z "$missing" ]; then
        pass service.sockets "helper/launcher/iems/dcu sockets present"
    elif [ "$any_active" = 1 ]; then
        fail service.sockets "active but missing socket(s):$missing"
    else
        skip service.sockets "no active unit"
    fi
}

cmd_check() {
    check_arch
    check_sha256
    check_package_layout
    check_units
    check_systemd_verify
    check_ldd
    check_configs
    check_sbom
    check_runtime_state
    finish
}

# ------------------------------------------------------------------- start/stop

wait_active() {
    unit=$1
    i=0
    while [ "$i" -lt 30 ]; do
        if systemctl is-active --quiet "$unit" 2>/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 1
    done
    return 1
}

wait_inactive() {
    unit=$1
    i=0
    while [ "$i" -lt 20 ]; do
        if ! systemctl is-active --quiet "$unit" 2>/dev/null; then
            return 0
        fi
        i=$((i + 1))
        sleep 1
    done
    return 1
}

cmd_start() {
    if ! is_systemd_host; then
        skip service.start "not an installed systemd host (source-tree/x86/package-extract mode); start is board-only"
        finish
    fi
    if [ "$(id -u)" != 0 ]; then
        fail service.start "must run as root (systemctl enable/start)"; finish
    fi
    START_TS=$(date '+%Y-%m-%d %H:%M:%S')
    if ! systemctl daemon-reload >/dev/null 2>&1; then
        fail service.daemon_reload "systemctl daemon-reload failed"
    else
        pass service.daemon_reload "daemon-reload ok"
    fi
    for unit in edgeos-launcher-helper.service edgeos-launcher.service edge-iems.service edge-dcu.service; do
        if ! systemctl enable "$unit" >/dev/null 2>&1; then
            fail "service.enable.$unit" "systemctl enable failed"
            continue
        fi
        enabled=$(systemctl is-enabled "$unit" 2>/dev/null || true)
        pass "service.enable.$unit" "enabled ($enabled)"
        systemctl start "$unit" >/dev/null 2>&1 || true
        if wait_active "$unit"; then
            pid=$(systemctl show -p MainPID --value "$unit" 2>/dev/null || true)
            if [ -n "$pid" ] && [ "$pid" != "0" ]; then
                pass "service.active.$unit" "active MainPID=$pid"
            else
                fail "service.active.$unit" "active but MainPID=${pid:-empty}"
            fi
        else
            state=$(systemctl is-active "$unit" 2>/dev/null || true)
            tail=$(journalctl -u "$unit" -n 5 --no-pager -q 2>/dev/null | tr '\n' '|' || true)
            fail "service.active.$unit" "not active after 30s (state=$state); journal=$tail"
        fi
    done
    i=0
    missing=
    while [ "$i" -lt 20 ]; do
        missing=
        for sock in $SOCKETS; do
            [ -e "$sock" ] || missing="$missing $sock"
        done
        [ -z "$missing" ] && break
        i=$((i + 1))
        sleep 1
    done
    if [ -z "$missing" ]; then
        pass service.sockets "helper.sock + launcher.sock + iems.sock + dcu.sock present"
    else
        fail service.sockets "missing socket(s) after 20s:$missing"
    fi

    if command -v journalctl >/dev/null 2>&1; then
        errs=0
        pats=0
        first=
        for unit in $UNITS; do
            st=$(systemctl is-active "$unit" 2>/dev/null || true)
            [ "$st" = "active" ] || continue
            out=$(journalctl --since "$START_TS" -u "$unit" -p err --no-pager -q 2>/dev/null || true)
            n=$(printf '%s\n' "$out" | grep -vc '^$' || true)
            errs=$((errs + n))
            p=$(journalctl --since "$START_TS" -u "$unit" --no-pager -q 2>/dev/null |
                grep -Eic 'Failed with result|watchdog timeout|core dumped|segfault|\[ERROR\]|\[FATAL\]' || true)
            pats=$((pats + p))
            if [ -z "$first" ] && [ -n "$out" ]; then
                first=$(printf '%s\n' "$out" | head -1)
            fi
        done
        if [ "$errs" -eq 0 ] && [ "$pats" -eq 0 ]; then
            pass journal.errors "since $START_TS: 0 err-priority lines, 0 failure/watchdog patterns"
        else
            fail journal.errors "since $START_TS: err_lines=$errs failure_patterns=$pats first='$first'"
        fi
    else
        skip journal.errors "journalctl not installed"
    fi
    finish
}

proc_pids() {
    pat=$1
    if command -v pgrep >/dev/null 2>&1; then
        pgrep -f "$pat" 2>/dev/null || true
    else
        ps -eo pid=,args= 2>/dev/null | awk -v p="$pat" '$0 ~ p { print $1 }' || true
    fi
}

cmd_stop() {
    if ! is_systemd_host; then
        skip service.stop "not an installed systemd host (source-tree/x86/package-extract mode); stop is board-only"
        finish
    fi
    if [ "$(id -u)" != 0 ]; then
        fail service.stop "must run as root (systemctl stop)"; finish
    fi
    for unit in edge-dcu.service edge-iems.service edgeos-launcher.service edgeos-launcher-helper.service; do
        if systemctl is-active --quiet "$unit" 2>/dev/null; then
            systemctl stop "$unit" >/dev/null 2>&1 || true
            if wait_inactive "$unit"; then
                pass "service.stop.$unit" "inactive"
            else
                fail "service.stop.$unit" "still active after 20s"
            fi
        else
            pass "service.stop.$unit" "already inactive (idempotent)"
        fi
    done

    i=0
    left=
    while [ "$i" -lt 5 ]; do
        left=
        for sock in $SOCKETS; do
            [ -e "$sock" ] && left="$left $sock"
        done
        [ -z "$left" ] && break
        i=$((i + 1))
        sleep 1
    done
    if [ -z "$left" ]; then
        pass service.sockets_cleanup "helper.sock/launcher.sock/iems.sock/dcu.sock removed (helper has no RuntimeDirectoryPreserve: /run/edgeos-helper removed; RuntimeDirectoryPreserve=yes keeps /run/edgec dir)"
    else
        fail service.sockets_cleanup "socket(s) still present:$left"
    fi

    remaining=
    for exe in iems dcu; do
        pids=$(proc_pids "(^|/)$exe( |\$)")
        [ -z "$pids" ] || remaining="$remaining $exe:$pids"
    done
    for pat in '/usr/libexec/edgeos/edgeos-launcher-helper( |$)' '/usr/libexec/edgeos/edgeos-launcher( |$)' '/usr/libexec/edgeos/app-host( |$)'; do
        pids=$(proc_pids "$pat")
        [ -z "$pids" ] || remaining="$remaining $pat:$pids"
    done
    if [ -z "$remaining" ]; then
        pass service.processes "no iems/dcu/edgeos-launcher-helper/edgeos-launcher/app-host process remains"
    else
        fail service.processes "process(es) still running:$remaining"
    fi
    finish
}

cmd_status() {
    if ! is_systemd_host; then
        skip service.status "not an installed systemd host (source-tree/x86/package-extract mode)"
        finish
    fi
    any_active=0
    for unit in $UNITS; do
        state=$(systemctl is-active "$unit" 2>/dev/null || true)
        sub=$(systemctl show -p SubState --value "$unit" 2>/dev/null || true)
        pid=$(systemctl show -p MainPID --value "$unit" 2>/dev/null || true)
        restarts=$(systemctl show -p NRestarts --value "$unit" 2>/dev/null || true)
        if [ "$state" = "active" ]; then
            any_active=1
            pass "status.$unit" "active state=$state/$sub MainPID=$pid NRestarts=$restarts"
        else
            fail "status.$unit" "not active state=${state:-unknown}/${sub:-unknown} MainPID=$pid NRestarts=$restarts"
        fi
    done
    if [ "$any_active" = 1 ]; then
        missing=
        for sock in $SOCKETS; do
            [ -e "$sock" ] || missing="$missing $sock"
        done
        if [ -z "$missing" ]; then
            pass status.sockets "helper.sock + launcher.sock + iems.sock + dcu.sock present"
        else
            fail status.sockets "missing socket(s):$missing"
        fi
    else
        skip status.sockets "no active unit"
    fi
    finish
}

case "$CMD" in
    check) cmd_check ;;
    start) cmd_start ;;
    stop) cmd_stop ;;
    status) cmd_status ;;
    *) usage ;;
esac
