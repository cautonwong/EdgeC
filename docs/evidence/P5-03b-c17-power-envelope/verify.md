# P5-03b c17 verify: one site power envelope

Unit goal. Make the coordinator the single owner of the site power envelope
(transformer, demand, anti-reverse reserve, PCS charge/discharge), fill it from
the nine v3 `ems_cfg.json` power keys with per-key presence, and mirror the PCS
pair into the PCS controller so a configured limit above the old 500 kW
hardcode is no longer silently capped. The v3 site config and v3 source are the
spec; the old EdgeC 630/500/5 values are stale defaults, not a choice.

Ticket. `/home/edge/migration/p5-03b-c17-power-envelope-2026-11-29.md`

Baseline `2506fcdd` (c14 SOC bounds merged). Worktree
`/tmp/iems-p5-03b-c17-power-envelope/wt`, branch
`worktree-P5-03b-c17-power-envelope`. Not pushed, not merged.
`/tmp/iems-integration/wt`, `/home/edge/EdgeC` and `/home/edge/test-platform`
untouched.

## Commits

- Red `5b12608e`: acceptance tests only. Every touched C target fails to
  compile and the converter fixture reports `UNKNOWN_KEY` for the six new keys.
- Green `832ff9f1`: typed nine-key power struct and presence in the loader and
  schema, the coordinator five-tuple getter/setter and the v3 mapping apply,
  the node startup envelope and PCS mirror, the hardware cap counter, the thin
  app wiring, and the composition-root ledger.
- Test pin `fe65c4b9`: one all-nine-present apply case and an 800 kW dispatch
  path on an 800 kW node. Production bytes are unchanged from `832ff9f1`.
- This evidence file is the fourth commit on the branch.

## v3-derived choices (evidence, not operator questions)

| Decision | v3 evidence | Choice in this slice |
| --- | --- | --- |
| Transformer-mode demand | `microgridtopology_dc.c:368` `Pmlmax*K1/100`; `microgridtopology_ac.c:2067` | `demand = transformer*K1/100` when MaxDemand is absent and Pmlmax or K1 is present |
| Max-demand demand | `microgridtopology_dc.c:382-391` `min(Pmlmax,MaxDemand) - PmlmaxDiff`, floor 0 | `demand = max(min(transformer,MaxDemand) - margin, 0)` |
| Margin 0 -> 30 | `micro_dev_model.c:5071-5072` `value == 0 ? 30 : value` | Absent or explicit-0 DemandMargin means 30 kW in max-demand mode |
| Absent PCS keys | `jsonct.c:20-40` leaves charge/discharge 0; risk note says a naive 0 would disable charge/discharge | Absent key keeps the coordinator's current value. The node startup current is the hardware rating, so the golden boots at 500/500, matching the ticket's "缺 ems 保持 630/500/5/500/500" |
| Pset sign | `micro_dev_model.c:2715,5030` `anti_reflux = Pset`; `microgridtopology_ac.c:1780` uses `fabs` for the enabled direction | `anti_reverse_kw = Pset`, positive import reserve |
| charge/discharge sign | `micro_dev_model.c:2717-2718,5032-5033` `abs()` and `-abs()` | Store positive magnitudes; the strategy applies the sign |
| MaxDemand 0 | v3 accepts it; `min(Pmlmax,0)-margin` floors at 0 | Accepted. The ticket's "present 0 推荐拒绝" was not adopted because v3 accepts it and the user made the v3 source the spec |
| K1 out of range | v3 only logs (`microgridtopology_dc.c:966-974`) | Fail closed at apply, as the ticket chooses |
| EnProtect* values | Code uses 2 (`microgridtopology_dc.c:380`); metadata says 0/1 | Schema stays `integer`, so 2 is accepted; values are stored only and gate nothing in this slice |
| PCS above hardware | v3 clamps to BESS/cabinet limits; EdgeC `max_pcs_power_kw` is the physical rating | Explicit clamp to the hardware rating plus `hardware_clamp_count`, never silent. Fail-closed rejected because the ticket's v3 note says clamp and count |
| Pmlmax unit | `jsonct.c` label is kVA; v3 consumes the number as kW | Stored as `transformer_kva`, consumed as kW; recorded deviation |
| DemandMargin in transformer mode | v3 uses a two-sided band `Pmlmax*K1/100` and `+margin` | EdgeC has one demand limit. The ticket fixes the mapping to `Pmlmax*K1/100`; margin applies only in max-demand mode |

The v3 site config (`/home/edge/iems_v3/config/ems_cfg.json`) has
`Pmlmax=1000`, `K1=100`, `Pset=5`, `SOCmax=95`, `SOCmin=5` and none of the six
new keys. The app test `test_c17_app_v3_site_config` boots it and observes
`1000/1000/5/500/500` plus SOC 5/95.

## Design placement

| Concern | Owner | Why |
| --- | --- | --- |
| Nine-key typed model and presence | `iems_ems_power_t` in `iems_pcs_settings.h`, filled by the loader | 0 is legal for every key, so only key existence distinguishes absent from explicit 0 |
| Envelope read/write and validation | `iems_coordinator_get_power_envelope` / `set_power_envelope` | The coordinator owns the site envelope; the setter is the only semantic validator for the five values |
| v3 mapping and derivation | `iems_coordinator_apply_power_envelope` in `iems_coordinator_settings.c` | This module already owns typed EMS settings to coordinator state; the coordinator stays free of config DTOs. K1/MaxDemand/DemandMargin ranges are checked here because the envelope cannot see them |
| Hardware cap | `iems_pcs_set_power_limits` + hardware fields in the PCS controller | The actuator owns its physical rating; an over-config is clamped and counted at the only place that knows the rating |
| Startup envelope and PCS mirror | `iems_node_create_in` / `iems_node_sync_pcs_envelope` | The aggregate root owns both sub-aggregates; the app should not order two domain operations by hand beyond the boot call |
| Boot call and fail-closed | `_load_startup_configs` in `iems_app.c` | Composition root decides startup policy and logging context |
| Schema keys and converter coverage | `config/schema/ems.schema.json`, `config_convert_power_src` fixture, `golden/ems_power` | The converter is schema-driven; the fixture pins the six keys byte-exact and the existing `ems` golden stays unchanged |

`iems_app.c` grew 8 lines, all irreducible wiring:

1. `char power_err[256];`
2. `if (iems_coordinator_apply_power_envelope(...,`
3. `&app->pcs_settings, power_err,`
4. `sizeof(power_err)) != 0) {`
5. `LOG_ERROR(..., "IEMS power envelope apply failed: %s; boot aborted", power_err);`
6. `return -1;`
7. `}`
8. `iems_node_sync_pcs_envelope(app->node);`

`ci/baseline/composition_root_budget.txt` records `cmd/iems/iems_app.c|601`
(593 -> 601) with the same reason. `assemble` stays under 200 lines and the SRP
guard is green.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1, nine keys and presence | `iems_ems_power_t` has each value and a `_present` flag; the loader sets presence from `cJSON_GetObjectItemCaseSensitive != NULL` |
| Rule 1, schema and key count | `IEMS_EMS_SETTINGS_SCALAR_KEYS` 30 -> 36; schema adds the six integer properties; `k_ems_keys` static assert is 36 + schema_version + tou |
| Rule 1, converter | New `config_convert_power_src` fixture and `golden/ems_power` pair; `test_power_envelope_ems_keys_convert_to_golden` checks byte exactness and schema validation; the existing `ems` golden is untouched |
| Rule 2, ems absent or no envelope key | Apply returns 0 before reading the getter |
| Rule 2, defaults and derivation | `iems_coordinator_apply_power_envelope`: presence-driven replacement, Pmlmax*K1/100, min(Pmlmax,MaxDemand)-margin floor 0, margin 0->30, Pset reserve, PCS magnitudes |
| Rule 2, PCS absent keeps current | The getter snapshot seeds the new tuple; only present PCS keys overwrite |
| Rule 2, EnProtect stored only | Values and presence live in the typed model; apply ignores them and no strategy reads them |
| Rule 3, one validator | The envelope setter checks finite, non-negative and transformer > 0. K1/MaxDemand/DemandMargin ranges are key ranges the envelope cannot see and are checked in the mapper |
| Rule 4, atomic | The setter writes after all checks; apply calls it once; a rejected key or envelope leaves the coordinator unchanged and the app refuses boot |
| Rule 5, single source | The node reads the coordinator pair and writes it to the controller; the controller clamps only above its own hardware rating and counts |
| Rule 6, pure | Apply does no IO, clock or allocation; the setter only reads its input |
| Invariant, config PCS vs hardware | Controller pair is `min(config, hardware)`, with one count per clamped direction |
| Invariant, golden 800/720/5 | App and apply tests assert 800/720/5 and the hardware-rating PCS pair |
| Observability | Getter five-tuple, apply INFO line, node PCS INFO line with hardware and clamp count, controller fields readable through `iems_node_get_pcs`, one ERROR and boot abort on rejection |

## Commands

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_pcs_settings test_iems_coordinator_settings \
  test_iems_app_observe_app test_iems_tou_demand test_iems_coordinator_strategies \
  test_iems_node test_iems_business_engines -j"$(nproc)"
cmake --build build --target app-host test_fake_app_host -j"$(nproc)"   # ctest env for test_iems_app_runtime
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R \
  'test_iems_pcs_settings|test_iems_coordinator_settings|test_iems_app_observe_app|test_iems_tou_demand|test_iems_coordinator_strategies|test_iems_node|test_iems_business_engines|test_config_convert' \
  --output-on-failure
python3 tests/test_config_convert.py
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
python3 ci/scripts/check_open_closed_plugins.py --root .
python3 ci/scripts/check_single_responsibility.py --root .
python3 ci/scripts/check_composition_root_budget.py --root .
```

Logs are under `/tmp/p5-03b-c17-verify/` and `/tmp/p5-03b-c17-guards/`. The red
build is `/tmp/p5-03b-c17-red-build.log`, the final green run is
`/tmp/p5-03b-c17-ctest-final-green.log`, per-binary output is
`/tmp/p5-03b-c17-verify/<target>.out`, and mutation logs are
`/tmp/p5-03b-c17-mutation-{a..f}*.log`.

Adjacent targets that share `iems_ems_settings_t` were also built and run:
`test_iems_strategy_priority_cfg`, `test_iems_strategy_host_cfg`,
`test_iems_soc_keep_cfg`, `test_iems_app_runtime`, `test_iems_app_teardown`,
`test_iems_app_observe`, `test_iems_app_host_ports`. All pass; the runtime test
needs the `app-host` binary built first, which is a pre-existing ctest
dependency and not a c17 change.

## Red evidence (`5b12608e`)

```
$ cmake --build build --target test_iems_pcs_settings ...
tests/test_iems_pcs_settings.c:30:1: error: static assertion failed: "ems schema has 36 retained scalar keys"
tests/test_iems_pcs_settings.c:150:27: error: 'iems_ems_settings_t' has no member named 'power'

$ cmake --build build --target test_iems_coordinator_settings ...
tests/test_iems_coordinator_settings.c:492:8: error: unknown type name 'iems_power_envelope_t'
tests/test_iems_coordinator_settings.c:524:22: error: implicit declaration of function 'iems_coordinator_set_power_envelope'

$ cmake --build build --target test_iems_app_observe_app ...
tests/test_iems_app_observe_app.c:144:56: error: unknown type name 'iems_power_envelope_t'

$ cmake --build build --target test_iems_tou_demand ...
tests/test_iems_tou_demand.c:648:5: error: unknown type name 'iems_power_envelope_t'

$ cmake --build build --target test_iems_business_engines ...
tests/test_iems_business_engines.c:138:27: error: 'iems_pcs_controller_t' has no member named 'hardware_max_charge_kw'

$ cmake --build build --target test_iems_node ...
tests/test_iems_node.c:499:34: error: unknown type name 'iems_power_envelope_t'

$ python3 tests/test_config_convert.py TestConfigConvert.test_power_envelope_ems_keys_convert_to_golden
FAIL ems_cfg.json: UNKNOWN_KEY MaxDemand
FAIL ems_cfg.json: UNKNOWN_KEY DemandMargin
FAIL ems_cfg.json: UNKNOWN_KEY chargeMaxPower
FAIL ems_cfg.json: UNKNOWN_KEY dischargeMaxPower
FAIL ems_cfg.json: UNKNOWN_KEY EnProtectTransf
FAIL ems_cfg.json: UNKNOWN_KEY EnProtectReverse
```

`test_iems_coordinator_strategies` is unaffected by the production change and
compiled red or green; it is kept in the green run as a regression target.

## Green evidence (`832ff9f1` + `fe65c4b9`)

```
$ ctest ... 8 targets ...
1/8 test_iems_business_engines .........   Passed
2/8 test_iems_tou_demand ...............   Passed
3/8 test_iems_coordinator_settings .....   Passed
4/8 test_iems_coordinator_strategies ...   Passed
5/8 test_iems_app_observe_app ..........   Passed
6/8 test_iems_node .....................   Passed
7/8 test_iems_pcs_settings .............   Passed
8/8 test_config_convert ................   Passed
100% tests passed, 0 tests failed out of 8
```

Per binary:

| Target | Tests |
| --- | --- |
| `test_iems_pcs_settings` | 16 passed |
| `test_iems_coordinator_settings` | 16 passed |
| `test_iems_tou_demand` | 23 passed |
| `test_iems_coordinator_strategies` | 37 passed |
| `test_iems_business_engines` | 4 passed |
| `test_iems_node` | 14 passed |
| `test_iems_app_observe_app` | 17 passed |
| `test_config_convert` | 24 passed |

Coordinator envelope and apply output:

```
c17 envelope 800.0/720.0/5.0/300.0/400.0 (want 800.0/720.0/5.0/300.0/400.0)
c17 envelope 800.0/720.0/5.0/630.0/630.0 (want 800.0/720.0/5.0/630.0/630.0)
c17 envelope 1000.0/1000.0/5.0/630.0/630.0 (want 1000.0/1000.0/5.0/630.0/630.0)
c17 envelope 630.0/315.0/5.0/630.0/630.0 (want 630.0/315.0/5.0/630.0/630.0)
c17 envelope 630.0/610.0/5.0/630.0/630.0 (want 630.0/610.0/5.0/630.0/630.0)
c17 envelope 800.0/780.0/5.0/630.0/630.0 (want 800.0/780.0/5.0/630.0/630.0)
c17 envelope 630.0/600.0/5.0/630.0/630.0 (want 630.0/600.0/5.0/630.0/630.0)
c17 envelope 630.0/0.0/5.0/630.0/630.0 (want 630.0/0.0/5.0/630.0/630.0)
c17 envelope 800.0/680.0/5.0/630.0/630.0 (want 800.0/680.0/5.0/630.0/630.0)
c17 envelope 630.0/500.0/5.0/300.0/630.0 (want 630.0/500.0/5.0/300.0/630.0)
c17 envelope 630.0/500.0/5.0/630.0/400.0 (want 630.0/500.0/5.0/630.0/400.0)
c17 envelope 630.0/500.0/0.0/0.0/0.0 (want 630.0/500.0/0.0/0.0/0.0)
c17 envelope 900.0/725.0/7.0/250.0/350.0 (want 900.0/725.0/7.0/250.0/350.0)
c17 apply reject Pmlmax=0
c17 apply reject K1 low=-1
c17 apply reject K1 high=101
```

Every rejection prints the unchanged `630.0/500.0/5.0/630.0/630.0`.

App boot output:

```
c17 app envelope 800.0/720.0/5.0 pcs 500.0/500.0 (controller 500.0/500.0 clamps=0)
c17 app envelope 1000.0/1000.0/5.0 pcs 500.0/500.0 (controller 500.0/500.0 clamps=0)
c17 app envelope 630.0/500.0/5.0 pcs 500.0/500.0 (controller 500.0/500.0 clamps=0)
c17 app envelope 800.0/720.0/5.0 pcs 300.0/400.0 (controller 300.0/400.0 clamps=0)
c17 app envelope 630.0/500.0/5.0 pcs 800.0/700.0 (controller 500.0/500.0 clamps=2)
c17 app envelope 630.0/500.0/5.0 pcs 0.0/0.0 (controller 0.0/0.0 clamps=0)
c17 invalid[0]: assemble NULL
c17 invalid[1]: assemble NULL
c17 invalid[2]: assemble NULL
c17 invalid[3]: assemble NULL
```

The observe host borrows `coord` in `iems_strategy_host_cfg_from_ems`
(`cfg.coord = coord`), so it cannot hold a second envelope value; no copy
exists to compare.

Node, evaluate, controller and loader output:

```
c17 evaluate discharge 1000 -> 400.0 (want 400)
c17 evaluate charge -1000 -> -300.0 (want -300)
c17 node clamps 700/600 -> 500.0/500.0 count=2
c17 node hardware 800 allows 800/700 with no clamp
c17 node dispatch 800 -> actual 800.0 pcs 800.0
c17 pcs limits 300/100 -> 250.0/100.0 clamps=1
c17 presence bare: Pmlmax=0/0 K1=0/0 Pset=0/0 MaxDemand=0/0 DemandMargin=0/0 charge=0/0 discharge=0/0 transf=0/0 reverse=0/0
c17 presence explicit zeros: all nine flags true
c17 presence values: 1000/100/5/700/30/300/400/2/1
```

The app boot logs one line each:

```
IEMS power envelope: transformer=800.0 demand=720.0 anti_reverse=5.0 pcs=500.0/500.0
IEMS PCS envelope: charge=500.0 discharge=500.0 hardware=500.0/500.0 clamps=0
```

## A1-A5 independent hand calculations

| Case | Input | Derivation | Expected | Observed |
| --- | --- | --- | --- | --- |
| Golden apply | Pmlmax 800, K1 90, Pset 5; current 630/500/5/630/630 | transformer 800; demand 800*90/100 = 720; anti 5; PCS absent keep 630/630 | 800/720/5/630/630 | 800/720/5/630/630 |
| Pmlmax only | 1000; K1 absent | K1 default 100; demand 1000*100/100 = 1000 | 1000/1000/5/630/630 | 1000/1000/5/630/630 |
| K1 only | 50; transformer current 630 | demand 630*50/100 = 315 | 630/315/5/630/630 | 630/315/5/630/630 |
| MaxDemand below transformer | MaxDemand 700, margin 20 | min(630,700) = 630; 630-20 = 610 | 630/610/5/630/630 | 630/610/5/630/630 |
| MaxDemand above Pmlmax | Pmlmax 800, MaxDemand 900, margin 20 | min(800,900) = 800; 800-20 = 780 | 800/780/5/630/630 | 800/780/5/630/630 |
| Margin 0 | MaxDemand 700, margin 0 | v3 runtime default 30; 630-30 = 600 | 630/600/5/630/630 | 630/600/5/630/630 |
| MaxDemand 0 | MaxDemand 0 | min(630,0) = 0; 0-30 floors at 0 | 630/0/5/630/630 | 630/0/5/630/630 |
| MaxDemand wins over K1 | Pmlmax 800, K1 90, MaxDemand 700, margin 20 | 700 enters max-demand branch; min(800,700)-20 = 680 | 800/680/5/630/630 | 800/680/5/630/630 |
| PCS directions | charge 300 only; discharge 400 only | present direction replaces, the other keeps 630 | 300/630 then 630/400 | same |
| All nine | 900/80/7/750/25/250/350/2/1 | min(900,750)-25 = 725; anti 7; PCS 250/350 | 900/725/7/250/350 | same |
| Evaluate PCS independent | envelope 630/1000/5/300/400; TOU +-1000 | discharge 1000 clamps to +400; charge -1000 clamps to -300 | +400 / -300 | +400 / -300 |
| Hardware 500 clamp | envelope 700/600/7/700/600; hardware 500 | both PCS directions above 500 -> 500/500, two counts | controller 500/500, count 2 | same |
| Hardware 800 | envelope 800/720/5/800/800; hardware 800 | no direction exceeds 800; dispatch 800 stays 800 | controller 800/800, count 0, actual 800 | same |

The A5 golden values are independent of the implementation: v3 site value
1000/100/5 is in `/home/edge/iems_v3/config/ems_cfg.json`, and
`800*90/100` is the v3 transformer-mode equation at
`microgridtopology_dc.c:368`.

## Mutation table

Each mutation was applied on top of green `832ff9f1` (or `fe65c4b9` for the two
test additions, which do not change production bytes), built, run, and restored
with `git checkout --`. The restored targets are in the final green run above.

| ID | Mutation | Expected red | Observed red | Restored |
| --- | --- | --- | --- | --- |
| a | Loader forces all nine presence flags true, so an absent key writes 0 | A1 presence and A3 absent-key behavior | `test_power_key_presence` fails at the bare-schema and explicit-zero checks; the app suite fails 11 tests, starting with the c14 absent-key and c17 golden/absent boots (transformer 0 is rejected) | green |
| b | `evaluate` uses the transformer for both PCS limits again | A2/A5 single envelope | `test_coordinator_pcs_envelope` fails, charge -1000 returns -630 instead of -300 | green |
| c | App skips `iems_node_sync_pcs_envelope` | A5 PCS mirror | `test_c17_app_configured_pcs_limits`, `test_c17_app_above_hardware_clamps`, `test_c17_app_explicit_zero_pcs` fail; controller stays at 500 | green |
| d | Transformer-mode demand drops K1 (`demand = transformer`) | A4 v3 default | `test_apply_power_envelope_golden` fails on 800 != 720; the app golden test also fails | green |
| e | Apply ignores the setter result and always returns 0 | A3 atomic failure | `test_apply_power_envelope_rejects_invalid` and `test_c17_app_invalid_power_refuses_boot` fail; a refused envelope reports success | green |
| f | Hardware clamp drops the counter increments | A5 no-silent-cap count | `test_iems_pcs_power_limits` and `test_c17_app_above_hardware_clamps` fail; `test_iems_node_power_envelope` fails on count 0 != 2 | green |

Mutation f's first combined run hit the known `/dev/shm` exhaustion on the node
test; after removing this session's leftover test segments the node row above
was rerun cleanly. The test scratch is 8.6 MB per booting app test and collides
across parallel runs, so the battery must run serially.

## Guard results

| Guard | rc |
| --- | --- |
| check_no_dynamic_memory | 0 |
| check_stack_usage | 0 |
| check_alloc_null | 0 |
| check_component_boundary | 0 |
| check_plane_isolation | 0 |
| check_open_closed_plugins | 0 |
| check_single_responsibility | 0 |
| check_composition_root_budget | 0 |

## Residuals

1. `iems_app.c` still boots the node with `max_pcs_power_kw = 500` and
   `transformer/demand = 630/500` as startup defaults (`iems_app.c:403-410`).
   They are the hardware rating and the no-config fallback that the ticket's
   "缺 ems 保持 630/500/5/500/500" pins; the loaded ems keys override the
   transformer, demand, anti-reverse and PCS directions. There is no config key
   for the hardware rating, so the A5 800 kW case is exercised at the node level
   with an 800 kW node config.
2. `EnProtectTransf`/`EnProtectReverse` are stored only. They gate no strategy
   and no anti-reverse mode 2 exists in EdgeC; both are explicit non-goals.
3. The node dispatch path still reports `out_actual_kw` before the PCS
   controller's final clamp when an external caller targets above the
   configured PCS direction. Coordinator `evaluate` targets are already bounded
   by the same envelope, so the controller clamp is the physical backstop. This
   is not changed here.
4. The second SOC source (`98`/`5` in `iems_node.c:315-318`) remains; the ticket
   keeps it out of scope.
5. "One setter call per apply" is by construction (one call site in the apply
   function); there is no mock counter. The atomicity and failure behavior are
   proven by the getter snapshots and mutation e.
6. Only the focused targets, the adjacent `iems_ems_settings_t` consumers, the
   eight guards and the six mutations were run. Full ctest, architecture gates,
   fanalyzer and ASAN are the main thread's post-merge battery, per the ticket.
7. Test scratch shared-memory files from failed app tests must be removed
   between parallel runs. This session removed only its own
   `/dev/shm/edgeos_shadow_IEMS_*` segments; no other worktree or test platform
   was touched.
