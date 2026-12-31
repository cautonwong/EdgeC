# EdgeC launcher configuration

`edgeos-launcher.service` starts `/usr/libexec/edgeos/edgeos-launcher` with:

```
--peers-file /etc/edgeos/launcher-peers.conf
--pubkey /etc/edgeos/launcher-ed25519.pub
```

## `/etc/edgeos/launcher-peers.conf`

Shipped with comments only (empty allowlist). Add one decimal UID per line for
each trusted local peer that may request app spawns. Until a UID is listed,
every spawn request is denied.

## `/etc/edgeos/launcher-ed25519.pub`

Not shipped, because a public key cannot be generated on behalf of an
installation: it must be injected by the operator from the deployment's own
Ed25519 signing key. The launcher accepts either:

- 32 raw bytes of the Ed25519 public key, or
- 64 hexadecimal characters (with an optional trailing newline).

Install the operator-provided key with mode `0644`:

```
install -m 0644 /path/to/launcher-ed25519.pub /etc/edgeos/launcher-ed25519.pub
```

Until a valid key is present, the launcher itself still starts, but every app
install/verify request fails closed because the signature cannot be checked.
