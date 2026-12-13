#!/usr/bin/env python3
"""Bootstrap a local PKI for an OPC UA field deployment and check config paths.

``--init`` creates a CA, server and client certificate with OpenSSL, plus the
OPC UA trust/issuer directory layout:

  OUT/ca/ca.crt, ca/ca.key
  OUT/server/server.crt, server/server.key
  OUT/client/client.crt, client/client.key
  OUT/pki/server/{trusted,issuers}/{certs,crl}/...
  OUT/pki/server/own/{certs,private}/...
  OUT/pki/client/... (same shape)
  OUT/MANIFEST.json

``--verify`` re-checks key/cert pairing, CA signatures, SANs, expiry and key
permissions. ``--check CONFIG`` walks a JSON config (e.g. opcua_cfg.json) and
validates every cert/key/trust path it names.

This is a local bootstrap for a site PKI decision; it does not claim that the
site's production CA or trust policy is verified.

Usage:
  python3 pki_bootstrap.py --init --out /tmp/field-pki --cn iems --host pcs.local
  python3 pki_bootstrap.py --verify --out /tmp/field-pki
  python3 pki_bootstrap.py --check /etc/iems/opcua_cfg.json --out /tmp/field-pki
  python3 pki_bootstrap.py --selftest
"""

from __future__ import annotations

import argparse
import contextlib
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

SCHEMA = "iems-pki-bootstrap/v1"
CERT_KEYS = {"cert", "cert_file", "certificate", "certificate_file", "server_cert",
             "server_certificate", "own_cert", "cert_path", "cacert", "ca_cert"}
KEY_KEYS = {"key", "key_file", "private_key", "private_key_file", "server_key",
            "key_path", "privatekey"}
TRUST_KEYS = {"trust", "trust_dir", "trust_list", "trusted_certs",
              "trusted_certificates", "pki", "pki_dir", "trust_path", "trusted",
              "issuer_certs", "trusted_ca", "ca_dir"}


class PkiError(Exception):
    """Data or certificate failure (exit 2)."""


class UsageError(Exception):
    """Bad invocation or missing openssl (exit 3)."""


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _openssl(*args: str, input_text: str | None = None) -> str:
    try:
        proc = subprocess.run(["openssl", *args], capture_output=True,
                              text=True, input=input_text, check=False)
    except FileNotFoundError as exc:
        raise UsageError("openssl is not installed") from exc
    if proc.returncode != 0:
        raise PkiError(f"openssl {' '.join(args)} failed: {proc.stderr.strip()}")
    return proc.stdout


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _write(path: Path, text: str, mode: int = 0o644) -> None:
    path.write_text(text, encoding="utf-8")
    os.chmod(path, mode)


def _san(hosts: list[str], uri: str) -> str:
    entries = ["DNS:localhost", "IP:127.0.0.1"]
    for host in hosts:
        entries.append(f"IP:{host}" if host.count(".") == 3 and host.replace(".", "").isdigit()
                       else f"DNS:{host}")
    entries.append(f"URI:{uri}")
    return ",".join(dict.fromkeys(entries))


def init_pki(out: Path, cn: str, hosts: list[str], uri: str | None = None,
             days: int = 3650, key_bits: int = 3072, force: bool = False) -> dict:
    out = Path(out)
    if out.exists() and any(out.iterdir()):
        if not force:
            raise PkiError(f"{out} is not empty; pass --force to replace the generated tree")
        if not (out / "MANIFEST.json").is_file():
            raise PkiError(f"{out}: refusing --force without MANIFEST.json")
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)
    uri = uri or f"urn:{cn}:server"
    for sub in ("ca", "server", "client",
                "pki/server/trusted/certs", "pki/server/trusted/crl",
                "pki/server/issuers/certs", "pki/server/issuers/crl",
                "pki/server/own/certs", "pki/server/own/private",
                "pki/client/trusted/certs", "pki/client/trusted/crl",
                "pki/client/issuers/certs", "pki/client/issuers/crl",
                "pki/client/own/certs", "pki/client/own/private"):
        (out / sub).mkdir(parents=True, exist_ok=True)
    ca_dir, server_dir, client_dir = out / "ca", out / "server", out / "client"

    _openssl("req", "-x509", "-newkey", f"rsa:{key_bits}", "-sha256", "-nodes",
             "-days", str(days), "-keyout", str(ca_dir / "ca.key"),
             "-out", str(ca_dir / "ca.crt"), "-subj", f"/CN={cn}-CA",
             "-addext", "basicConstraints=critical,CA:TRUE",
             "-addext", "keyUsage=critical,keyCertSign,cRLSign",
             "-addext", "subjectKeyIdentifier=hash")
    for role, subject, eku, san in (
        ("server", f"{cn}-server", "serverAuth", _san(hosts, uri)),
        ("client", f"{cn}-client", "clientAuth", f"URI:urn:{cn}:client"),
    ):
        directory = server_dir if role == "server" else client_dir
        _openssl("req", "-new", "-newkey", f"rsa:{key_bits}", "-sha256", "-nodes",
                 "-keyout", str(directory / f"{role}.key"),
                 "-out", str(directory / f"{role}.csr"), "-subj", f"/CN={subject}")
        ext = (
            "basicConstraints=critical,CA:FALSE\n"
            "keyUsage=critical,digitalSignature,keyEncipherment\n"
            f"extendedKeyUsage={eku}\n"
            f"subjectAltName={san}\n"
            "subjectKeyIdentifier=hash\n"
            "authorityKeyIdentifier=keyid,issuer\n"
        )
        ext_path = out / f".{role}.ext"
        _write(ext_path, ext)
        _openssl("x509", "-req", "-in", str(directory / f"{role}.csr"),
                 "-CA", str(ca_dir / "ca.crt"), "-CAkey", str(ca_dir / "ca.key"),
                 "-CAcreateserial", "-days", str(days), "-sha256",
                 "-out", str(directory / f"{role}.crt"), "-extfile", str(ext_path))
        ext_path.unlink()

    for root in (out / "pki/server", out / "pki/client"):
        _write(root / "trusted/certs/ca.crt", (ca_dir / "ca.crt").read_text(encoding="utf-8"))
        _write(root / "issuers/certs/ca.crt", (ca_dir / "ca.crt").read_text(encoding="utf-8"))
        role = "server" if root.name == "server" else "client"
        _write(root / f"own/certs/{role}.crt", (out / role / f"{role}.crt").read_text(encoding="utf-8"))
        _write(root / f"own/private/{role}.key", (out / role / f"{role}.key").read_text(encoding="utf-8"),
               mode=0o600)
    _write(out / "pki/server/trusted/certs/client.crt",
           (client_dir / "client.crt").read_text(encoding="utf-8"))
    _write(out / "pki/client/trusted/certs/server.crt",
           (server_dir / "server.crt").read_text(encoding="utf-8"))

    for path in list(out.glob("ca/*.key")) + list(out.glob("*/*.key")) + list(out.glob("pki/*/own/private/*")):
        os.chmod(path, 0o600)
    for path in list(out.glob("ca/*.srl")) + list(out.glob("*/*.csr")):
        path.unlink(missing_ok=True)

    files = sorted(str(path.relative_to(out)) for path in out.rglob("*") if path.is_file())
    manifest = {
        "schema": SCHEMA,
        "created_utc": utc_now(),
        "common_name": cn,
        "uri": uri,
        "hosts": hosts,
        "days": days,
        "key_bits": key_bits,
        "files": {name: _sha256(out / name) for name in files},
    }
    _write(out / "MANIFEST.json", json.dumps(manifest, ensure_ascii=False, indent=2) + "\n")
    return manifest


def _check(name: str, ok: bool, detail: str = "") -> dict:
    return {"check": name, "ok": bool(ok), "detail": detail}


def _pubkey_cert(path: Path) -> str:
    return _openssl("x509", "-in", str(path), "-noout", "-pubkey").strip()


def _pubkey_key(path: Path) -> str:
    return _openssl("pkey", "-in", str(path), "-pubout").strip()


def verify_pki(out: Path) -> dict:
    out = Path(out)
    checks: list[dict] = []
    files = {
        "ca_cert": out / "ca/ca.crt", "ca_key": out / "ca/ca.key",
        "server_cert": out / "server/server.crt", "server_key": out / "server/server.key",
        "client_cert": out / "client/client.crt", "client_key": out / "client/client.key",
    }
    for label, path in files.items():
        checks.append(_check(f"exists {label}", path.is_file(), str(path)))
    if not all(item["ok"] for item in checks):
        return {"schema": SCHEMA, "out": str(out), "ok": False, "checks": checks}
    for role in ("server", "client"):
        try:
            same = _pubkey_cert(files[f"{role}_cert"]) == _pubkey_key(files[f"{role}_key"])
            checks.append(_check(f"{role} cert/key match", same))
        except PkiError as exc:
            checks.append(_check(f"{role} cert/key match", False, str(exc)))
    try:
        _openssl("verify", "-CAfile", str(files["ca_cert"]),
                 str(files["server_cert"]), str(files["client_cert"]))
        checks.append(_check("certificates signed by CA", True))
    except PkiError as exc:
        checks.append(_check("certificates signed by CA", False, str(exc)))
    ca_text = _openssl("x509", "-in", str(files["ca_cert"]), "-noout", "-text")
    checks.append(_check("CA basicConstraints", "CA:TRUE" in ca_text))
    server_text = _openssl("x509", "-in", str(files["server_cert"]), "-noout", "-text")
    checks.append(_check("server SAN localhost", "DNS:localhost" in server_text))
    checks.append(_check("server SAN 127.0.0.1", "IP Address:127.0.0.1" in server_text))
    checks.append(_check("server SAN URI", "URI:" in server_text))
    for role in ("server", "client"):
        for ext in ("crt", "key"):
            path = out / role / f"{role}.{ext}"
            if ext == "key":
                mode = path.stat().st_mode & 0o777
                checks.append(_check(f"{role} key permissions", mode & 0o077 == 0, oct(mode)))
        try:
            _openssl("x509", "-checkend", "0", "-noout", "-in", str(out / role / f"{role}.crt"))
            checks.append(_check(f"{role} not expired", True))
        except PkiError as exc:
            checks.append(_check(f"{role} not expired", False, str(exc)))
    for root in ("server", "client"):
        trust = out / "pki" / root / "trusted/certs"
        checks.append(_check(f"{root} trust dir has CA", (trust / "ca.crt").is_file()))
    return {"schema": SCHEMA, "out": str(out),
            "ok": all(item["ok"] for item in checks), "checks": checks}


def _path_value(value, config_dir: Path) -> Path:
    path = Path(os.path.expandvars(os.path.expanduser(value)))
    return path if path.is_absolute() else config_dir / path


def _check_cert(path: Path) -> tuple[bool, str]:
    if not path.is_file():
        return False, f"missing {path}"
    try:
        subject = _openssl("x509", "-in", str(path), "-noout", "-subject").strip()
    except PkiError as exc:
        return False, f"{path}: not a certificate ({exc})"
    return True, subject


def _check_key(path: Path) -> tuple[bool, str]:
    if not path.is_file():
        return False, f"missing {path}"
    mode = path.stat().st_mode & 0o777
    if mode & 0o077:
        return False, f"{path}: permissions {oct(mode)} allow group/world access"
    try:
        _openssl("pkey", "-in", str(path), "-noout")
    except PkiError as exc:
        return False, f"{path}: not a private key ({exc})"
    return True, f"mode {oct(mode)}"


def _check_trust(path: Path) -> tuple[bool, str]:
    if not path.exists():
        return False, f"missing {path}"
    if path.is_dir():
        entries = [item for item in path.rglob("*") if item.is_file()]
        return bool(entries), f"{path}: {len(entries)} file(s)"
    return True, str(path)


def _walk_config(node, label: str, config_dir: Path, checks: list[dict]) -> None:
    if isinstance(node, dict):
        cert_path = key_path = None
        for key, value in node.items():
            lower = key.lower()
            kind = ("cert" if lower in CERT_KEYS else
                    "key" if lower in KEY_KEYS else
                    "trust" if lower in TRUST_KEYS else None)
            values = value if isinstance(value, list) else [value]
            if kind is None:
                _walk_config(value, f"{label}/{key}", config_dir, checks)
                continue
            for index, item in enumerate(values):
                if not isinstance(item, str) or not item.strip():
                    continue
                path = _path_value(item, config_dir)
                suffix = f"[{index}]" if isinstance(value, list) else ""
                ok, detail = {"cert": _check_cert, "key": _check_key,
                              "trust": _check_trust}[kind](path)
                checks.append(_check(f"{label}/{key}{suffix}", ok, detail))
                if kind == "cert":
                    cert_path = path
                elif kind == "key":
                    key_path = path
            if kind is not None and isinstance(value, (dict, list)):
                _walk_config(value, f"{label}/{key}", config_dir, checks)
        if cert_path is not None and key_path is not None:
            try:
                same = _pubkey_cert(cert_path) == _pubkey_key(key_path)
                checks.append(_check(f"{label}: cert/key pair", same))
            except PkiError as exc:
                checks.append(_check(f"{label}: cert/key pair", False, str(exc)))
    elif isinstance(node, list):
        for index, item in enumerate(node):
            _walk_config(item, f"{label}[{index}]", config_dir, checks)


def check_configs(configs: list[Path]) -> dict:
    all_checks: list[dict] = []
    for config in configs:
        config = Path(config)
        try:
            doc = json.loads(config.read_text(encoding="utf-8"))
        except OSError as exc:
            raise UsageError(f"cannot read {config}: {exc}") from exc
        except ValueError as exc:
            raise PkiError(f"{config}: invalid JSON: {exc}") from exc
        before = len(all_checks)
        _walk_config(doc, config.name, config.resolve().parent, all_checks)
        if len(all_checks) == before:
            all_checks.append(_check(config.name, False, "no cert/key/trust path found"))
    return {"schema": SCHEMA, "configs": [str(path) for path in configs],
            "ok": all(item["ok"] for item in all_checks), "checks": all_checks}


# --------------------------------------------------------------------------
# selftest
# --------------------------------------------------------------------------

def _write_config(path: Path, **paths) -> None:
    _write(path, json.dumps({"opcua": paths}, ensure_ascii=False, indent=2) + "\n")


def run_selftest() -> int:
    checks: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str = "") -> None:
        checks.append((name, ok, detail))

    if shutil.which("openssl") is None:
        print("FAIL openssl is not installed", file=sys.stderr)
        return 3
    with tempfile.TemporaryDirectory(prefix="iems-pki-selftest-") as tmp:
        root = Path(tmp)
        pki_dir = root / "pki-out"
        manifest = init_pki(pki_dir, "field-kit-selftest", ["pcs.local"],
                            key_bits=2048, days=2)
        check("init manifest", manifest["schema"] == SCHEMA and
              (pki_dir / "MANIFEST.json").is_file())
        report = verify_pki(pki_dir)
        check("verify init ok", report["ok"], json.dumps(
            [item for item in report["checks"] if not item["ok"]]))

        good = root / "opcua_cfg.json"
        _write_config(good,
                      certificate=str(pki_dir / "server/server.crt"),
                      private_key=str(pki_dir / "server/server.key"),
                      trust_list=str(pki_dir / "pki/server/trusted"))
        result = check_configs([good])
        check("config check ok", result["ok"], json.dumps(
            [item for item in result["checks"] if not item["ok"]]))

        missing = root / "missing_cfg.json"
        _write_config(missing, certificate=str(root / "absent.crt"))
        result = check_configs([missing])
        check("missing cert fails", result["ok"] is False)

        mismatch = root / "mismatch_cfg.json"
        _write_config(mismatch, certificate=str(pki_dir / "server/server.crt"),
                      private_key=str(pki_dir / "client/client.key"))
        result = check_configs([mismatch])
        check("cert/key mismatch fails", result["ok"] is False)
        check("mismatch names pair check",
              any("cert/key pair" in item["check"] and not item["ok"]
                  for item in result["checks"]))

        empty = root / "empty-trust"
        empty.mkdir()
        empty_cfg = root / "empty_cfg.json"
        _write_config(empty_cfg, trust_list=str(empty))
        result = check_configs([empty_cfg])
        check("empty trust dir fails", result["ok"] is False)

        key_file = pki_dir / "server/server.key"
        os.chmod(key_file, 0o644)
        result = check_configs([good])
        check("world-readable key fails", result["ok"] is False)
        os.chmod(key_file, 0o600)

        tampered = root / "tampered"
        shutil.copytree(pki_dir, tampered)
        shutil.copy2(tampered / "client/client.crt", tampered / "server/server.crt")
        report = verify_pki(tampered)
        check("tampered server cert fails", report["ok"] is False)

        foreign = root / "foreign-dir"
        foreign.mkdir()
        (foreign / "keep.txt").write_text("do not delete", encoding="utf-8")
        try:
            init_pki(foreign, "foreign", [], key_bits=2048, days=2, force=True)
            check("force without MANIFEST refused", False)
        except PkiError:
            check("force without MANIFEST refused", True)
            check("foreign file preserved", (foreign / "keep.txt").is_file())

        check("selftest flag parsed", build_parser().parse_args(["--selftest"]).selftest)
        with contextlib.redirect_stderr(io.StringIO()):
            code = main(["--init"])
        check("init without --out rc=3", code == 3)

    passed = sum(1 for _, ok, _ in checks if ok)
    for name, ok, detail in checks:
        suffix = f" ({detail})" if detail and not ok else ""
        print(f"{'PASS' if ok else 'FAIL'} {name}{suffix}")
    print(f"selftest {passed}/{len(checks)} ok")
    return 0 if passed == len(checks) else 1


class Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        self.print_usage(sys.stderr)
        print(f"FAIL {message}", file=sys.stderr)
        raise SystemExit(3)


def build_parser() -> argparse.ArgumentParser:
    parser = Parser(description="OPC UA field PKI bootstrap and config check")
    parser.add_argument("--init", action="store_true", help="create CA/server/client")
    parser.add_argument("--verify", action="store_true", help="verify an existing tree")
    parser.add_argument("--check", type=Path, action="append", default=[],
                        help="validate cert/key/trust paths in a JSON config")
    parser.add_argument("--out", type=Path, help="PKI output directory")
    parser.add_argument("--cn", default="iems")
    parser.add_argument("--host", action="append", default=[],
                        help="extra SAN hostname/IP, repeatable")
    parser.add_argument("--uri", default=None)
    parser.add_argument("--days", type=int, default=3650)
    parser.add_argument("--key-bits", type=int, default=3072)
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--selftest", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.selftest:
        if args.init or args.verify or args.check or args.out:
            print("FAIL --selftest takes no other mode", file=sys.stderr)
            return 3
        return run_selftest()
    modes = sum((args.init, args.verify, bool(args.check)))
    if modes != 1:
        print("FAIL use exactly one of --init, --verify, --check", file=sys.stderr)
        return 3
    try:
        if args.init:
            if args.out is None or not args.cn:
                print("FAIL --init needs --out and --cn", file=sys.stderr)
                return 3
            manifest = init_pki(args.out, args.cn, args.host, args.uri,
                                args.days, args.key_bits, args.force)
            print(json.dumps(manifest, ensure_ascii=False, indent=2))
            return 0
        if args.verify:
            if args.out is None:
                print("FAIL --verify needs --out", file=sys.stderr)
                return 3
            report = verify_pki(args.out)
        else:
            report = check_configs(args.check)
        print(json.dumps(report, ensure_ascii=False, indent=2))
        return 0 if report["ok"] else 1
    except UsageError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 3
    except PkiError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
