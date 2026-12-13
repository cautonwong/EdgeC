# pki_bootstrap.py

Local OPC UA PKI bootstrap and config path checker.

## Generated layout

```
OUT/ca/ca.crt, ca/ca.key
OUT/server/server.crt, server/server.key
OUT/client/client.crt, client/client.key
OUT/pki/server/{trusted/issuers}/{certs,crl}/
OUT/pki/server/own/{certs,private}/
OUT/pki/client/...
OUT/MANIFEST.json
```

The server SAN always includes `DNS:localhost`, `IP:127.0.0.1` and the
application URI (`URI:urn:<cn>:server`); `--host` adds DNS/IP SANs. Server EKU
is `serverAuth`, client EKU is `clientAuth`. The server trust dir gets the CA
and client cert; the client trust dir gets the CA and server cert. Private keys
are mode `0600`.

## Commands

```sh
# Create (default RSA 3072, 3650 days)
python3 pki_bootstrap.py --init --out /tmp/field-pki --cn iems \
    --host pcs.local --uri urn:iems:server

# Verify pairing, CA signature, SAN, expiry, key modes
python3 pki_bootstrap.py --verify --out /tmp/field-pki

# Validate cert/key/trust paths in an OPC UA JSON config
python3 pki_bootstrap.py --check /etc/iems/opcua_cfg.json
```

`--init` refuses a non-empty output directory unless `--force` is given;
`--force` replaces only a tree that has the generated `MANIFEST.json`, so it
cannot delete an unrelated user directory.

Recognized config keys (case-insensitive, strings or string lists):
`cert/cert_file/certificate/...`, `key/key_file/private_key/...`,
`trust/trust_dir/trust_list/pki/...`. Relative paths resolve against the config
file directory. Trust paths must exist and, if a directory, contain at least one
file. A cert/key in the same object is also checked as a pair.

Exit codes: `0` ok, `1` check failed, `2` bad data/certificate, `3` usage or
missing OpenSSL.

## Selftest

Creates a throwaway CA/server/client with RSA 2048 in a temp dir, verifies it,
checks a valid config, then proves failures for missing cert, cert/key
mismatch, empty trust dir, world-readable key, and a tampered server cert. It
does not touch the host trust store.

This is a bootstrap for a site PKI decision, not a claim that the site's
production CA/trust policy is verified.
