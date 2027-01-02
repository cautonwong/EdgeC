# Reference Extension Apps (EAP-6)

Two minimal native ABI v2 apps exercising the shared host wire and sandbox:

- `driver/driver_app.c`: southbound driver reference. After the hello handshake
  it resolves `app.ref-driver.value`, publishes a 10-sample
  `point_publish_batch`, reports health, and acknowledges `command_write`
  events.
- `connector/connector_app.c`: northbound connector reference. It opens a
  private SQLite database under `$HOME` (`data_dir`), probes sandbox isolation
  (read-only root -> `EROFS`, sibling `data_dir` / core DB -> `EACCES`), reads
  its app-scoped secret in memory only (`secret_get`), and pulls/acks durable
  stream records (`stream_pull`/`stream_ack`).

`app.yaml` files describe the signed manifests; `entry_sha256` is filled in
when packaging the compiled ELF payload. `tests/test_extension_app_e2e.c`
builds and signs real `.eapp` bundles, launches them through the real
`edgeos-launcher` + `edge_app_mgr`/`app_host_runtime` product host ports, and
verifies hot-deploy, durable `data_dir` across upgrade, isolation, secrets, and
autonomous crash isolation.

## Language samples (lang/)

One minimal one-shot .eapp per SDK language — `lang/c`, `lang/cpp`,
`lang/go`, `lang/js`, `lang/python`, `lang/rust` — each with a
schema-valid `manifest.json` (ABI v2, `entry_sha256` placeholder filled
at packaging) and an entry that answers hello on the inherited ABI fd,
resolves/reads its point, publishes read+1.0, logs and exits.
`ci/scripts/check_eapp_ci.py` builds and runs all six against the fake
host in `catalog/eapp_harness.py` and asserts every call, alongside the
six-language SDK conformance vectors.

`lang/ts/` is the TypeScript script-profile seed (`execution_profile:
script`, `language: ts`). Only `main.ts` is checked in; `tools/ts_eapp_strip.py`
strips it to the deterministic single-file JS product whose SHA-256 is the
manifest `entry_sha256`, and `lang/ts/fake_host.c` runs the stripped product on
`components/data_plane/script_eapp_host` (embedded QuickJS) asserting the four-sample
sliding average publishes 221.0. The host component is linked into
`targets/app-host` (iems product closure and full build), and the signed
`.eapp` packaging/install/launcher path is documented in `sdk/README.md`; it is
not verified on real hardware. 二开者从零生成脚手架到签名打包 + 本地仿真的
一条命令流程见 `docs/ts-eapp-quickstart.md`。

## Northbound samples

- `northbound-mqtt/mqtt_app.py`: reads its point via the host SDK, then
  publishes to an MQTT broker (CONNECT/PUBLISH/PINGREQ/DISCONNECT,
  MQTT 3.1.1, no third-party dependency). Broker from
  `EDGEC_MQTT_HOST`/`EDGEC_MQTT_PORT`, allowlisted in the manifest
  egress. CI runs it against a loopback fake broker — not a real broker.
- `northbound-698/dlt698_master_app.py`: DL/T 698.45 master station —
  builds a GET-Request.Normal frame, verifies the GET-Response
  (HCS/FCS/OAD/A-XDR data) and publishes the decoded voltage via the
  host SDK. Peer from `EDGEC_698_HOST`/`EDGEC_698_PORT`. CI runs it
  against a loopback terminal simulator — not real hardware.

## End-to-end domain sample

`examples/e2e-domain-sample/` closes the loop the two northbound
samples above leave open: Modbus TCP + DL/T 698.45 simulated meters
southbound, unified through the hx `edge_point_mapping` table and
the semantic dictionary, then MQTT publish and a 698 master-station
GET northbound, with value/quality/source_ts asserted and a degraded
cycle answering DAR. Loopback simulators only — not real hardware.

## 台区算法包 (taiqu-algo/)

`taiqu-algo/` is an optional .eapp algorithm package (TAIQU-001):
three-phase unbalance time-series statistics, 台区 line-loss residual
analysis and per-meter anomaly scoring, all fixed-point integer
(mA / Wh / permille) and fully config-driven. It is not linked into
the iems/DCU product binaries. CI builds it warning-free and runs its
seeded synthetic regression (clean / unbalanced / loss+theft
injections vs `fixtures/baseline.json`) via `check_eapp_ci.py`;
`tests/test_taiqu_algo.c` covers hand-computed vectors in ctest.
Spec: `docs/evidence/TAIQU-001/spec.md`.
