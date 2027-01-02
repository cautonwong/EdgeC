# EdgeC app SDK v1

Minimal verifiable slice of T13. The WIT contract is the source of truth; every
language SDK is a thin codec over one socket framing, and all languages replay
the same conformance vectors.

## Status

- `sdk/wit/app.v1.wit` is frozen at `edgeos:app@1.0.0`.
- Function names, wasm symbols and status are generated from
  `sdk/abi/functions.json` into each language's ABI table. The framing and JSON
  codecs remain hand-written.
- `sdk/c/edge_app_sdk.h` is generated from `sdk/wit/app.v1.wit` by
  `tools/gen_app_sdk.py` (the header is not hand-written).
  `ci/scripts/check_sdk_wit.py` regenerates the header bytes in memory and
  compares every byte with the committed file; a manual edit, stale hash or
  WIT change that was not regenerated fails the guard. `sdk/c/edge_app_sdk.c`
  remains hand-written.
- Native sidecars (C, Python, Go) connect over an inherited socketpair. The JS
  adapter is intended for the in-process QuickJS host; its runner uses a Unix
  socket to exercise the same framing.
- No SDK includes `datahub.h` or touches shared memory.

## Generated tables

`sdk/abi/functions.json` is the single function list. Edit it, then run:

```bash
python3 tools/gen_sdk.py --root .
```

The generator writes `sdk/c/generated/edge_app_abi_functions.h`,
`sdk/python/edge_app_abi.py`, `sdk/go/edge_app_abi.go` and
`sdk/js/edge_app_abi.mjs`, and cross-checks the spec against the WIT and
`sdk/abi_status.json`. `tools/gen_sdk.py --check` runs in ctest as
`test_sdk_generated`; a stale table fails the build.

## Contract

Host functions, WIT name to JSON `fn`:

| WIT | JSON | Result |
| --- | --- | --- |
| `point-resolve(name)` | `point_resolve` | `{handle, access}` |
| `point-read(handle)` | `point_read` | `{value, quality, source_ts}` |
| `point-subscribe(handle, deadband, min-interval-ms, max-interval-ms)` | `point_subscribe` | `{subscription}` |
| `point-publish(handle, sample)` | `point_publish` | `{}` |
| `log(level, message)` | `log` | `{}` |
| `now()` | `now` | `{now_ms}` |

Exports: `app_init`, `app_on_event(event)`, `app_stop`. The SDK can dispatch
all three; app-host currently calls only `app_init` and `app_stop`, and host to
app event delivery is not wired yet.

Error codes: `denied_not_granted`, `denied_scope`, `denied_expired`,
`denied_revoked`, `denied_policy`, `denied_quota`,
`denied_package_mismatch`, `denied_abi`, `invalid_manifest`, `not_found`,
`stale`, `busy`, `invalid`, `internal`. SDKs surface a typed error that keeps
the original code.

## Framing

One request and one response per message. Each message is a 4-byte big-endian
length prefix followed by that many bytes of UTF-8 JSON.

Request:

```json
{"id":1,"fn":"point_read","args":{"handle":7}}
```

Success response:

```json
{"id":1,"ok":true,"result":{"value":{"float":220.5},"quality":"good","source_ts":1720000000000}}
```

Error response:

```json
{"id":1,"ok":false,"code":"denied_scope"}
```

The response echoes the request `id`. Ids start at 1 and increase per client.
There is no separate error message field; `code` is the complete error.

Point values use a tagged object so the WIT variant survives JSON:

| WIT case | JSON |
| --- | --- |
| `float(f64)` | `{"float": 1.5}` |
| `integer(s64)` | `{"integer": 7}` |
| `boolean(bool)` | `{"boolean": true}` |
| `text(string)` | `{"text": "ready"}` |

A sample is `{"value": <tagged value>, "quality": "good|bad|uncertain", "source_ts": <ms>}`.
`source_ts: 0` means the app did not provide one.

Language mappings: Python maps `int` to integer and `float` to float; Go maps
`int`/`int64` to integer and `float64` to float; JS has one number type, so
integral numbers encode as integer and everything else as float. Use a
non-integral float when the wire must say `float`.

## v2 additive contract
`sdk/wit/app.v2.wit` (`edgeos:app@2.0.0`) is an additive superset over the frozen
`app.v1.wit`; `sdk/abi/functions.v2.json` lists the sixteen `host-v2` functions
(`point_publish_batch`, `point_read_batch`, `point_list`, `health_report`,
`command_ack`, `command_submit`, `stream_pull`, `stream_ack`, `secret_get`,
`alarm_raise`, `alarm_clear`, `point_history_query`, `action_ack`, `kv_get`,
`kv_set`, `kv_delete`). `tools/gen_sdk.py` validates the v2 WIT
and generates v2 tables for C, Python, Go, JS, C++ and Rust alongside the frozen
v1 tables (`--check` fails on drift). SDKs expose a generic `call(fn, args)` /
`Call` / `call()` path for v2 functions plus typed v2 wrappers; C++ is the thin
header-only `sdk/cpp/edge_app_sdk.hpp` and Rust is the zero-dependency std crate
in `sdk/rust/`.

Canonical manifest v2 schema (enforced by both `edge_mgmt` and `edgeos-launcher`):

- `abi` is `1` or `2`. The product manifest validators
  (`components/edge_mgmt/src/app_manifest.c`, `edgeos-launcher`) accept `wasm`,
  `native` or `script` for ABI 2 and `wasm`/`sidecar`/`shared` for ABI 1;
  `native` and `script` are rejected on ABI 1. `script` requires
  `language: ts` or `js`, `entry` ending in `.js`, and `entry_sha256`.
  `language: ts` is accepted only with `execution_profile: script`.
- `execution_profile: "native"` requires `entry_sha256`, a 64-character hex
  SHA-256 of the package payload. `execution_profile: "script"` likewise
  requires `entry_sha256`; it is the SHA-256 of the stripped single-file JS
  product (not the TypeScript source), and both `edge_eapp_build` and
  `edge_eapp_validate` reject a manifest whose `entry_sha256` does not equal
  SHA-256(payload).
- `limits.storage_kb` (positive integer) is canonical and required for ABI 2.
  `limits.storageKb` is accepted only as the documented ABI 1 alias.
- `capabilities.egress` is either `true` (capability declared, no allowed host)
  or an object `{"reason": "...", "hosts": ["api.example.com", "api.example.com:8443"]}`.
  Entries are exact hostnames with an optional `:port` (default `443`), without
  wildcards or commas. Top-level `egress` allowlist arrays are rejected so
  capability declarations and target lists cannot be confused.
- `sdk/abi/functions.v2.json` records `not_supported` until the host-v2 handler
  lands; the generator allows a v2 function to be marked `implemented` without a
  `wasm_symbol` once the native JSON handler exists.

## TypeScript `.eapp` (script profile)

TypeScript is a packaging-time language only: the device never receives
`.ts` sources. `tools/ts_eapp_strip.py` (Python standard library only, no
Node/TypeScript dependency) removes the supported type syntax and emits one
deterministic single-file JavaScript payload:

```sh
python3 tools/ts_eapp_strip.py --output main.js examples/extension_apps/lang/ts/main.ts
```

One-command scaffold, signed package build/verify and local QuickJS simulation
(`tools/ts_eapp.py init|build|sim|all`) are documented in
`docs/ts-eapp-quickstart.md`.

Supported subset: variable/parameter/return type annotations, `interface`,
`type` aliases, `import type`, `as` assertions (including `as const`), generic
parameter lists on functions/classes/methods and generic call/new type
arguments written without whitespace (`f<T>(x)`), `readonly`/`public`/
`private`/`protected` class modifiers, optional `?` parameters/members and
non-null `!` assertions. Everything else is either preserved JavaScript or
rejected loudly with `file:line` and a non-zero exit: `enum` (including
`const enum`), `namespace`/`module` declarations, constructor parameter
properties, decorators, `declare ...` ambient declarations (including
`declare module`), bare/dynamic `import` or `export` (the output must be a
single script without module resolution; only `import type` is stripped),
`implements`, `abstract`, `satisfies`, index signatures, ambient/overload
functions without a body and `this` parameters. Template-literal
interpolations are copied verbatim, so keep type-only syntax out of `${...}`.

The manifest for a TypeScript app declares `abi: 2`,
`language: ts`, `execution_profile: script`, `entry` pointing at the stripped
`.js` artifact and `entry_sha256` equal to the SHA-256 of that exact stripped
artifact (`catalog/check_catalog.py`'s `manifest-schema` enforces the profile
fields and `ts-quickjs-run` checks the hash). No unsigned install or execution
path is opened: packaging, install, upgrade and rollback reuse the existing
Ed25519-signed `.eapp` envelope + registry + OTA state machine.

`tools/edgeos-pack build --payload FILE` accepts the wasm module, native ELF
or stripped JS (with `--wasm` kept as a legacy alias). For `script` packages
the payload must be non-empty UTF-8 text of at most 1 MiB with no NUL byte,
ELF magic or `#!` shebang; `edge_eapp_build` refuses to sign when
`entry_sha256` does not match SHA-256(payload), and `edge_eapp_validate`
re-verifies the same rule after signature verification. Install/upgrade reject
an empty script payload and store it without the executable bit; rollback
restores the previous script payload unchanged.

The embedding host is `components/data_plane/script_eapp_host` (links the
already vendored QuickJS, which `components/data_plane/stream_ring` already
uses). It is linked into `targets/app-host` (the iems product closure and the
full build include `script_eapp_host`); product main binaries do not link it
and gain zero bytes. The host exposes a Host ABI v2 subset on a global
`edgeos` object:

| JS call | WIT / wire meaning |
| --- | --- |
| `edgeos.point_resolve(name)` | `point-resolve` -> `{handle, access}` |
| `edgeos.point_read(handle)` | `point-read` -> `{value, quality, source_ts}` |
| `edgeos.point_publish(handle, value, quality?, source_ts?)` | `point-publish` |
| `edgeos.log(level, message)` | `log` |
| `edgeos.health_report(status, error_count, detail?)` | `health-report` |

In the product path the only way a script reaches QuickJS is the signed
package admission chain: `edgeos-launcher` verifies the Ed25519 package,
parses `execution_profile: script`, re-checks the payload text rules and
SHA-256 against the signed manifest, materializes the verified JS into a
sealed memfd, discards client-supplied args/env, derives the grants JSON
(`{"read":[...],"publish":[...],"log":bool}` from `capabilities.tags.read`,
`capabilities.points.publish`, `capabilities.log`), heap (`limits.heapKb`
clamped to 256..16384 KiB; 256 KiB is the empirically proven clamp floor, see
honest boundary below) and timeout (`limits.cpuMsPerSec` or 100 ms,
clamped 10..5000 ms), and execs the sandboxed `app-host` with the sealed fd.
`app-host` translates granted `edgeos` calls to the C SDK Host ABI. Script
direct-spawn without the launcher is refused (`start_via_launcher` only), so
there is no unsigned/degraded script execution path.

The host runs the top-level script once at start (one-shot semantics;
platform tick events, if the manifest sets `tick_ms`, are acknowledged by
the ABI frame loop without re-evaluating the script). Unauthorized resolve/
read/publish/log calls are rejected with `denied_scope` and counted; the host
sets a QuickJS memory limit and an interrupt deadline (runaway scripts are
stopped and the process exits nonzero after a best-effort degraded health
report), exposes no `std`/`os`/`process`/`require` surface, and installs a
deny-all module loader so imports are rejected and counted. The composition
root/fake host injects the point/log/health backend through
`script_eapp_host_ports_t`.

CI builds the host and the fake host and runs the sample
(`examples/extension_apps/lang/ts/main.ts`, a four-sample sliding-window
voltage average) in `ci/scripts/check_eapp_ci.py`; a missing compiler, Node
(used by the strip unit tests to execute stripped output) or QuickJS artifact
is a named failure, never a skip. The sample is not registered in
`catalog/seeds/index.json` (the 16-seed catalog cap is reserved for another
seed line); the CI gate invokes the `ts-quickjs-run` harness directly.

Honest boundary: script mode has not been verified on real device hardware.
It is one-shot (no re-evaluation on ticks), requires `edgeos-launcher`
(direct spawn is refused), and clamps manifest `heapKb < 256` up to 256 KiB.
The floor was measured empirically against the bundled QuickJS with the
sample script and grants: 96 KiB fails to create the JS context, 112 KiB hits
the memory limit, and 128 KiB completes the sample; the launcher and app-host
clamp to 256 KiB for headroom and the script-process test exercises the happy
path at 256 KiB.

## Non-blocking reactor APIs

Native apps that multiplex the inherited ABI fd (`fd 3`), `EDGEC_DEVICE_FDS`
(`fd 4..15`; the egress proxy and point-shm segment fds are excluded and
exported as `EDGEC_EGRESS_PROXY_FD` / `EDGEC_POINT_SHM_*_FD`), or timers
use the per-language reactor helpers instead of
blocking inside a host call:

- **C**: `edge_app_sdk_fd(sdk)` and `edge_app_sdk_poll_step(sdk, timeout_ms)`
  use an incremental non-blocking receive buffer shared with
  `edge_app_sdk_call()` / `edge_app_sdk_next_frame()`. `poll_step` dispatches
  `hello` / `app_init` / `app_on_event` / `app_stop`, sends replies/ACKs, and
  returns dispatched frames (`>0`), timeout/incomplete (`0`), or EOF/protocol
  error (`-1`). `sdk/c/edge_app_sdk_uv.c` provides optional libuv integration:
  `edge_app_uv_attach()` starts a `uv_poll_t` on the SDK fd, and
  `edge_app_uv_detach()` is idempotent and safe from event/error callbacks.
  Public headers forward-declare `uv_loop_t`; only `edge_app_sdk_uv.c` includes
  `<uv.h>`.
- **C++**: `Client::fd()` and `Client::poll_step(timeout_ms = 0)` share the
  incremental receive buffer with `call()`, dispatch events through a local
  handler copy plus ACK, and reply to `hello` / `app_init` / `app_stop`.
- **Go**: `Client.StartAsync()` starts a full-duplex reader goroutine;
  `Events() <-chan Event` (bounded) yields `app_on_event` frames as
  `{ID, Args}` (ACKed automatically), concurrent `Call()` calls are routed by
  id, and `Close()` wakes pending callers, closes `Events()`, and terminates
  the reader without goroutine leaks. Sync `New(r, w)` remains unchanged.
- **Python**: `AppSdk.fileno()` exposes the socket for `selectors`, and
  `AppSdk.poll_step(timeout=0.0)` uses `select.select` with a non-blocking
  incremental receive buffer shared with `call()`. It returns dispatched frames
  (`>0`), timeout/incomplete (`0`), or EOF/protocol error (`-1`).
- **Rust**: `Client` implements `AsRawFd`; `Client::poll_step()` performs
  non-blocking reads over a shared `rx_buf` and restores blocking mode for
  `call()`, returning `Ok(n)` dispatched+ACKed events, `Ok(0)` on
  `WouldBlock`/partial frame, or `"eof"` / `"protocol"` / `"transport"`.
- **JS**: already asynchronous on Node's libuv loop; unchanged.

## Layout

- `sdk/wit/app.v1.wit` is the frozen contract; `sdk/wit/app.v2.wit` is the additive v2 contract.
- `sdk/c/`, `sdk/cpp/`, `sdk/python/`, `sdk/go/`, `sdk/js/`, `sdk/rust/` are the six SDKs.
- `sdk/conformance/vectors.json` is the frozen v1 scenario set: input event, steps,
  expected results or error codes, and expected log lines.
- `sdk/conformance/vectors_v2.json` is the shared v2 wire scenario set replayed by all six SDKs.

## Conformance

Each runner starts a fake host, replays every vector's steps through the SDK,
and checks the request framing, the `fn` and `args` the host received, the value
or error the SDK returned, and the log lines.

All six languages plus the language/northbound .eapp samples and the
stripped TypeScript QuickJS seed run in CI (x86_64 arch gates) via one gate;
a missing toolchain fails by name:

```sh
python3 ci/scripts/check_eapp_ci.py --root . --selftest
python3 ci/scripts/check_eapp_ci.py --root .
```

Individual runners:

```sh
./build/tests/test_sdk_conformance
python3 sdk/python/test_conformance.py
(cd sdk/go && go test -count=1 ./...)
node sdk/js/test_conformance.mjs
python3 ci/scripts/check_sdk_wit.py
python3 sdk/python/test_conformance_v2.py
(cd sdk/go && go test -race -count=1 ./...)
node sdk/js/test_conformance_v2.mjs
g++ -std=c++17 -pthread -I sdk/cpp -I .local/linux-x86_64/include sdk/cpp/test_conformance_v2.cpp .local/linux-x86_64/lib/libcjson.a -o /tmp/test_sdk_conf_cpp && /tmp/test_sdk_conf_cpp
(cd sdk/rust && cargo test --offline)
```

Runners look for `sdk/conformance/vectors.json` under `""`, `"../"`, and
`"../../"` so they work from the repository root, the SDK directory, or the
build tree. They also honor `EDGEC_SOURCE_DIR` for out-of-tree runs (such as
`run_sanitizer_gate.py` from `/tmp`); the C test binary embeds the source path
at configure time.

After editing the WIT file, regenerate `sdk/c/edge_app_sdk.h` with
`python3 tools/gen_app_sdk.py --root .` (this also updates `EDGE_APP_WIT_SHA256`);
the guard fails until the committed header matches the WIT-derived bytes.
