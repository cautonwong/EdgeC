# P5-03b c12 tag catalog guard verify

Unit goal: turn the IEMS tag catalog contract into a ctest. The hand-written
`iems_get_tag_metadata()` table and the point-model name table must describe
the same tag set, with unique ids/names, dense 0..15 unique, and dense NONE
only for HEALTH. A future sample point that updates one table and not the
other must fail in CI instead of silently reusing a DataHub slot through the
`idx = tag_id` fallback. Test-only slice: no production table, lookup API,
app, schema, or loader change.

Baseline `integration-night-2026-11-27` tip `01a2c7b5`. Worktree
`/tmp/iems-p5-03b-c12-tag-catalog-guard/wt`, branch
`worktree-P5-03b-c12-tag-catalog-guard`. Not pushed, not merged,
`/home/edge/EdgeC` and `/home/edge/test-platform` untouched.

## Commits

- Red `fbd57b2844510a0412c6e85caf135d6fdcf859ad`: the test file with all
  A1-A12 cases and a checker that returns `TAG_CATALOG_OK` unconditionally;
  CMake registration. The build is green, A1 (real catalog) and A12 (legacy
  no-slot) pass, and the 11 synthetic violation cases fail. That is the
  non-vacuity proof the ticket asked for.
- Green `a9b917e870fca4fe3f36c3ce3e2c6777272a9074`: the checker implements
  the fixed rule order; all 13 cases pass.
- Evidence: this file.

## Changed files

- `tests/test_iems_tag_catalog.c` (new, 356 lines): `tag_catalog_error_t`,
  pure `tag_catalog_check()`, one real-catalog test, 12 synthetic tests.
- `tests/CMakeLists.txt` (+4): `add_edge_test(test_iems_tag_catalog ...)` and
  `target_link_libraries(... PRIVATE iems_points)`, the same linkage as
  `test_iems_point_model`.

No production file is touched.

## Data shape

The checker reads only its arguments and returns the first violation in the
order the ticket fixes:

1. Per metadata row: id non-zero, name/category/type non-empty, poll
   non-zero, id unique, name unique.
2. Per point row: name non-empty. `tag_id == IEMS_POINT_TAG_NONE` requires
   dense NONE and skips the rest. A mapped row requires a unique tag, an
   existing metadata row, dense 0..15 or NONE, a non-repeated dense, and the
   category/dense pair: dense NONE means HEALTH, dense non-NONE means
   non-HEALTH.
3. Per metadata row: exactly one point row carries its tag.

The two tables need not share name text. HEALTH rows are UA names
(`EMS.EMSPower`) in the point model and short names (`EMS_POWER`) in metadata.

## Commands and raw output

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_tag_catalog -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_tag_catalog' --output-on-failure
```

Configure rc 0 (`/tmp/p5-03b-c12-tag-catalog-guard-verify/configure.log`).
Red build rc 0 (`red-build.log`), red ctest rc 8 (`red-ctest.log`):

```
19 metadata / 14 mapped / 5 health / 8 unmapped legacy
tag catalog dup metadata id 1001: want DUP_ID, got OK (repeat OK)
tag catalog dup point tag 1001: want DUP_ID, got OK (repeat OK)
tag catalog dup metadata name GRID_POWER: want DUP_NAME, got OK (repeat OK)
tag catalog metadata id 0: want BAD_META, got OK (repeat OK)
tag catalog metadata tag 1999 has no point: want MISSING_POINT, got OK (repeat OK)
tag catalog point tag 1999 has no metadata: want MISSING_META, got OK (repeat OK)
tag catalog mapped dense 16: want BAD_DENSE, got OK (repeat OK)
tag catalog two tags at dense 2: want DUP_DENSE, got OK (repeat OK)
tag catalog HEALTH tag 9001 at dense 4: want HEALTH_DENSE, got OK (repeat OK)
tag catalog AC tag 1001 dense NONE: want NONHEALTH_NONE, got OK (repeat OK)
tag catalog legacy name with dense 3: want TAG_NONE_DENSE, got OK (repeat OK)
[  PASSED  ] 2 test(s).
 11 FAILED TEST(S)
```

Green build rc 0 (`green-build.log`), green ctest rc 0 (`green-ctest.log`,
`final-ctest.log`), binary rc 0 (`green-binary.log`):

```
[==========] tests: Running 13 test(s).
[ RUN      ] test_real_catalog
19 metadata / 14 mapped / 5 health / 8 unmapped legacy
[       OK ] test_real_catalog
...
[==========] tests: 13 test(s) run.
[  PASSED  ] 13 test(s).
```

## A1 real catalog

`iems_get_tag_metadata()` returns 19 rows; `g_iems_point_names` has 27 rows:
14 dense-mapped (0..13), 5 HEALTH with dense NONE, 8 tag NONE legacy names.
The checker returns `TAG_CATALOG_OK` for the real tables, and the test asserts
the 19/14/5/8 split independently of the checker. The 19 metadata tags match
the 19 mapped point tags one to one; tag NONE and dense NONE are the only
allowed sentinels.

## A2-A12 evidence

Each synthetic table carries one fault only, so the expected code is the
first violation under the fixed order. "Red" is the same case at `fbd57b28`
against the constant-OK checker; "green" is at `a9b917e8`.

| Case | Fault in the synthetic table | Expected | Red evidence | Green |
| --- | --- | --- | --- | --- |
| A2 | two metadata rows id 1001 | DUP_ID | `want DUP_ID, got OK` | `test_dup_metadata_id` OK |
| A2b | two point rows tag 1001 | DUP_ID | `want DUP_ID, got OK` | `test_dup_point_tag` OK |
| A3 | two metadata names GRID_POWER | DUP_NAME | `want DUP_NAME, got OK` | `test_dup_metadata_name` OK |
| A4 | metadata id 0, name "", category NULL, poll 0; point name "" | BAD_META | `want BAD_META, got OK` each | `test_bad_metadata` OK |
| A5 | metadata 1999 with no point row | MISSING_POINT | `want MISSING_POINT, got OK` | `test_metadata_tag_missing_from_points` OK |
| A6 | point tag 1999 with no metadata row | MISSING_META | `want MISSING_META, got OK` | `test_point_tag_missing_from_metadata` OK |
| A7 | mapped dense 16 | BAD_DENSE | `want BAD_DENSE, got OK` | `test_bad_dense` OK |
| A8 | tags 1001/1002 both dense 2 | DUP_DENSE | `want DUP_DENSE, got OK` | `test_dup_dense` OK |
| A9 | HEALTH tag 9001 at dense 4 | HEALTH_DENSE | `want HEALTH_DENSE, got OK` | `test_health_dense` OK |
| A10 | AC tag 1001 at dense NONE | NONHEALTH_NONE | `want NONHEALTH_NONE, got OK` | `test_nonhealth_none` OK |
| A11 | tag NONE legacy row at dense 3 | TAG_NONE_DENSE | `want TAG_NONE_DENSE, got OK` | `test_tag_none_dense` OK |
| A12 | tag NONE legacy row, dense NONE | OK | `want OK, got OK` (passes on the stub, as designed) | `test_tag_none_legacy_ok` OK |

A2b and the point-name subcase of A4 are additions beyond the ticket's A-list.
The rules require a non-empty point name and unique mapped tags, but the enum
has no dedicated code for either; the checker uses BAD_META for a malformed
point row and DUP_ID for a repeated mapped tag. Without those two cases the
branches would have no direct test.

## A13 mutations

Each mutation is applied to the green `tests/test_iems_tag_catalog.c`, the
target is rebuilt, the binary is run, then the file is restored from git and
rebuilt green. Logs are
`/tmp/p5-03b-c12-tag-catalog-guard-verify/mutation-<id>.log`.

| Id | Mutation | Result | Failing case |
| --- | --- | --- | --- |
| a | `hits != 1` return replaced by `(void)hits` | rc 1, 1/13 failed | A5 `test_metadata_tag_missing_from_points` |
| b | dense-repeat loop removed | rc 1, 1/13 failed | A8 `test_dup_dense` |
| c | NONHEALTH_NONE branch removed, HEALTH_DENSE kept | rc 1, 1/13 failed | A10 `test_nonhealth_none` |
| d | real-catalog call expression deleted | build rc 1, `expected expression before ';'` | A1 cannot compile without the call |
| d-alt | call result replaced by constant OK | rc 0, 13/13 passed (survivor) | none |
| d-real | real metadata argument truncated to 18 of 19 rows | rc 1, 1/13 failed, `real tag catalog: MISSING_META` | A1 `test_real_catalog` |

`mutation-restore.log`: build rc 0, run rc 0, 13/13.

Mutation d needs a caveat. Deleting the call statement leaves the result
variable used by the assertion, so the translation unit no longer compiles;
that is the kill. A substitution that keeps a constant OK in place of the
call (d-alt) survives, because no positive assertion can fail after its own
call is removed. The meaningful check that A1 is wired to the real tables is
d-real: shrinking the real metadata input makes A1 fail with MISSING_META.
The same limitation applies to any "delete the passing assertion" mutant, so
the synthetic A2-A12 cases, not A1's OK assertion, are what pin the checker
logic.

## Guard results

All six ticket guards rc 0 on the green tree
(`/tmp/p5-03b-c12-tag-catalog-guard-verify/guard-<name>.log`):

| Guard | rc | Last line |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

## Residual risks

- Protocol table and poll-route consistency is still unchecked. The
  `s_modbus_points`/`s_iec104_points`/CAN/DLT645 tables and the poll routes
  have no public accessors, so this slice cannot tie them to metadata without
  production changes. A future slice needs accessors first; this file does
  not fake that coverage.
- The guard checks cross-table coverage, metadata id/name uniqueness, mapped
  tag uniqueness, dense range/uniqueness, and the HEALTH-only dense NONE
  rule. It deliberately does not require the two tables to share name text,
  because HEALTH rows are UA names in one table and short names in the other.
- Point-name uniqueness stays in `tests/test_iems_point_model.c`; the new
  guard checks metadata-name uniqueness only. Adding point-name uniqueness
  here would duplicate that test without a new error code.
- The counts 19/14/5/8 are deliberate constants. A new sample point must
  update both tables and this count block, which is the intended failure
  mode: the same commit that adds a tag also records the new totals.
- The enum gap for malformed point rows and duplicate mapped tags is
  resolved with BAD_META and DUP_ID. If a later slice adds dedicated codes,
  this test should switch to them.
