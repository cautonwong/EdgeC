#!/usr/bin/env python3
"""PREEMPT_RT / real-time capability detection, structured JSON out.

Read-only: probes sysfs/proc/uname/sched limits, never changes policy,
affinity, or limits. Every field reports what was actually observed;
unreadable sources yield null/"unknown", never a guessed value.

Evidence grade: E1 (detection) per docs/rt/RT_CHECKLIST.md. Detection
alone does not prove latency behaviour -- that needs cyclictest
evidence (tools/rt/cyclictest_evidence.py, E2+) on the target machine.

Usage:
    python3 tools/rt/rt_detect.py [--pretty] [--out FILE] [--require-rt]

Exit codes: 0 normally; 3 with --require-rt when the kernel is not
confirmed PREEMPT_RT.
"""
import argparse
import gzip
import json
import os
import platform
import resource
import sys
import time

CONFIG_KEYS = (
    "CONFIG_PREEMPT_RT",
    "CONFIG_PREEMPT",
    "CONFIG_PREEMPT_DYNAMIC",
    "CONFIG_PREEMPT_VOLUNTARY",
    "CONFIG_HZ",
    "CONFIG_NO_HZ_FULL",
    "CONFIG_RCU_NOCB_CPU",
    "CONFIG_HIGH_RES_TIMERS",
)
CMDLINE_KEYS = (
    "isolcpus", "nohz_full", "rcu_nocbs", "irqaffinity",
    "threadirqs", "intel_pstate", "processor.max_cstate",
    "idle", "tsc", "clocksource",
)
# capability bit numbers (linux/capability.h)
CAP_IPC_LOCK = 14
CAP_SYS_NICE = 23
CAP_SYS_ADMIN = 21


def read_text(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read().strip()
    except OSError:
        return None


def kernel_config(release):
    """Return (source, {key: value-or-None}); value None = not present
    in a readable config, source None = no config readable at all."""
    candidates = []
    if os.path.exists("/proc/config.gz"):
        candidates.append(("/proc/config.gz", True))
    boot = f"/boot/config-{release}"
    if os.path.exists(boot):
        candidates.append((boot, False))
    for path, gzipped in candidates:
        try:
            opener = gzip.open if gzipped else open
            with opener(path, "rt", encoding="utf-8", errors="replace") as f:
                text = f.read()
        except OSError:
            continue
        values = {}
        for line in text.splitlines():
            for key in CONFIG_KEYS:
                if line.startswith(key + "="):
                    values[key] = line.split("=", 1)[1].strip()
                elif line.strip() == f"# {key} is not set":
                    values[key] = "n"
        return path, {k: values.get(k) for k in CONFIG_KEYS}
    return None, {k: None for k in CONFIG_KEYS}


def sched_info():
    info = {}
    for name in ("SCHED_FIFO", "SCHED_RR", "SCHED_OTHER", "SCHED_BATCH",
                 "SCHED_IDLE"):
        policy = getattr(os, name, None)
        if policy is None:
            info[name] = None
            continue
        try:
            info[name] = {
                "priority_min": os.sched_get_priority_min(policy),
                "priority_max": os.sched_get_priority_max(policy),
            }
        except OSError as exc:
            info[name] = {"error": str(exc)}
    # SCHED_DEADLINE (6) has no priority range; probing availability
    # would require setting the policy, which this read-only tool
    # deliberately does not do.
    info["SCHED_DEADLINE"] = "not probed (would require setting policy)"
    try:
        info["current_policy"] = os.sched_getscheduler(0)
    except OSError as exc:
        info["current_policy"] = {"error": str(exc)}
    try:
        info["affinity_cpus"] = sorted(os.sched_getaffinity(0))
    except OSError as exc:
        info["affinity_cpus"] = {"error": str(exc)}
    return info


def capabilities():
    status = read_text("/proc/self/status") or ""
    cap_eff = None
    for line in status.splitlines():
        if line.startswith("CapEff:"):
            try:
                cap_eff = int(line.split()[1], 16)
            except (IndexError, ValueError):
                cap_eff = None
    if cap_eff is None:
        return {"cap_eff": None}
    return {
        "cap_eff": hex(cap_eff),
        "CAP_IPC_LOCK": bool(cap_eff >> CAP_IPC_LOCK & 1),
        "CAP_SYS_NICE": bool(cap_eff >> CAP_SYS_NICE & 1),
        "CAP_SYS_ADMIN": bool(cap_eff >> CAP_SYS_ADMIN & 1),
        "euid": os.geteuid(),
    }


def detect():
    uname = platform.uname()
    realtime_raw = read_text("/sys/kernel/realtime")
    config_source, config = kernel_config(uname.release)
    cmdline_raw = read_text("/proc/cmdline") or ""
    cmdline = {}
    for token in cmdline_raw.split():
        key, _, value = token.partition("=")
        if key in CMDLINE_KEYS:
            cmdline[key] = value or True
    memlock_soft, memlock_hard = resource.getrlimit(resource.RLIMIT_MEMLOCK)
    try:
        clock_res_ns = time.clock_getres(time.CLOCK_MONOTONIC) * 1e9
    except (AttributeError, OSError):
        clock_res_ns = None

    basis = []
    if realtime_raw is not None:
        basis.append(f"/sys/kernel/realtime={realtime_raw}")
    if "PREEMPT_RT" in uname.version:
        basis.append("uname version contains PREEMPT_RT")
    if config.get("CONFIG_PREEMPT_RT") == "y":
        basis.append("CONFIG_PREEMPT_RT=y")
    if realtime_raw == "1" or "PREEMPT_RT" in uname.version \
            or config.get("CONFIG_PREEMPT_RT") == "y":
        rt_kernel = True
    elif realtime_raw == "0" or config.get("CONFIG_PREEMPT_RT") == "n" \
            or (realtime_raw is None and "PREEMPT" in uname.version
                and "PREEMPT_RT" not in uname.version):
        rt_kernel = False
        if realtime_raw is None:
            basis.append("/sys/kernel/realtime absent and uname shows "
                         "non-RT preemption model")
    else:
        rt_kernel = None  # unknown: no source could decide
        basis.append("no readable source could decide RT status")

    return {
        "schema": "edgec.rt_detect/v1",
        "evidence_grade": "E1-detection",
        "hostname": uname.node,
        "uname": {
            "system": uname.system,
            "release": uname.release,
            "version": uname.version,
            "machine": uname.machine,
        },
        "preempt_rt": {
            "is_rt_kernel": rt_kernel,
            "basis": basis,
            "sys_kernel_realtime": realtime_raw,
        },
        "kernel_config": {"source": config_source, "values": config},
        "cmdline_rt_params": cmdline,
        "cpu": {
            "online": os.cpu_count(),
            "isolated_sysfs": read_text(
                "/sys/devices/system/cpu/isolated"),
            "nohz_full_sysfs": read_text(
                "/sys/devices/system/cpu/nohz_full"),
        },
        "irq": {
            "default_smp_affinity": read_text(
                "/proc/irq/default_smp_affinity"),
        },
        "sched": sched_info(),
        "mlock": {
            "rlimit_memlock_soft_bytes": memlock_soft,
            "rlimit_memlock_hard_bytes": memlock_hard,
            "unlimited": memlock_soft == resource.RLIM_INFINITY,
        },
        "capabilities": capabilities(),
        "clock_monotonic_resolution_ns": clock_res_ns,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pretty", action="store_true")
    parser.add_argument("--out", help="also write JSON to this file")
    parser.add_argument("--require-rt", action="store_true",
                        help="exit 3 unless PREEMPT_RT is confirmed")
    args = parser.parse_args()
    report = detect()
    text = json.dumps(report, indent=2 if args.pretty else None,
                      ensure_ascii=False)
    print(text)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    if args.require_rt and report["preempt_rt"]["is_rt_kernel"] is not True:
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
