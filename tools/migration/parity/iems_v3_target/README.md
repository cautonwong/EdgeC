# iems_v3 SOC-keep x64 target

The complete iems_v3 product cannot be built on x86_64 in this environment
(LVT staging SDK and mqtt_session/lvt_list/dy_utils/open62541 headers are
missing; see `/home/edge/migration/p0-04a-testplatform-oracle-feasibility-2026-11-24.md`).
This target compiles the real v3 SOC-keep translation units natively:

| File | Provenance | SHA256 |
|---|---|---|
| `strategy_sockeep_v3.c` | verbatim `/home/edge/iems_v3/src/ems/strategy/strategy_sockeep.c` | `3dea6ee61450b2790e12601f4640d4658e097437b9eec6476fbb68d0e60f568a` |
| `function_v3.c` | verbatim `/home/edge/iems_v3/src/ems/strategy/base/function.c` | `d65250544d513d9409d48b7a6ff9ac8ab46dd6902c2400ededf783dc56d77221` |
| `v3compat/function.h` | verbatim v3 `base/function.h` | (header, type declarations only) |
| `v3compat/strategy_sockeep.h` | shim: declares only the symbols the vendored TUs reference | n/a |

`iems_v3_sockeep_harness.c` supplies the globals, `get_time_stamp_ms` (driven
by the trace) and stubs for the unused `Handler` symbols. Build with
`../build_targets.sh`; the harness links with `--gc-sections`, which drops the
unused `Strategy_SocKeep_Handler` section.

Label: `Tested (synthetic)`; not `Verified` (ENDSTATE §4/§6).
