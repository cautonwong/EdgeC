# IEMS-R1 v3 divergences (W2-03)

ADR-0018: the spec is the sole authority for expected values; v3 only fills
unspecified details. Every intentional difference from the old implementation
is listed here with its spec citation. Anything not listed here is a defect.

The trace v2 bench (`tools/migration/parity/`) reports `unexplained=0` when
every divergence matches an entry in
`tools/migration/parity/samples/iems_r1_trace_v2/explained-divergences.json`.

## D1 — DISABLED / UNSUPPORTED reset immediately (trace divergence at t=17000, 26000)

- **EdgeC**: `iems_soc_keep_evaluate` treats `enable=0` or an unsupported
  strategy type as "not participating": state is reset to INACTIVE at once and
  output power is 0 (`domain/iems_ess/include/iems_soc_keep.h`, reason contract
  DISABLED/UNSUPPORTED outrank STALE).
- **v3**: `Strategy_SocKeep_status_check` feeds `false` into the generic
  `delay_trigger_bool_check`, which holds the previous output for
  `delay_off_ms` (3000 ms) before dropping it.
- **Spec citation**: W2-03 §1.2 (one authoritative SOC policy; SOC-keep only
  participates while enabled and supported) + `iems_soc_keep.h` reason ordering.
- **Evidence**: trace v2 `iems-v3-soc` report has exactly these two rows,
  marked explained; `iems-soc-keep` matches the spec-derived expected file.

## D2 — SOC-keep thresholds come from the site policy, not SocKeepActiveSOC/Margin

- **EdgeC (product path)**: `iems_soc_keep_cfg_apply_policy` derives
  `active = keep_target_pct (95)` and `inactive = hard_max_pct (98)` from the
  one `iems_soc_policy_t`; `SocKeepActiveSOC` / `SocKeepMargin` only matter to
  the legacy resolver used by the parity targets.
- **v3**: `Strategy_SocKeep_cfg_update` computes `inactive = active + margin`
  (margin <= 0 → +5).
- **Spec citation**: W2-03 §1.2 "SOC-keep read strictly from this single
  struct" and invariant 1.
- **Scope**: product control path. Trace v2 deliberately drives both targets
  with the v3 resolver so the state machine, not this mapping, is compared.

## D3 — a v3 0/100 site SOC band clamps to the policy soft defaults

- **EdgeC**: `iems_coordinator_set_soc_bounds` maps an edge outside the hard
  band (0 below hard_min 5, 100 above hard_max 98) to the soft defaults 10/95.
  In-band bands, including one that touches a hard edge (5/95), are kept.
- **v3**: `SOCmin=0` / `SOCmax=100` is a legal pass-through (jsonct defaults).
- **Spec citation**: W2-03 §1.2 (one policy owns the limits; zero duplicated
  98/5/95/10 literals) and fail-closed defaults.
- **Rationale**: booting a converted v3 site must not abort on the common
  0/100 default; it also must not silently allow operation outside the policy
  hard band. The clamp is logged as an applied value change.

## D4 — parity target is the real v3 SOC-keep translation units, not the v3 product

- The complete `iems_v3` product cannot be built on x86_64 in this container:
  its Makefile needs the LVT staging SDK, lib60870/mosquitto/lua/open62541 and
  mqtt_session/lvt_list/dy_utils headers (see
  `/home/edge/migration/p0-04a-testplatform-oracle-feasibility-2026-11-24.md`).
- `tools/migration/parity/iems_v3_target/strategy_sockeep_v3.c` and
  `function_v3.c` are **verbatim copies** of the v3 files
  (`sha256 3dea6ee6…` and `d6525054…`), compiled natively against the
  `v3compat/` shim that only declares the symbols the files reference.
- Label: `Tested (synthetic)` for parity. It is not `Verified` (ENDSTATE §4/§6).

## D5 — safety PCS stop uses the resolved route, refuses when absent

- **EdgeC**: the mandatory fire-trip stop goes through the one 8005 sink with
  the route resolved from `poll_tasks`/`inventory`
  (`iems_node_set_safety_route`, `iems_control_loop_bind_safety_route`). If no
  unique route exists the stop is refused and an audit line is emitted; it
  never guesses bus 0 / slave 1.
- **v3**: the PCS adapter owned the bus/register mapping.
- **Spec citation**: W2-03 §1.3 ("resolved slave address per
  check_iems_control_slave.py") and invariant 3 (verified responses only).
- **Consequence**: on a half-configured site the safe state is "no command
  sent", not "command sent to a guessed meter".

## D6 — fire trip is latched for the process lifetime

- **EdgeC**: the 0→1 fire transition calls `iems_node_emergency_trip`, sets
  `fire_trip_latched`, forces a verified zero through the SAFETY source and
  re-asserts the trip flags after every interlock tick; `write_enable` closes.
- **v3**: the interlock output is recomputed from the input bits each tick.
- **Spec citation**: W2-03 §1.3 "fire trip unconditionally overrides all
  strategy/northbound commands".

## D7 — multi-client IEC 104

- **EdgeC**: up to 4 concurrent clients, each on an isolated slave bus with its
  own APCI session/sequence state (`iems_north_iec104.c`). A disconnect or t1
  timeout resets only that session.
- **v3**: the port was configured for the LVT/lib60870 server mode; the
  repository contract previously allowed one client and rejected the second.
- **Spec citation**: W2-03 §1.4 ">= 2 concurrent isolated APCI sessions".

## D8 — `C_CS_NA_1` ACT_CON timestamp source

- **EdgeC**: the timestamp in the confirmation is built from
  `edge_clock_port.wall_ms` (system wall clock) via `iec_cp56time_from_ms`,
  which encodes UTC. v3 used `Hal_getTimeInMs()` (local time).
- **Spec citation**: W2-03 §1.4 "clock sync via edge_clock_port".
- **Note**: the standard allows the sending station's local time; the trace
  only asserts freshness (delta < 5 s), not a specific timezone.

## D9 — write-enable is opened only by schema-validated site config + health

- **EdgeC**: default false. `system_cfg.json` must validate (strict JSON,
  `soc_policy` range/order, `bess_cabinet_count` 1..20) and the watchdog/fire
  interlock must be healthy at boot; every observe beat re-evaluates the gate.
- **v3**: auto mode wrote through its PCS adapter unconditionally.
- **Spec citation**: W2-03 §1.3 "config-gated write_enable (defaults false on
  safe-boot; enabled ONLY by schema-validated site config when watchdog & fire
  interlock are healthy)".

## G3 — devices and northbound contracts (2026-12-11)

### D10 — OPC UA server is new, and history/security endpoints are unavailable

- **EdgeC**: `components/edge_io/src/engines/opcua_server_engine.c` is a new
  open62541 `UA_Server` (ns=2 `Points` variables, dynamic port, client writes
  gated by a consumer `on_write` port). It is **not wired into the iems product
  composition root** yet; only the E2E test starts it.
- **v3**: the route asks for a v3 node-tree/read-write/history comparison. No v3
  OPC UA server artifact or recorded node tree is in this repository, and the
  vendored open62541 build forces `UA_ENABLE_HISTORIZING=OFF` and
  `UA_ENABLE_ENCRYPTION=OFF`, so the history backend and security endpoints
  cannot be claimed from this tree.
- **Consequence**: G3 OPC UA remains partial; see `docs/evidence/IEMS-G3/gate.md`.

### D11 — IEC104 control point table

- **EdgeC**: `targets/iems/app/iems_driver_adapter.c` has only the sentinel
  control row (IOA 0). Commands in the RemoteCtrl/RemoteRegu address range that
  are not in the table answer COT 47 and never reach a southbound write.
- **v3**: the site map supplied the actual control IOAs; that field xlsx is not
  in the repository (route §5, DEC-05 input exemption).
- **Consequence**: the positive control path is `BLOCKED` until the site map
  arrives; the negative path is covered by the TCP acceptance test.

### D12 — CAN/DLT645 are codec-level closed loops

- **EdgeC**: DLT645 has a PTY closed loop; the CAN driver is exercised by a
  codec roundtrip (encode as bus frame, decode, wrong-ID and short-frame
  negatives). No SocketCAN/vcan or RS485 transceiver is part of this tree.
- **v3**: real bus/RS485 behaviour was device-dependent; no recorded traces are
  in the repository.
- **Consequence**: real SocketCAN/RS485 and per-vendor device traces are bench
  `BLOCKED`, not `Verified`.
