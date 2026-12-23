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
