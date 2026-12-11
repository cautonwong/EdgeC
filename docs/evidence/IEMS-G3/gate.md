# IEMS G3 evidence — devices and northbound contracts

Date: 2026-12-11
Worktree: `/home/power/worktrees/iems-g3-north` (branch `feat/g3-north-contracts`,
base `1f0d61f9`)
Scope: in-repo software only. Local mosquitto/PTY/mock transports are real
processes; real devices, field PKI, field brokers and site maps are `BLOCKED`.

**Gate verdict: not passed.** The software items below are `Tested (synthetic)`;
the field items are `BLOCKED` (route §5). No `Verified` claim is made.

## 1. Audit matrix

Status legend: `Implemented` = code + focused test at this HEAD; `Partial` =
some sub-items proven, named gaps remain; `Missing` = no implementation;
`Blocked` = requires field input/hardware/PKI.

| G3 line | Capability | Status | Evidence |
|---|---|---|---|
| 1 | 24-vendor semantic adapters (model/alias registry) | Implemented (synthetic) | `targets/iems/app/vendor/iems_vendor_semantics.c:723` (32 registry entries), `tests/test_iems_vendor_semantics.c` (32 cases) |
| 1 | Per-vendor real/recorded read-write trace + disconnect | Blocked | No per-vendor device traces or hardware in the repository; route §5 "真实 v3 轨迹/设备/台架" |
| 2 | IEC104 multi-client (isolated APCI sessions) | Implemented | `infra/iec104_transport/include/iec104_transport.h` (4 sessions), `targets/iems/app/iems_north_transport.c:51`, `tests/test_iems_iec104_north.c::test_two_clients_independent_apci` |
| 2 | IEC104 time sync / CP56Time2a | Implemented | `infra/drivers/io_drivers/src/driver_iec104.c:436-459`, `tests/test_iems_iec104_north.c::test_clock_sync_confirms_current_time` |
| 2 | IEC104 STOPDT (ACT→CON, pause spontaneous, STARTDT resume) | Implemented | `driver_iec104.c:164-168,657`, `tests/test_driver_iec104.c::test_stopdt_acknowledged_and_pauses_spontaneous`, new TCP case `test_tcp_loopback_stopdt_pauses_spontaneous` |
| 2 | IEC104 real control point table (RemoteCtrl/RemoteRegu) | Blocked | `targets/iems/app/iems_driver_adapter.c:217-221` — only the sentinel row (IOA 0); field xlsx absent (route §5, DEC-05) |
| 2 | IEC104 exception codes (COT 44/45/46/47, QOI negative) | Implemented | `driver_iec104.c:461-555`, `tests/test_iems_iec104_north.c::test_tcp_loopback_command_confirm` |
| 2 | IEC104 comparison with the old master | Partial | `acceptance/iems/tests/test_iems_iec104.py` exists but needs the product + test-platform; not run in this focused session |
| 3 | OPC UA server on real open62541 | Partial — engine + E2E, not product-wired | New `components/edge_io/src/engines/opcua_server_engine.c`, `tests/test_opcua_server_e2e.c`; no iems composition-root caller yet |
| 3 | OPC UA dynamic port | Implemented (engine) | `opcua_server_start(server, 0)` picks a free port; E2E asserts `opcua_server_port() > 0` |
| 3 | OPC UA history backend | Blocked | `third-party/CMakeLists.txt` forces `UA_ENABLE_HISTORIZING=OFF`; no history store backend |
| 3 | OPC UA security endpoints | Blocked | `UA_ENABLE_ENCRYPTION=OFF` in `third-party/CMakeLists.txt`; no field PKI/certificates |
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
| `test_opcua_server_e2e` (1 case) | real open62541 server + UA_Client: dynamic port, ns=2 read, update, write accept/reject | PASS |
| `test_driver_can` (4 cases) | CAN codec roundtrip, wrong-ID ignore, short frame, write reject | PASS |
| Static guards | component boundary, caller-allocated storage, component metadata, protocol-ID isolation, resource discipline, public-UV boundary | PASS |
| `check_single_responsibility.py` | pre-existing violation only: `targets/iems/app/iems_config_loader.c` 1510 > 1500 lines (untouched by this change) | FAIL (pre-existing) |
| `check_component_budgets.py` | `edge_io` not flagged; guard cannot finish without a full build (7 unrelated archives absent in a focused build) | NOT RUN (full build only) |
| `check_architecture_graph.py` | launched but did not finish in 43 min in this loaded container; killed | NOT RUN |

### Bug found and fixed by the new CAN test

`infra/drivers/io_drivers/src/driver_can.c` called
`net_buf_simple_init_with_data()`, which in this tree sets `len = 0` (only
`size`), so `can_decode_frame()` always saw an empty buffer and the CAN driver
could never return a value. The fix sets `nb.len = len` (same workaround already
present in `driver_cia402.c`).

## 3. BLOCKED items (exact)

These cannot be closed from this repository/container and must not be counted as
passing G3:

1. **Real 24-vendor devices**: one real/recorded read-write trace and disconnect
   behaviour per vendor. No device, recorder or per-vendor trace is present.
2. **IEC104 site control point table**: the RemoteCtrl/RemoteRegu IOA map
   (`24577+20n`, `25089+500n`) comes from the field xlsx, which is not in the
   repository. The positive control path is therefore untestable; only the
   rejection path (COT 47, no southbound write) is proven.
3. **Field PKI / OPC UA security endpoints**: vendored open62541 is built with
   `UA_ENABLE_ENCRYPTION=OFF`; no site certificates, trust list or policy
   decision exists.
4. **OPC UA history backend**: vendored open62541 is built with
   `UA_ENABLE_HISTORIZING=OFF`; no historian storage/retention decision.
5. **v3 OPC UA node tree / history comparison**: no v3 OPC UA server artifact or
   recorded node tree is in the repository.
6. **Field MQTT broker and site topics**: only a local `mosquitto` was used;
   site broker, ACLs and topic namespace are DEC-17 field inputs.
7. **Real RS485 / SocketCAN (vcan)**: the container has no transceiver and no
   permission to create `vcan`; DLT645 PTY and CAN codec loopback are stand-ins.
8. **Old-master IEC104 comparison**: the in-repo acceptance script needs the
   product process and test-platform; it was not run in this focused session.

## 4. Remaining software gaps

- OPC UA server engine is not started by the iems composition root; there is no
  config key, point map enumeration or write-route wiring to the aggregate root.
- `IEMS-G2-DRIFT` device-config/template extension has no artifact in EdgeC.
- The IEC104 control table has only the sentinel row (blocked input, but the
  software fill-in is also absent).
