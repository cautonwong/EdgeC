# EdgeC product configuration

`iems.json` and `dcu.json` are the default `--config` files installed by the
EdgeC packages (`/usr/bin/iems --config /etc/edgec/iems.json`,
`/usr/bin/dcu --config /etc/edgec/dcu.json`).

Both files are strict JSON objects. Only the documented keys are accepted, and
every value must be a string; an unknown key or a non-string value makes the
product refuse to start. Omitted keys fall back to the environment variables
documented by the products.

Common keys: `db_path`, `data_dir`, `shm_name`, `wal_path`, `snap_path`,
`mqtt_broker`, `north_sock`, `ui_sock`, `config_dir`, `alarm_lang`, `log_conf`.

Site inventory, protocol and alarm definitions live in a separate directory
selected with `config_dir` (for example `/etc/edgec/site`); leaving `config_dir`
unset keeps the built-in minimal startup behavior. Packaged service units use
`StateDirectory=edgec` and `/usr/lib/tmpfiles.d/edgec.conf` to create
`/var/lib/edgec` before the products start.

## systemd installation (DEB and TGZ)

Units are installed in `/usr/lib/systemd/system`:

- `edge-iems.service` -> `/usr/bin/iems --config /etc/edgec/iems.json`
- `edge-dcu.service` -> `/usr/bin/dcu --config /etc/edgec/dcu.json`
- `edgeos-launcher.service` -> `/usr/libexec/edgeos/edgeos-launcher`

`edge-webd@.service` is intentionally not shipped: the release package does not
contain an `/usr/bin/edge-webd` binary (the Go gateway is deployed separately).

The DEB `postinst` runs `systemd-sysusers`, `systemd-tmpfiles --create` and
`systemctl daemon-reload` when those tools are available. After unpacking the
TGZ manually, run them yourself before starting the units:

```
systemd-sysusers /usr/lib/sysusers.d/edgec.conf
systemd-tmpfiles --create /usr/lib/tmpfiles.d/edgec.conf
systemctl daemon-reload
```

The launcher public key `/etc/edgeos/launcher-ed25519.pub` is not shipped and
must be injected by the operator; see `/etc/edgeos/README.md`.
