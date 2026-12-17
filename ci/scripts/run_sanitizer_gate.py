#!/usr/bin/env python3
"""Run test binaries under an explicit, fail-closed sanitizer dual gate.

Every case runs with explicit non-zero exitcode=66, halt_on_error=1 and a
per-case sanitizer log_path. The gate fails when the process exits non-zero,
times out, leaves a sanitizer error/warning signature in its log or stderr, or
when an expected case is missing from results.jsonl. Per-case temporary
artifact directories are passed through EDGEC_CASE_TMPDIR, deleted on PASS and
preserved on FAIL with their path recorded in the JSONL row.

Profiles: asan, lsan, ubsan, tsan. Leak detection is enabled only for lsan.
"""

import argparse
import dataclasses
import glob
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time

PROFILES = ("asan", "lsan", "ubsan", "tsan")
DEFAULT_TIMEOUT = 120.0
CASE_ID_RE = re.compile(r"^[A-Za-z0-9_.-]+$")
SANITIZER_SIGNATURES = (
    re.compile(r"ERROR: AddressSanitizer"),
    re.compile(r"ERROR: LeakSanitizer"),
    re.compile(r"WARNING: ThreadSanitizer"),
    re.compile(r"runtime error:"),
    re.compile(r"SUMMARY:.*Sanitizer"),
)
REQUIRED_FIELDS = (
    "case_id",
    "profile",
    "requirement",
    "assumption",
    "status",
    "duration_ms",
    "exit_code",
    "log_path",
    "artifact_dir",
    "failure_reasons",
)


@dataclasses.dataclass
class Case:
    case_id: str
    binary: str
    args: list
    env: dict
    cwd: str
    requirement: str
    assumption: str


def sanitizer_options(profile, log_path):
    if profile == "asan":
        return {
            "ASAN_OPTIONS": (
                f"detect_leaks=0:halt_on_error=1:exitcode=66:log_path={log_path}"
            )
        }
    if profile == "lsan":
        return {
            "ASAN_OPTIONS": (
                f"detect_leaks=1:halt_on_error=1:exitcode=66:log_path={log_path}"
            )
        }
    if profile == "ubsan":
        return {
            "UBSAN_OPTIONS": f"halt_on_error=1:exitcode=66:log_path={log_path}"
        }
    if profile == "tsan":
        return {
            "TSAN_OPTIONS": (
                "halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:"
                f"exitcode=66:log_path={log_path}"
            )
        }
    raise ValueError(f"unknown sanitizer profile: {profile}")


def sanitizer_signature_hits(text):
    hits = []
    for pattern in SANITIZER_SIGNATURES:
        match = pattern.search(text)
        if match:
            hits.append(match.group(0))
    return hits


def scan_sanitizer_log(log_path):
    hits = []
    if not log_path:
        return hits
    candidates = []
    if os.path.isfile(log_path):
        candidates.append(log_path)
    for candidate in sorted(glob.glob(log_path + ".*")):
        if candidate not in candidates and os.path.isfile(candidate):
            candidates.append(candidate)
    for candidate in candidates:
        try:
            with open(candidate, encoding="utf-8", errors="replace") as handle:
                text = handle.read()
        except OSError:
            continue
        for hit in sanitizer_signature_hits(text):
            hits.append(f"{os.path.basename(candidate)}: {hit}")
    return hits


def _stderr_path(out_dir, case_id):
    return os.path.join(out_dir, "logs", f"{case_id}.stderr.log")


def _default_requirement(profile):
    return f"{profile}: exit 0 with no sanitizer findings"


def _default_assumption():
    return "test binary is CWD-independent when run from /tmp"


def _resolve_binary(token, build_dir):
    if os.path.isabs(token):
        return token
    if "/" in token:
        return os.path.join(build_dir, token)
    return os.path.join(build_dir, "tests", token)


def _validate_case_id(case_id):
    if not CASE_ID_RE.match(case_id):
        raise ValueError(f"invalid case_id {case_id!r}")
    return case_id


def parse_manifest(path, profile):
    cases = []
    with open(path, encoding="utf-8") as handle:
        for number, raw in enumerate(handle, 1):
            tokens = shlex.split(raw, comments=True)
            if not tokens:
                continue
            binary = tokens[0]
            env = {}
            cwd = "/tmp"
            requirement = _default_requirement(profile)
            assumption = _default_assumption()
            for token in tokens[1:]:
                if token.startswith("env:"):
                    assignment = token[len("env:"):]
                    if "=" not in assignment:
                        raise ValueError(f"{path}:{number}: bad env token {token!r}")
                    key, value = assignment.split("=", 1)
                    if not key or not re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", key):
                        raise ValueError(f"{path}:{number}: bad env key {key!r}")
                    env[key] = value
                elif token.startswith("cwd:"):
                    cwd = token[len("cwd:"):]
                elif token.startswith("requirement:"):
                    requirement = token[len("requirement:"):]
                elif token.startswith("assumption:"):
                    assumption = token[len("assumption:"):]
                else:
                    raise ValueError(
                        f"{path}:{number}: unknown manifest token {token!r}"
                    )
            case_id = _validate_case_id(os.path.basename(binary))
            cases.append(Case(case_id, binary, [], env, cwd, requirement, assumption))
    return cases


def parse_cases_tokens(tokens, profile):
    cases = []
    for raw in tokens:
        for name in raw.split(","):
            name = name.strip()
            if not name:
                continue
            case_id = _validate_case_id(os.path.basename(name))
            cases.append(
                Case(
                    case_id,
                    name,
                    [],
                    {},
                    "/tmp",
                    _default_requirement(profile),
                    _default_assumption(),
                )
            )
    return cases


def _dedupe(items):
    seen = set()
    result = []
    for item in items:
        if item not in seen:
            seen.add(item)
            result.append(item)
    return result


def execute_case(case, profile, build_dir, out_dir, timeout):
    logs_dir = os.path.join(out_dir, "logs")
    os.makedirs(logs_dir, exist_ok=True)
    stdout_path = os.path.join(logs_dir, f"{case.case_id}.stdout.log")
    stderr_path = _stderr_path(out_dir, case.case_id)
    log_prefix = os.path.join(logs_dir, f"{case.case_id}.sanitizer.log")
    if os.path.exists(log_prefix):
        os.remove(log_prefix)
    for stale_log in glob.glob(log_prefix + ".*"):
        if os.path.isfile(stale_log):
            os.remove(stale_log)
    artifact_dir = os.path.join(out_dir, "artifacts", case.case_id)
    if os.path.exists(artifact_dir):
        shutil.rmtree(artifact_dir, ignore_errors=True)
    os.makedirs(artifact_dir, exist_ok=True)

    env = os.environ.copy()
    for key in ("ASAN_OPTIONS", "LSAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS"):
        env.pop(key, None)
    env.update(sanitizer_options(profile, log_prefix))
    env["EDGEC_CASE_TMPDIR"] = artifact_dir
    for key, value in case.env.items():
        env[key] = value.replace("{build}", build_dir or "")
    cwd = case.cwd.replace("{build}", build_dir or "") if case.cwd else "/tmp"
    if not os.path.isdir(cwd):
        cwd = "/tmp"
    argv = [_resolve_binary(case.binary, build_dir), *case.args]

    start = time.monotonic()
    status = "PASS"
    exit_code = 0
    reasons = []
    with open(stdout_path, "wb") as fout, open(stderr_path, "wb") as ferr:
        try:
            proc = subprocess.Popen(
                argv,
                cwd=cwd,
                env=env,
                stdout=fout,
                stderr=ferr,
                start_new_session=True,
            )
        except OSError as exc:
            status = "FAIL"
            exit_code = -1
            reasons.append(f"spawn failed: {exc}")
            proc = None
        if proc is not None:
            try:
                exit_code = proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except OSError:
                    pass
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    pass
                status = "TIMEOUT"
                exit_code = proc.returncode if proc.returncode is not None else -9
                reasons.append(f"timeout exceeded ({timeout:g}s)")
    duration_ms = int(round((time.monotonic() - start) * 1000))

    if status != "TIMEOUT" and exit_code != 0:
        status = "FAIL"
        reasons.append(f"non-zero exit code {exit_code}")

    try:
        with open(stderr_path, encoding="utf-8", errors="replace") as handle:
            stderr_text = handle.read()
    except OSError:
        stderr_text = ""
    signature_hits = scan_sanitizer_log(log_prefix)
    signature_hits.extend(
        f"stderr: {hit}" for hit in sanitizer_signature_hits(stderr_text)
    )
    if signature_hits:
        if status == "PASS":
            status = "FAIL"
        reasons.extend(f"sanitizer signature: {hit}" for hit in signature_hits)
    reasons = _dedupe(reasons)

    if status == "PASS":
        shutil.rmtree(artifact_dir, ignore_errors=True)

    return {
        "case_id": case.case_id,
        "profile": profile,
        "requirement": case.requirement,
        "assumption": case.assumption,
        "status": status,
        "duration_ms": duration_ms,
        "exit_code": exit_code,
        "log_path": log_prefix,
        "artifact_dir": artifact_dir,
        "failure_reasons": reasons,
    }


def write_results(out_dir, records):
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, "results.jsonl")
    with open(path, "w", encoding="utf-8") as handle:
        for record in records:
            handle.write(json.dumps(record, ensure_ascii=False) + "\n")
    return path


def gate_out_dir(out_dir, expected_case_ids, profile=None):
    failures = []
    results_path = os.path.join(out_dir, "results.jsonl")
    if not os.path.isfile(results_path):
        return [f"missing results file: {results_path}"]
    records = {}
    with open(results_path, encoding="utf-8", errors="replace") as handle:
        for line_no, raw in enumerate(handle, 1):
            if not raw.strip():
                continue
            try:
                record = json.loads(raw)
            except ValueError as exc:
                failures.append(f"results.jsonl:{line_no}: invalid JSON: {exc}")
                continue
            if not isinstance(record, dict):
                failures.append(f"results.jsonl:{line_no}: record is not an object")
                continue
            missing_fields = [f for f in REQUIRED_FIELDS if f not in record]
            if missing_fields:
                failures.append(
                    f"results.jsonl:{line_no}: missing fields {', '.join(missing_fields)}"
                )
                continue
            case_id = record.get("case_id")
            if not isinstance(case_id, str) or not case_id:
                failures.append(f"results.jsonl:{line_no}: invalid case_id")
                continue
            if case_id in records:
                failures.append(f"{case_id}: duplicate record in results.jsonl")
                continue
            records[case_id] = record

            case_failures = []
            status = record.get("status")
            exit_code = record.get("exit_code")
            if profile and record.get("profile") != profile:
                case_failures.append(
                    f"profile mismatch: {record.get('profile')!r} != {profile!r}"
                )
            if status == "TIMEOUT":
                case_failures.append("timeout")
            elif status != "PASS":
                case_failures.append(f"status={status}")
            if (
                isinstance(exit_code, bool)
                or not isinstance(exit_code, int)
                or exit_code != 0
            ):
                case_failures.append(f"exit_code={exit_code}")
            stored_reasons = record.get("failure_reasons")
            if not isinstance(stored_reasons, list):
                case_failures.append("failure_reasons is not a list")
            elif stored_reasons:
                case_failures.extend(str(reason) for reason in stored_reasons)

            log_path = record.get("log_path") or ""
            if not isinstance(log_path, str):
                case_failures.append("log_path is not a string")
                log_path = ""
            for hit in scan_sanitizer_log(log_path):
                case_failures.append(f"sanitizer signature: {hit}")
            stderr_path = _stderr_path(out_dir, case_id)
            if os.path.isfile(stderr_path):
                try:
                    with open(stderr_path, encoding="utf-8", errors="replace") as errf:
                        stderr_text = errf.read()
                except OSError:
                    stderr_text = ""
                for hit in sanitizer_signature_hits(stderr_text):
                    case_failures.append(f"sanitizer signature: stderr: {hit}")

            if case_failures:
                failures.append(f"{case_id}: " + "; ".join(_dedupe(case_failures)))

    expected = set(expected_case_ids)
    for missing in sorted(expected - set(records)):
        failures.append(f"missing expected case in results.jsonl: {missing}")
    return failures


def _write_synthetic_outdir(out_dir, records, log_texts=None, stderr_texts=None):
    logs_dir = os.path.join(out_dir, "logs")
    os.makedirs(logs_dir, exist_ok=True)
    log_texts = log_texts or {}
    stderr_texts = stderr_texts or {}
    for case_id, text in log_texts.items():
        with open(
            os.path.join(logs_dir, f"{case_id}.sanitizer.log"),
            "w",
            encoding="utf-8",
        ) as handle:
            handle.write(text)
    for case_id, text in stderr_texts.items():
        with open(_stderr_path(out_dir, case_id), "w", encoding="utf-8") as handle:
            handle.write(text)
    write_results(out_dir, records)


def _synthetic_record(out_dir, case_id, profile="lsan", status="PASS", exit_code=0,
                      failure_reasons=None):
    return {
        "case_id": case_id,
        "profile": profile,
        "requirement": "synthetic selftest case",
        "assumption": "synthetic only",
        "status": status,
        "duration_ms": 1,
        "exit_code": exit_code,
        "log_path": os.path.join(out_dir, "logs", f"{case_id}.sanitizer.log"),
        "artifact_dir": os.path.join(out_dir, "artifacts", case_id),
        "failure_reasons": list(failure_reasons or []),
    }


def run_selftest():
    failures = []

    def expect(condition, label):
        if condition:
            print(f"  PASS {label}")
        else:
            print(f"  FAIL {label}")
            failures.append(label)

    for profile in PROFILES:
        opts = sanitizer_options(profile, "/tmp/example.sanitizer.log")
        joined = " ".join(f"{k}={v}" for k, v in opts.items())
        expect("exitcode=66" in joined, f"{profile}: exitcode=66 set")
        expect("halt_on_error=1" in joined, f"{profile}: halt_on_error=1 set")
        expect(
            "log_path=/tmp/example.sanitizer.log" in joined,
            f"{profile}: per-case log_path set",
        )
        if profile == "lsan":
            expect("detect_leaks=1" in opts.get("ASAN_OPTIONS", ""),
                   "lsan: detect_leaks=1")
        if profile == "asan":
            expect("detect_leaks=0" in opts.get("ASAN_OPTIONS", ""),
                   "asan: detect_leaks=0")
        if profile == "tsan":
            expect("detect_leaks" not in joined, "tsan: no leak check")

    with tempfile.TemporaryDirectory(prefix="sanitizer-gate-selftest-") as tmp:
        clean_script = os.path.join(tmp, "clean_case.sh")
        with open(clean_script, "w", encoding="utf-8") as handle:
            handle.write("#!/bin/sh\nexit 0\n")
        os.chmod(clean_script, 0o755)
        clean_out = os.path.join(tmp, "live-clean")
        clean_case = Case("synthetic_clean", clean_script, [], {}, "/tmp",
                          "selftest clean", "script exits 0")
        clean_rec = execute_case(clean_case, "asan", "", clean_out, 5.0)
        write_results(clean_out, [clean_rec])
        expect(clean_rec["status"] == "PASS" and clean_rec["exit_code"] == 0,
               "live clean exit 0 -> PASS")
        expect(clean_rec["failure_reasons"] == [], "live clean reasons empty")
        expect(not os.path.exists(clean_rec["artifact_dir"]),
               "live clean artifact dir deleted")
        expect(not gate_out_dir(clean_out, ["synthetic_clean"], "asan"),
               "gate accepts clean result")

        stale_out = os.path.join(tmp, "live-stale-log")
        os.makedirs(os.path.join(stale_out, "logs"), exist_ok=True)
        stale_log = os.path.join(
            stale_out, "logs", "synthetic_stale.sanitizer.log.99999"
        )
        with open(stale_log, "w", encoding="utf-8") as handle:
            handle.write("ERROR: LeakSanitizer: detected memory leaks\n")
        stale_case = Case("synthetic_stale", clean_script, [], {}, "/tmp",
                          "selftest stale log", "clean exit after stale fail")
        stale_rec = execute_case(stale_case, "lsan", "", stale_out, 5.0)
        write_results(stale_out, [stale_rec])
        expect(stale_rec["status"] == "PASS" and stale_rec["exit_code"] == 0,
               "rerun clean case with stale pid log -> PASS")
        expect(not os.path.exists(stale_log),
               "rerun removes stale pid sanitizer log")
        expect(not gate_out_dir(stale_out, ["synthetic_stale"], "lsan"),
               "gate accepts clean rerun after stale log removal")

        nonzero_script = os.path.join(tmp, "nonzero_case.sh")
        with open(nonzero_script, "w", encoding="utf-8") as handle:
            handle.write("#!/bin/sh\nexit 7\n")
        os.chmod(nonzero_script, 0o755)
        nonzero_out = os.path.join(tmp, "live-nonzero")
        nonzero_case = Case("synthetic_nonzero", nonzero_script, [], {}, "/tmp",
                            "selftest nonzero", "script exits 7")
        nonzero_rec = execute_case(nonzero_case, "asan", "", nonzero_out, 5.0)
        write_results(nonzero_out, [nonzero_rec])
        expect(nonzero_rec["status"] == "FAIL" and nonzero_rec["exit_code"] == 7,
               "live non-zero exit -> FAIL")
        expect(os.path.isdir(nonzero_rec["artifact_dir"]),
               "live failure artifact dir preserved")
        expect(bool(gate_out_dir(nonzero_out, ["synthetic_nonzero"], "asan")),
               "gate rejects non-zero exit")

        timeout_script = os.path.join(tmp, "timeout_case.sh")
        with open(timeout_script, "w", encoding="utf-8") as handle:
            handle.write("#!/bin/sh\nsleep 5\n")
        os.chmod(timeout_script, 0o755)
        timeout_out = os.path.join(tmp, "live-timeout")
        timeout_case = Case("synthetic_timeout", timeout_script, [], {}, "/tmp",
                            "selftest timeout", "script sleeps")
        timeout_rec = execute_case(timeout_case, "tsan", "", timeout_out, 0.2)
        write_results(timeout_out, [timeout_rec])
        expect(timeout_rec["status"] == "TIMEOUT", "live timeout -> TIMEOUT")
        expect(bool(gate_out_dir(timeout_out, ["synthetic_timeout"], "tsan")),
               "gate rejects timeout")

        stderr_script = os.path.join(tmp, "tsan_stderr.sh")
        with open(stderr_script, "w", encoding="utf-8") as handle:
            handle.write(
                "#!/bin/sh\n"
                "echo 'WARNING: ThreadSanitizer: data race' >&2\n"
                "exit 0\n"
            )
        os.chmod(stderr_script, 0o755)
        stderr_out = os.path.join(tmp, "live-stderr-warning")
        stderr_case = Case("synthetic_tsan_stderr", stderr_script, [], {}, "/tmp",
                           "selftest tsan stderr", "warning on stderr")
        stderr_rec = execute_case(stderr_case, "tsan", "", stderr_out, 5.0)
        write_results(stderr_out, [stderr_rec])
        expect(stderr_rec["status"] == "FAIL" and stderr_rec["exit_code"] == 0,
               "live exit 0 + stderr TSAN warning -> FAIL")
        expect(bool(gate_out_dir(stderr_out, ["synthetic_tsan_stderr"], "tsan")),
               "gate rejects stderr TSAN warning")

        log_script = os.path.join(tmp, "tsan_log.sh")
        with open(log_script, "w", encoding="utf-8") as handle:
            handle.write(
                "#!/bin/sh\n"
                "log=$(printf '%s' \"$TSAN_OPTIONS\" | tr ':' '\\n' | "
                "sed -n 's/^log_path=//p')\n"
                "printf 'WARNING: ThreadSanitizer: data race\\n' > \"$log\"\n"
                "exit 0\n"
            )
        os.chmod(log_script, 0o755)
        log_out = os.path.join(tmp, "live-log-warning")
        log_case = Case("synthetic_tsan_log", log_script, [], {}, "/tmp",
                        "selftest tsan log", "warning in log_path")
        log_rec = execute_case(log_case, "tsan", "", log_out, 5.0)
        write_results(log_out, [log_rec])
        expect(log_rec["status"] == "FAIL" and log_rec["exit_code"] == 0,
               "live exit 0 + TSAN warning in log_path -> FAIL")
        expect(bool(gate_out_dir(log_out, ["synthetic_tsan_log"], "tsan")),
               "gate rejects log_path TSAN warning")

        positive_out = os.path.join(tmp, "gate-positive")
        positive_rec = _synthetic_record(positive_out, "synthetic_positive")
        _write_synthetic_outdir(
            positive_out,
            [positive_rec],
            log_texts={"synthetic_positive": "benign test output\n"},
            stderr_texts={"synthetic_positive": "ok\n"},
        )
        expect(not gate_out_dir(positive_out, ["synthetic_positive"], "lsan"),
               "gate-only accepts clean exit 0 + clean log")

        negatives = (
            ("asan_error", "ERROR: AddressSanitizer: heap-buffer-overflow\n",
             "AddressSanitizer"),
            ("lsan_leak", "ERROR: LeakSanitizer: detected memory leaks\n",
             "LeakSanitizer"),
            ("ubsan_error", "runtime error: signed integer overflow\n",
             "runtime error:"),
            ("tsan_log", "WARNING: ThreadSanitizer: data race\n",
             "ThreadSanitizer"),
            ("sanitizer_summary", "SUMMARY: AddressSanitizer: 12 byte(s)\n",
             "SUMMARY: AddressSanitizer"),
        )
        for label, log_text, needle in negatives:
            out = os.path.join(tmp, f"gate-{label}")
            rec = _synthetic_record(out, f"synthetic_{label}")
            _write_synthetic_outdir(
                out, [rec], log_texts={f"synthetic_{label}": log_text}
            )
            found = gate_out_dir(out, [f"synthetic_{label}"], "lsan")
            expect(bool(found) and any(needle in item for item in found),
                   f"gate-only rejects exit 0 + {label} in log_path")

        stderr_out2 = os.path.join(tmp, "gate-stderr")
        rec = _synthetic_record(stderr_out2, "synthetic_stderr")
        _write_synthetic_outdir(
            stderr_out2,
            [rec],
            stderr_texts={"synthetic_stderr": "WARNING: ThreadSanitizer: data race\n"},
        )
        expect(bool(gate_out_dir(stderr_out2, ["synthetic_stderr"], "tsan")),
               "gate-only rejects TSAN warning in stderr")

        nonzero_out2 = os.path.join(tmp, "gate-nonzero")
        rec = _synthetic_record(nonzero_out2, "synthetic_nonzero", exit_code=66)
        _write_synthetic_outdir(nonzero_out2, [rec])
        expect(bool(gate_out_dir(nonzero_out2, ["synthetic_nonzero"], "lsan")),
               "gate-only rejects non-zero exit_code record")

        bool_out = os.path.join(tmp, "gate-bool-exit")
        rec = _synthetic_record(bool_out, "synthetic_bool_exit", exit_code=False)
        _write_synthetic_outdir(bool_out, [rec])
        found = gate_out_dir(bool_out, ["synthetic_bool_exit"], "lsan")
        expect(any("exit_code=False" in item for item in found),
               "gate-only rejects boolean exit_code=False record")

        missing_out = os.path.join(tmp, "gate-missing")
        rec = _synthetic_record(missing_out, "synthetic_present")
        _write_synthetic_outdir(missing_out, [rec])
        found = gate_out_dir(
            missing_out, ["synthetic_present", "synthetic_missing"], "lsan"
        )
        expect(any("missing expected case" in item for item in found),
               "gate-only rejects missing expected JSONL case")

    if failures:
        print(f"SANITIZER_GATE_SELFTEST FAIL: {len(failures)} failure(s)")
        return 1
    print("SANITIZER_GATE_SELFTEST PASS")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=PROFILES)
    parser.add_argument("--build")
    parser.add_argument("--cases", nargs="+", default=[])
    parser.add_argument("--manifest", action="append", default=[])
    parser.add_argument("--out-dir")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT)
    parser.add_argument("--gate-only", action="store_true")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()

    if args.selftest:
        return run_selftest()
    if args.timeout <= 0:
        print("❌ [SANITIZER_GATE] --timeout must be > 0", file=sys.stderr)
        return 2
    if not args.out_dir:
        print("❌ [SANITIZER_GATE] --out-dir is required", file=sys.stderr)
        return 2
    if not args.profile:
        print("❌ [SANITIZER_GATE] --profile is required", file=sys.stderr)
        return 2
    if not args.gate_only and not args.build:
        print("❌ [SANITIZER_GATE] --build is required", file=sys.stderr)
        return 2

    cases = []
    try:
        for manifest_path in args.manifest:
            cases.extend(parse_manifest(manifest_path, args.profile))
        cases.extend(parse_cases_tokens(args.cases, args.profile))
    except (OSError, ValueError) as exc:
        print(f"❌ [SANITIZER_GATE] case definition error: {exc}", file=sys.stderr)
        return 2
    seen = set()
    for case in cases:
        if case.case_id in seen:
            print(
                f"❌ [SANITIZER_GATE] duplicate case id: {case.case_id}",
                file=sys.stderr,
            )
            return 2
        seen.add(case.case_id)
    if not cases:
        print("❌ [SANITIZER_GATE] no cases supplied", file=sys.stderr)
        return 2

    out_dir = os.path.abspath(args.out_dir)
    if args.gate_only:
        failures = gate_out_dir(
            out_dir, [case.case_id for case in cases], args.profile
        )
        if failures:
            for failure in failures:
                print(f"❌ [SANITIZER_GATE] {failure}")
            return 1
        print(
            f"✅ [SANITIZER_GATE] gate-only PASS: {len(cases)} case(s), "
            f"profile={args.profile}"
        )
        return 0

    build_dir = os.path.abspath(args.build)
    if not os.path.isdir(build_dir):
        print(f"❌ [SANITIZER_GATE] build dir missing: {build_dir}", file=sys.stderr)
        return 2
    os.makedirs(out_dir, exist_ok=True)
    results_path = os.path.join(out_dir, "results.jsonl")
    records = []
    with open(results_path, "w", encoding="utf-8") as handle:
        for case in cases:
            record = execute_case(case, args.profile, build_dir, out_dir, args.timeout)
            records.append(record)
            handle.write(json.dumps(record, ensure_ascii=False) + "\n")
            handle.flush()
            print(
                f"{record['status']} {case.case_id} "
                f"exit={record['exit_code']} {record['duration_ms']}ms"
            )
            for reason in record["failure_reasons"]:
                print(f"    {reason}")

    failures = gate_out_dir(out_dir, [case.case_id for case in cases], args.profile)
    passed = sum(1 for record in records if record["status"] == "PASS")
    print(
        f"SANITIZER_GATE profile={args.profile} cases={len(cases)} "
        f"passed={passed} failed={len(cases) - passed} results={results_path}"
    )
    if failures:
        for failure in failures:
            print(f"❌ [SANITIZER_GATE] {failure}")
        return 1
    print(f"✅ [SANITIZER_GATE] all {len(cases)} case(s) passed dual gate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
