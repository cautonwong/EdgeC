# IEMS-R1 scope freeze (W2-03)

Status: `Tested (synthetic)` — the R1 denominator below is exercised by the
repository tests and the trace v2 bench in this container. `Verified` requires a
real site + SHA256-pinned binaries (ENDSTATE §4/§6) and is not claimed.

## Included (R1 denominator)

| Capability | Evidence surface |
|---|---|
| PCS control (`CMD_ACTION_CONTROL` / 8005 sink) | `test_iems_pcs_sink`, `test_iems_control_loop`, `check_iems_control_slave.py` |
| BMS aggregate (racks, L2 derate, L3 trip) | `test_iems_bms_cluster_engine`, `test_iems_node` |
| Grid meter / southbound polling | `test_iems_driver_adapter*`, acceptance `iems-control-route` |
| Fire interlock (valid inputs → immediate trip) | `test_iems_fire_interlock_tick`, `test_iems_control_loop`, mutation `IEMS-D51-tick-trip` |
| Anti-backflow / TOU / demand | `test_iems_coordinator_strategies`, `test_iems_tou_demand`, `test_iems_demand_*` |
| Multi-client IEC 104 + `C_CS_NA_1` | `test_iems_iec104_north` (2 isolated sessions, clock sync) |
| MQTT northbound auth + idempotency + SnF | `test_northbound_*`, `test_iems_north_adapter` |
| One-command cutover / kill-switch rollback | `docs/evidence/IEMS-R1/SWITCH-RUNBOOK.md` |
| Single SOC policy | `iems_soc_policy.h`, `test_iems_soc_policy`, `test_iems_control_loop` |
| v3 parity (trace v2) | `docs/evidence/IEMS-R1/parity-report.md`, `V3-DIVERGENCES.md` |

## OUT_OF_SCOPE_R1 (carried to IEMS-R2)

- External customer templates and site-specific template catalogs that are not in
  the standard C&I ESS profile.
- The OPC UA server (`EN_OPCUA` / open62541) from the v3 tree.
- App Platform / cross-app WASM subscription for IEMS acceptance: R1 has zero
  dependency on it (spec invariant 5).
- Real-site hardware evidence (HIL/EMC/type test, real PCS/BMS/fire panel):
  remains `BLOCKED`, never labelled `Verified`.

These exclusions keep the R1 denominator finite and 100% testable in the
repository; they do not relax any included capability.
