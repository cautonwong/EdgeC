#!/usr/bin/env python3
"""IEMS review safety boundaries: static death-tests for the review fixes.

Rules (each failure names a stable tag for run_guard_selftest):
  IEMS_WRITE_BOUNDARY       iems_node_write_tag guards every tag with
                            finite/write_enable/watchdog/fire checks and the
                            execution adapter rejects non-finite values.
  IEMS_FIRE_FAIL_CLOSED     site fire tags are wired from config; the tick
                            trips after unavailable_ticks > threshold and does
                            not auto-clear stage-2 or gas release; the control
                            gate watches unavailable_ticks.
  IEMS_PCS_CAPACITY_CLAMP   dispatcher rejects non-finite demand/dt, clamps the
                            ramp target to effective capacity and zeroes ramp
                            state when no unit is available.
  IEMS_MULTI_CABINET_REFUSED control loop refuses bess_cabinet_count > 1 at
                            startup instead of reusing one route.
  IEMS_OPCUA_WRITE_AND_PATH OPC UA gate checks write_enable for the vendor set
                            method, only registers it when writable, and
                            history_db is resolved inside the config root.
  IEMS_SHUTDOWN_SAFE        vendor polling stops before the orchestrator is
                            destroyed and vc is freed last; verified_kw moves
                            only in the OK completion callback; emergency trip
                            and stop zero power before switching mode.

Runs over the repository root with --root. Files absent from a fixture root
are skipped, but at least one source file must be scanned.
"""

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from c_source_scan import strip_comments

NODE = "targets/iems/app/iems_node.c"
EXEC = "targets/iems/app/iems_execution_adapter.c"
SITE = "targets/iems/app/iems_site_config.c"
LIFECYCLE = "targets/iems/app/iems_app_lifecycle.c"
FIRE_C = "domain/iems_ess/src/iems_fire_safety_interlock.c"
FIRE_H = "domain/iems_ess/include/iems_fire_safety_interlock.h"
LOOP = "targets/iems/app/iems_control_loop.c"
DISPATCH = "domain/iems_ess/src/iems_multi_pcs_dispatcher.c"
OPCUA = "targets/iems/app/iems_opcua_service.c"
LOADER = "targets/iems/app/iems_config_loader.c"
VENDOR = "targets/iems/app/vendor/iems_vendor_control.c"


def read(root, rel):
    path = os.path.join(root, rel)
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8", errors="replace") as handle:
        return strip_comments(handle.read())


def body(text, name):
    text = text or ""
    for match in re.finditer(rf"\b{re.escape(name)}\s*\(", text):
        depth = 0
        close_paren = -1
        for idx in range(match.end() - 1, len(text)):
            if text[idx] == "(":
                depth += 1
            elif text[idx] == ")":
                depth -= 1
                if depth == 0:
                    close_paren = idx
                    break
        if close_paren < 0:
            continue
        idx = close_paren + 1
        while idx < len(text) and text[idx].isspace():
            idx += 1
        if idx >= len(text) or text[idx] != "{":
            continue
        start = idx
        depth = 0
        for end in range(idx, len(text)):
            if text[end] == "{":
                depth += 1
            elif text[end] == "}":
                depth -= 1
                if depth == 0:
                    return text[start : end + 1]
    return ""


def require(failures, tag, rel, text, patterns):
    if text is None:
        return
    for pattern in patterns:
        if not re.search(pattern, text, re.DOTALL):
            failures.append(f"{tag} {rel}: missing /{pattern}/")


def check(root, failures, scanned):
    node = read(root, NODE)
    if node is not None:
        scanned.append(NODE)
        wt = body(node, "iems_node_write_tag")
        require(failures, "IEMS_WRITE_BOUNDARY", NODE, wt,
                [r"!isfinite\(value\)", r"!atomic_load\(&node->write_enable\)",
                 r"node->wd_stats\.watchdog_degraded",
                 r"fire_safety\.is_pcs_emergency_stop",
                 r"fire_safety\.is_hv_breaker_tripped",
                 r"fire_safety\.current_stage\s*>=\s*FIRE_STAGE_2_ALARM"])
        et = body(node, "iems_node_emergency_trip")
        if not (re.search(r"PCS_MODE_GRID_PQ", et)
                and re.search(r"iems_pcs_exec_pq_control\(&node->pcs_ctrl,\s*0\.0,\s*0\.0\)", et)
                and re.search(r"PCS_MODE_FAULT", et)):
            failures.append("IEMS_SHUTDOWN_SAFE " + NODE + ": emergency trip does not zero in GRID_PQ")
        else:
            if not (et.index("PCS_MODE_GRID_PQ")
                    < et.index("iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0)")
                    < et.index("PCS_MODE_FAULT")):
                failures.append("IEMS_SHUTDOWN_SAFE " + NODE + ": emergency trip mode order wrong")
        st = body(node, "iems_node_stop")
        if not (re.search(r"PCS_MODE_GRID_PQ", st)
                and re.search(r"iems_pcs_exec_pq_control\(&node->pcs_ctrl,\s*0\.0,\s*0\.0\)", st)
                and re.search(r"PCS_MODE_STANDBY", st)):
            failures.append("IEMS_SHUTDOWN_SAFE " + NODE + ": stop does not zero in GRID_PQ")
        done = body(node, "_iems_pcs_write_done")
        apply_body = body(node, "iems_node_apply_pcs_command")
        require(failures, "IEMS_SHUTDOWN_SAFE", NODE, done,
                [r"atomic_store\(&node->verified_kw,\s*kw\)"])
        if "atomic_store(&node->verified_kw" in apply_body:
            failures.append("IEMS_SHUTDOWN_SAFE " + NODE + ": verified_kw stored before write result")

    exec_src = read(root, EXEC)
    if exec_src is not None:
        scanned.append(EXEC)
        require(failures, "IEMS_WRITE_BOUNDARY", EXEC, body(exec_src, "iems_exec_translate_write"),
                [r"!isfinite\(value\)"])

    fire_c = read(root, FIRE_C)
    if fire_c is not None:
        scanned.append(FIRE_C)
        tick = body(fire_c, "iems_fire_interlock_tick")
        require(failures, "IEMS_FIRE_FAIL_CLOSED", FIRE_C, tick,
                [r"unavailable_ticks\s*>\s*IEMS_FIRE_UNAVAILABLE_MAX_TICKS",
                 r"unavailable_ticks\s*=\s*0",
                 r"fire->current_stage\s*<\s*FIRE_STAGE_2_ALARM",
                 r"!fire->is_gas_released"])
    fire_h = read(root, FIRE_H)
    if fire_h is not None:
        scanned.append(FIRE_H)
        require(failures, "IEMS_FIRE_FAIL_CLOSED", FIRE_H, fire_h,
                [r"IEMS_FIRE_UNAVAILABLE_MAX_TICKS\s+3u"])

    site = read(root, SITE)
    if site is not None:
        scanned.append(SITE)
        require(failures, "IEMS_FIRE_FAIL_CLOSED", SITE, site,
                [r"fire_input_tags", r"pcs_write_enable=true requires fire_input_tags"])

    lifecycle = read(root, LIFECYCLE)
    if lifecycle is not None:
        scanned.append(LIFECYCLE)
        require(failures, "IEMS_FIRE_FAIL_CLOSED", LIFECYCLE, lifecycle,
                [r"app->site\.fire_input_tags"])
        if "s_fire_input_tags" in lifecycle:
            failures.append("IEMS_FIRE_FAIL_CLOSED " + LIFECYCLE + ": hardcoded s_fire_input_tags")
        fire_tick = body(lifecycle, "_fire_tick")
        require(failures, "IEMS_FIRE_FAIL_CLOSED", LIFECYCLE, fire_tick,
                [r"iems_fire_interlock_tick"])
        stop = lifecycle.find("iems_vendor_control_stop(app->vendor)")
        orch = lifecycle.find("bus_orchestrator_destroy(app->orch)")
        destroy = lifecycle.find("iems_vendor_control_destroy(app->vendor)")
        if not (0 <= stop < orch < destroy):
            failures.append("IEMS_SHUTDOWN_SAFE " + LIFECYCLE +
                            ": vendor stop/ orch destroy/ vendor free order broken")

    loop = read(root, LOOP)
    if loop is not None:
        scanned.append(LOOP)
        gate = body(loop, "iems_control_loop_gate_open")
        require(failures, "IEMS_FIRE_FAIL_CLOSED", LOOP, gate,
                [r"unavailable_ticks\s*>\s*IEMS_FIRE_UNAVAILABLE_MAX_TICKS"])
        create = body(loop, "iems_control_loop_bess_create")
        require(failures, "IEMS_MULTI_CABINET_REFUSED", LOOP, create,
                [r"count\s*>\s*1", r"return\s+NULL;"])

    disp = read(root, DISPATCH)
    if disp is not None:
        scanned.append(DISPATCH)
        dispatch = body(disp, "iems_pcs_dispatcher_dispatch")
        require(failures, "IEMS_PCS_CAPACITY_CLAMP", DISPATCH, dispatch,
                [r"!isfinite\(total_demand_kw\)", r"!isfinite\(dt_s\)",
                 r"target_ramp_kw\s*>\s*total_effective_capacity",
                 r"target_ramp_kw\s*<\s*-total_effective_capacity",
                 r"last_total_dispatched_kw\s*=\s*0\.0"])

    opcua = read(root, OPCUA)
    if opcua is not None:
        scanned.append(OPCUA)
        setter = body(opcua, "_vendor_set_method")
        require(failures, "IEMS_OPCUA_WRITE_AND_PATH", OPCUA, setter,
                [r"!svc->write_enable"])
        start = body(opcua, "iems_opcua_service_start")
        require(failures, "IEMS_OPCUA_WRITE_AND_PATH", OPCUA, start,
                [r"svc->write_enable\s*&&\s*opcua_server_add_method\([^;]*ua_set_function"])
        create = body(opcua, "iems_opcua_service_create")
        require(failures, "IEMS_OPCUA_WRITE_AND_PATH", OPCUA, create,
                [r"_resolve_history_db\([^;]*history_db"])
        require(failures, "IEMS_OPCUA_WRITE_AND_PATH", OPCUA, opcua,
                [r"static\s+int\s+_safe_relative\s*\(",
                 r"static\s+int\s+_within_root\s*\(",
                 r"static\s+int\s+_resolve_history_db\s*\("])

    loader = read(root, LOADER)
    if loader is not None:
        scanned.append(LOADER)
        require(failures, "IEMS_OPCUA_WRITE_AND_PATH", LOADER, loader,
                [r"static\s+int\s+_safe_relative\s*\(",
                 r"static\s+int\s+_within_root\s*\("])

    vendor = read(root, VENDOR)
    if vendor is not None:
        scanned.append(VENDOR)
        stop_fn = body(vendor, "iems_vendor_control_stop")
        require(failures, "IEMS_SHUTDOWN_SAFE", VENDOR, stop_fn,
                [r"vc->polling\s*=\s*false", r"uv_timer_stop\(vc->timer\)"])


def main():
    parser = argparse.ArgumentParser(description="Check IEMS review safety boundaries.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    failures = []
    scanned = []
    check(root, failures, scanned)
    if not scanned:
        print("❌ [IEMS_SAFETY_BOUNDARY] no IEMS source files found")
        return 1
    if failures:
        print("❌ [IEMS_SAFETY_BOUNDARY] review boundary violation:")
        for line in failures:
            print("   " + line)
        return 1
    print(f"✅ [IEMS_SAFETY_BOUNDARY] {len(scanned)} file(s) satisfy review boundaries")
    return 0


if __name__ == "__main__":
    sys.exit(main())
