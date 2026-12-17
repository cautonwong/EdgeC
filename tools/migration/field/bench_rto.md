# bench_rto.py

Stubbed RTO drill for the G5 old/shadow/new controller
(`tools/migration/switch/run_switch.py`).

It stages a copy of the capability manifest in `/tmp`, marks missing evidence
as `bench-synthetic-stub`, injects synthetic zero-diff parity results, then runs:

1. `switch --to shadow`
2. `switch --to new`
3. `gate`
4. `kill` (rollback)
5. `verify` (audit hash chain)

Each step records UTC start/complete, `controller_s`, `stub_s`, `rto_s`, exit
code, stdout/stderr tails and parsed gate/verify results. The generated
`launch.json` is read back and checked for the expected mode.

## Stub semantics

The service-apply step is a stub: it asserts the launch mode and sleeps
`--stub-ms`. No process is started or stopped. The report says so explicitly
(`claim`, `measured`, `stub_ms`). This is **not field RTO**; replace the stub
with the site's measured service reload/restart to get a field number.

## Commands

```sh
python3 bench_rto.py --stub-ms 2000 --out /tmp/rto-run
python3 bench_rto.py --selftest
```

Output: `/tmp/rto-run/rto-report.json` (schema `iems-rto-report/v1`), the staged
manifest, launch config and audit chain in the same directory. Exit `0` only if
all five steps and the gate pass.

## Selftest

Runs the controller's own `selftest`, a full stub drill (five steps, gate PASS,
audit chain OK, rollback back to all-old), a bad-schema manifest that must fail,
and a missing manifest that must raise. All work stays in `/tmp`.
