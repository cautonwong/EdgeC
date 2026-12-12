# IEMS G3 evidence — devices and northbound contracts

Date: 2026-12-11
Worktree: `/home/power/worktrees/iems-g3-north` (branch `feat/g3-north-contracts`,
base `1f0d61f9`)
Scope: in-repo software only. Local mosquitto/PTY/mock transports are real
processes; real devices, field PKI, field brokers and site maps are `BLOCKED`.

**Gate verdict: not passed.** The software items below are `Tested (synthetic)`;
the field items are `BLOCKED` (route §5). No `Verified` claim is made.

The OPC UA rows were updated 2026-12-12 in
`/home/power/worktrees/iems-g3-opcua` (branch `fix/g3-opcua-product`, base
`fa9a6c8e`); see the run notes at the end of §2.

## 1. Audit matrix

Status legend: `Implemented` = code + focused test at this HEAD; `Partial` =
some sub-items proven, named gaps remain; `Missing` = no implementation;
`Blocked` = requires field input/hardware/PKI.

| G3 line | Capability | Status | Evidence |
|---|---|---|---|
| 1 | 24-vendor semantic adapters (model/alias registry) | Implemented (synthetic) | `targets/iems/app/vendor/iems_vendor_semantics.c:723` (32 registry entries), `tests/test_iems_vendor_semantics.c` (32 cases) |
| 1 | Per-vendor real/recorded read-write trace + disconnect | Partial (synthetic) | 24/24 adapters captured as `v3-recorded/simulator` in iems_v3 branch `fix/vendor-traces-2026-12-12` @ `229ce15` (`x64/acceptance/traces/vendor-sim-2026-12-12/`): 20 with write frames, 3 read-only, 1 write path blocked by adapter defect. Simulator provenance only, not Verified. Real-device traces and disconnect remain BLOCKED (route §5). |
| 1 | Adapter-library parity vs the 24 v3 traces | Partial (synthetic) | 24/24 replayed in iems_v3 `fix/vendor-parity-2026-12-12` @ `ebac2e1`: 10 PASS / 14 ISSUES / 0 BLOCKED. 12 ISSUES are v3 float-write truncation (v3 writes 120.0 for 120.5; EdgeC writes exact), 13-vendor UA get_mode gap (v3 info=3; EdgeC real value), coepo/kelong v3 tag nodes absent, inovance get_onoff mapping (v3 raw 1.0 vs EdgeC STANDBY=2). Scope: adapter-library replay (ctypes); the product-level control path is recorded in the next row. |
| 1 | Product-level replay of the 24 v3 traces | Tested (simulator) | 24/24 traces replayed through the real `iems` binary on 2026-12-12 (`acceptance/vendor_product/replay_vendor_product.py`): `vendor_cfg.json` binds device `VEND` to the trace adapter via `iems_vendor_registry_lookup` (unknown vendor aborts boot); the template `read_reg`/`write_reg` + `adapter[]` function aliases become runtime tags; OPC UA expert methods `ua_set_function`/`ua_get_function` (ns=2 `Vendor`, same names/args/JSON output as v3, node namespace differs from v3 ns=1) dispatch the adapter; writes pass the `iems_node_write_tag` shadow/old + `write_enable` gate and the execution port to a Modbus/TCP simulator. Result: **9 PASS / 15 ISSUES / 0 BLOCKED**. ISSUES are v3-side adapter quirks already seen in the library run: 11 float setpoint truncations (v3 truncates, EdgeC writes exact), 13 `get_mode` info=3 gaps, 3 vendors whose empty `set_connect`/`set_mode` return 0 in v3 but fail closed in EdgeC (livotek_hybrid, sinexcel, inovance), and 1 v3 wraparound of an out-of-range on/off value (feilton; EdgeC driver rejects it). Product tests `tests/test_iems_vendor_product.c` 6/6 (feilton, xiankong, forward alias, shadow deny, write gate closed, unknown vendor). Logs `/home/power/worktrees/logs/iems-vendor-product/replay-2026-12-12/`. Provenance `edgec-product/simulator`, not Verified. |
| 2 | IEC104 multi-client (isolated APCI sessions) | Implemented | `infra/iec104_transport/include/iec104_transport.h` (4 sessions), `targets/iems/app/iems_north_transport.c:51`, `tests/test_iems_iec104_north.c::test_two_clients_independent_apci` |
| 2 | IEC104 time sync / CP56Time2a | Implemented | `infra/drivers/io_drivers/src/driver_iec104.c:436-459`, `tests/test_iems_iec104_north.c::test_clock_sync_confirms_current_time` |
| 2 | IEC104 STOPDT (ACT→CON, pause spontaneous, STARTDT resume) | Implemented | `driver_iec104.c:164-168,657`, `tests/test_driver_iec104.c::test_stopdt_acknowledged_and_pauses_spontaneous`, new TCP case `test_tcp_loopback_stopdt_pauses_spontaneous` |
| 2 | IEC104 real control point table (RemoteCtrl/RemoteRegu) | Blocked | `targets/iems/app/iems_driver_adapter.c:217-221` — only the sentinel row (IOA 0); field xlsx absent (route §5, DEC-05) |
| 2 | IEC104 exception codes (COT 44/45/46/47, QOI negative) | Implemented | `driver_iec104.c:461-555`, `tests/test_iems_iec104_north.c::test_tcp_loopback_command_confirm` |
| 2 | IEC104 comparison with the old master | Partial | `acceptance/iems/tests/test_iems_iec104.py` exists but needs the product + test-platform; not run in this focused session |
| 3 | OPC UA server on real open62541 | Implemented (synthetic) — engine + product wiring | `components/edge_io/src/engines/opcua_server_engine.c`, `targets/iems/app/iems_opcua_service.c` (started by `iems_app_start`, gated by `opcua_cfg.json`), `tests/test_opcua_server_e2e.c`, `tests/test_iems_opcua_wiring.c` |
| 3 | OPC UA dynamic port | Implemented (synthetic) | `opcua_cfg.json` `port: 0` lets the kernel assign; engine reads it back with `opcua_server_port()`, product test asserts `iems_app_get_opcua_port() > 0` |
| 3 | OPC UA history backend | Implemented (synthetic) — in-repo SQLite backend (memory optional) | `third-party/CMakeLists.txt` builds `UA_ENABLE_HISTORIZING=ON`; the engine accepts a caller-owned backend (`opcua_server_options_t.history_backend`, `components/edge_io/src/engines/opcua_server_engine.c`); `infra/storage/sqlite_adapters/src/opcua_history_sqlite.c` persists Double values per node with bounded per-point retention, gated by `history_db` in `opcua_cfg.json` (absent = open62541 memory backend); `test_opcua_server_e2e` writes, restarts the engine/store, re-reads with `UA_Client_HistoryRead_raw`, and proves retention plus corrupt/unopenable-DB fail-closed |
| 3 | OPC UA security endpoints | Partial — self-signed synthetic; field PKI BLOCKED | `third-party/CMakeLists.txt` builds `UA_ENABLE_ENCRYPTION=OPENSSL` (only when OpenSSL is found); engine adds a Basic256Sha256 SignAndEncrypt endpoint; `test_opcua_server_e2e` starts it with a generated self-signed cert and connects a secured client. Site trust list/PKI decision is BLOCKED |
| 3 | OPC UA v3 node-tree/read-write/history comparison | Blocked | No v3 OPC UA server artifact or recorded node tree in the repository |
| 4 | MQTT broker, topics, reconnect/resubscribe | Implemented | `infra/drivers/mqtt_transport/src/mqtt_producer.c`, `tests/test_mqtt_subscribe.c` (5 cases, real mosquitto) |
| 4 | MQTT publish E2E (topic + payload through the northbound manager) | Implemented | New `tests/test_northbound_mqtt_e2e.c` (real mosquitto + Paho + MqttJson) |
| 4 | MQTT field broker / site topics | Blocked | Only local mosquitto in this container; route §5 "MQTT broker/现场主题" (DEC-17) |
| 5 | DLT645 over PTY (RS485 stand-in) | Implemented | `tests/test_iems_dlt645_uart_pty.c` (3 cases), `test_driver_dlt645`, `test_dlt645_codec` |
| 5 | CAN minimal closed loop | Implemented (mock) | New `tests/test_driver_can.c` (encode→decode, wrong ID, short frame, write reject) |
| 5 | Real RS485 transceiver / SocketCAN/vcan | Blocked | No device/vcan capability in this container; bench task |
| 6 | `IEMS-G2-DRIFT` extended to device config/templates | Missing in this tree | No `v3-pin.json`/`drift-report` tooling or artifact; G2-DRIFT is owned by the migration workstream, not EdgeC |
| — | Contract differences recorded | Implemented | `docs/evidence/IEMS-R1/V3-DIVERGENCES.md` G3 D10–D12 |
| — | Per-capability coverage report | Qualitative only | This matrix. No numeric coverage claim; G2 trace coverage is a separate gate |

## 2. Proven in this run

See `docs/evidence/IEMS-G3/verify.log` for the exact captured output.

1. Configure (single product, focused build):
   `cmake -S . -B /tmp/edgec-build/iems-g3-north -G Ninja -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems`
2. Build only the affected test targets with `-j2`.
3. Focused `ctest -R ... --output-on-failure` for the cases below.

| Test | What it proves | Result |
|---|---|---|
| `test_iems_north_iec104` (8 cases) | multi-client isolation, CP56 time sync, STOPDT pause/resume, COT 44/45/46/47, GI | PASS (8/8) |
| `test_driver_iec104` (14 cases) | driver APCI state machine, t1 timeout, STOPDT/STARTDT, spont deadband | PASS |
| `test_northbound_mqtt_e2e` (1 case) | real broker E2E: `edge/N1/NDATA` + `{"p":"VOLTAGE_A","v":231.7}` | PASS |
| `test_mqtt_subscribe` (5 cases) | real broker subscribe/wildcard/duplicate/reconnect-resubscribe | PASS |
| `test_iems_dlt645_uart_pty` (3 cases) | DLT645 read/write over PTY | PASS |
| `test_driver_dlt645` (3 cases), `test_dlt645_codec` (13 cases) | DLT645 codec/frames/bad checksum | PASS |
| `test_opcua_server_e2e` (5 cases) | real open62541 server + UA_Client: dynamic port, ns=2 read, update, write accept/reject; UA_Client history read from the memory backend; SQLite history survives engine+store restart and applies per-point retention; corrupt/unopenable history DB fails open; self-signed Basic256Sha256 SignAndEncrypt endpoint starts and serves a secured client | PASS |
| `test_iems_opcua_wiring` (4 cases) | product assembly path: `opcua_cfg.json` gates the server, port 0 is kernel-assigned, latest values are readable over ns=2, writes are rejected by the product gate and by aggregate-root route resolution; missing config disables the server; a configured corrupt `history_db` aborts boot (fail-closed) | PASS |
| `test_iems_vendor_product` (6 cases) | product-level vendor set/get through the OPC UA expert methods: feilton and xiankong dispatch, template `adapter[]` alias (absolute), shadow/old denies set before adapter execution while get stays readable, `write_enable=false` denies set, unknown vendor aborts boot | PASS (6/6) |
| `test_driver_can` (4 cases) | CAN codec roundtrip, wrong-ID ignore, short frame, write reject | PASS |
| Static guards | component boundary, caller-allocated storage, component metadata, protocol-ID isolation, resource discipline, public-UV boundary | PASS |
| `check_single_responsibility.py` | pre-existing violation when this slice ran (`iems_config_loader.c` 1510 > 1500); fixed by the integration SRP extraction `fa9a6c8e` (loader 1462 lines), current guard rc 0 | PASS (fixed) |
| `check_component_budgets.py` | `edge_io` not flagged; guard cannot finish without a full build (7 unrelated archives absent in a focused build) | NOT RUN (full build only) |
| `check_architecture_graph.py` | launched but did not finish in 43 min in this loaded container; killed | NOT RUN |

### Vendor product-path run (2026-12-12)

Worktree `/home/power/worktrees/iems-vendor-product` (branch `fix/vendor-product-path`,
base `20f3f5a3`), build `/tmp/edgec-build/iems-vendor-product` (Debug, Ninja,
`-DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF`). The replay harness stages each
v3 trace directory as a product config, starts `products/iems/bin/iems` against a
Python Modbus/TCP simulator, and drives the schedule through
`acceptance/bin/opcua_method_probe` (anonymous UA client, ns=2 `Vendor`
methods). Set/get outputs, southbound write frames, polled read registers and
the simulator's final registers are compared with the trace. Logs:
`/home/power/worktrees/logs/iems-vendor-product/replay-2026-12-12/` (24
per-vendor JSON reports + `summary.json`). Result 9 PASS / 15 ISSUES / 0
BLOCKED; simulator provenance only, not Verified.

### Bug found and fixed by the new CAN test

`infra/drivers/io_drivers/src/driver_can.c` called
`net_buf_simple_init_with_data()`, which in this tree sets `len = 0` (only
`size`), so `can_decode_frame()` always saw an empty buffer and the CAN driver
could never return a value. The fix sets `nb.len = len` (same workaround already
present in `driver_cia402.c`).

### G3 OPC UA closure run (2026-12-12)

Worktree `/home/power/worktrees/iems-g3-opcua` (branch `fix/g3-opcua-product`,
base `fa9a6c8e`). Build `/tmp/edgec-build/iems-g3-opcua` (Debug, Ninja,
`-DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF`). Logs:
`/home/power/worktrees/logs/iems-g3-opcua/`.

- Configure (`configure.log`): `cmake -S . -B /tmp/edgec-build/iems-g3-opcua -G
  Ninja -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3` → rc=0;
  `UA_ENABLE_HISTORIZING=ON`, `UA_ENABLE_ENCRYPTION=OPENSSL` in `CMakeCache.txt`.
- Build (`-j1`, `build.log`): `ninja -j1 tests/test_opcua_server_e2e
  tests/test_iems_opcua_wiring tests/test_uns_sparkplug_opcua
  tests/test_northbound_downlink_e2e tests/test_iems_app_teardown
  tests/test_northbound_mqtt_e2e products/iems/bin/iems` → rc=0.
- Focused `ctest` (`ctest.log`, run under `flock /tmp/edgec-ctest.lock`):
  `test_uns_sparkplug_opcua`, `test_iems_app_teardown`,
  `test_northbound_downlink_e2e`, `test_northbound_mqtt_e2e`,
  `test_opcua_server_e2e` (32.5 s), `test_iems_opcua_wiring` (22.1 s) → 6/6
  passed. `opcua_tests_direct.log` shows 3/3 and 3/3 cases.
- Guards (all rc=0, `guard_*.log`): `check_single_responsibility.py --root .`,
  `check_composition_root_budget.py --root .`, `check_doc_references.py --root
  .`, `check_build_warnings.py --log .../build.log --root .`.

Environment note: this container's DNS does not answer reverse (PTR) queries,
so open62541's POSIX listen-socket `getnameinfo` stalls ~10 s per server start
(the same class as the 180 s flake noted above). The server runs on its own
thread, so product boot is not blocked; the tests retry client connects past
the stall. Field DNS is not assumed.

### In-repo SQLite history backend (2026-12-12)

Worktree `/home/power/worktrees/iems-opcua-historian` (branch
`fix/opcua-historian`, base `ca8e3c8a`). Build
`/tmp/edgec-build/iems-opcua-historian` (Debug, Ninja,
`-DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF`), `-j1`; focused `ctest` under
`flock /tmp/edgec-ctest.lock`. The backend is
`infra/storage/sqlite_adapters/{include,src}/opcua_history_sqlite.*`; the
product gate is `opcua_cfg.json` `history_db` (+ `history_max_rows`). The
existing memory backend remains the default when `history_db` is absent.
Logs: `/home/power/worktrees/logs/iems-opcua-historian/`.

- Build (`build.log`): `ninja -j1 tests/test_opcua_server_e2e
  tests/test_iems_opcua_wiring products/iems/bin/iems` → rc=0.
- Focused `ctest` (`ctest.log`): `test_opcua_server_e2e` 54.1 s,
  `test_iems_opcua_wiring` 22.2 s → 2/2 passed. Direct runs
  (`tests_direct.log`): 5/5 and 4/4 cases PASSED.
- Guards (all rc=0): `check_single_responsibility.py`,
  `check_composition_root_budget.py`, `check_doc_references.py`,
  `check_build_warnings.py` (no new warnings in the new files).

## 3. BLOCKED items (exact)

These cannot be closed from this repository/container and must not be counted as
passing G3:

1. **Real 24-vendor devices**: one real/recorded read-write trace and disconnect
   behaviour per vendor. No device, recorder or per-vendor trace is present.
2. **IEC104 site control point table**: the RemoteCtrl/RemoteRegu IOA map
   (`24577+20n`, `25089+500n`) comes from the field xlsx, which is not in the
   repository. The positive control path is therefore untestable; only the
   rejection path (COT 47, no southbound write) is proven.
3. **Field PKI / OPC UA trust anchors**: the in-repo self-signed Basic256Sha256
   endpoint is `Tested (synthetic)`; no site certificates, trust list, CRLs or
   policy decision exists, so field security remains `BLOCKED`.
4. **Site OPC UA historian**: the in-repo SQLite backend (bounded per-point
   retention, `history_db` config) is `Tested (synthetic)`; the site historian
   product choice, the site retention window and site storage sizing are not in
   the repository and remain `BLOCKED`.
5. **v3 OPC UA node tree / history comparison**: no v3 OPC UA server artifact or
   recorded node tree is in the repository.
6. **Field MQTT broker and site topics**: only a local `mosquitto` was used;
   site broker, ACLs and topic namespace are DEC-17 field inputs.
7. **Real RS485 / SocketCAN (vcan)**: the container has no transceiver and no
   permission to create `vcan`; DLT645 PTY and CAN codec loopback are stand-ins.
8. **Old-master IEC104 comparison**: the in-repo acceptance script needs the
   product process and test-platform; it was not run in this focused session.

## 4. Remaining software gaps

- OPC UA v3 node-tree/read-write/history comparison still needs a v3 server
  artifact or recorded node tree (BLOCKED input above).
- `IEMS-G2-DRIFT` device-config/template extension has no artifact in EdgeC.
- The IEC104 control table has only the sentinel row (blocked input, but the
  software fill-in is also absent).
