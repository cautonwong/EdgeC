# IEMS-R1 trace v2 parity report (W2-03)

Status: `Tested (synthetic)` — real v3 SOC-keep translation units compiled for
x86_64 against a symbol-only shim; no real site data. Not `Verified`
(ENDSTATE §4/§6). Authority: ADR-0018 (spec is the expected-value source; v3 is
a comparator; intentional differences are registered in `V3-DIVERGENCES.md`).

## Trace v2 format

`tools/migration/parity/samples/iems_r1_trace_v2/`

| File | Meaning |
|---|---|
| `input.jsonl` | one JSON object per SOC-keep tick: `v=2`, `t_ms`, `soc`, `enable`, `active_soc`, `margin`, `charge`, `max_charge`, `strategy_type`; unique, ascending `t_ms` |
| `expected.jsonl` | spec-derived decision per input tick: `v=2`, `t_ms`, `active` (1 = charging/keep active) |
| `noise.json` | comparison noise: `ignore_fields` (none here) and per-field numeric `tolerance` (none here) |
| `explained-divergences.json` | registry of intentional v3 differences; every entry cites a `V3-DIVERGENCES.md` ID |

The expected file was derived by hand from the documented state machine
(`domain/iems_ess/include/iems_soc_keep.h`): enter delay 3000 ms below
`active_soc`, exit delay 3000 ms above `active_soc + margin`, DISABLED or
UNSUPPORTED resets immediately. It was not reverse-derived from either target.

## Targets

- `iems-v3-soc`: `tools/migration/parity/iems_v3_target/strategy_sockeep_v3.c`
  (verbatim v3, sha256 `3dea6ee61450b2790e12601f4640d4658e097437b9eec6476fbb68d0e60f568a`)
  and `function_v3.c` (sha256 `d65250544d513d9409d48b7a6ff9ac8ab46dd6902c2400ededf783dc56d77221`),
  compiled natively with `--gc-sections`; the unused v3 `Handler` section is
  dropped. The full v3 product is not buildable here (D4).
- `iems-soc-keep`: EdgeC `domain/iems_ess/src/iems_soc_keep.c` with the v3
  threshold resolver, isolating the state machine from the product's
  policy-derived thresholds (D2).

Build and replay (exact commands):

```sh
tools/migration/parity/build_targets.sh
python3 tools/migration/parity/run_parity.py replay-v2 \
  --trace-v2 tools/migration/parity/samples/iems_r1_trace_v2 \
  --target iems-soc-keep --report /tmp/parity-edgec.json
python3 tools/migration/parity/run_parity.py replay-v2 \
  --trace-v2 tools/migration/parity/samples/iems_r1_trace_v2 \
  --target iems-v3-soc \
  --explained tools/migration/parity/samples/iems_r1_trace_v2/explained-divergences.json \
  --report /tmp/parity-v3.json
```

## Result

| Target | Records | Divergences | Explained | Unexplained | Exit |
|---|---:|---:|---:|---:|---:|
| `iems-soc-keep` (EdgeC) | 18 | 0 | 0 | **0** | 0 |
| `iems-v3-soc` (real v3 TUs) | 18 | 2 | 2 | **0** | 0 |

The two v3 divergences are both D1 (disabled/unsupported resets immediately in
EdgeC, while v3 holds its previous output for the generic 3000 ms delay-off):

- `t_ms=17000`, field `active`: expected 0, v3 observed 1.
- `t_ms=26000`, field `active`: expected 0, v3 observed 1.

No unexplained divergence remains on the R1 site profile trace.

## Coverage honesty

- This trace covers only the SOC-keep state machine. The R1 profile's other
  capabilities are covered by their own C tests (see `R1-SCOPE.md`).
- The MQTT northbound mapping still has the pre-existing Python replica
  (`iems-mqtt`) because the full v3 MQTT stack needs the missing LVT SDK;
  that residual is unchanged by W2-03 and is not counted as parity evidence
  here.
- `Verified` for parity requires the real v3 binary + real site trace on the
  bench; that remains `BLOCKED`.
