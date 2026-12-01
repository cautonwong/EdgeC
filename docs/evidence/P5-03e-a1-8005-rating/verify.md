# P5-03e-A1 验证证据：8005 合同、PCS 额定与符号

分支 `worktree-P5-03e-A1`，worktree `/home/power/worktrees/a1-8005-rating`。
规格见同目录 `spec.md`（五栏，权威）。本文件的期望值来自规格与 v3 源码，不是实现输出。

最终状态：main `dac261ca` 已合入（merge commit `ce562693`）；merge 后 focused 15/15 绿。

## 1. 独立预期（不从实现反推）

| 事实 | 来源 |
| --- | --- |
| `cab_power=100` kW/柜 | `/home/edge/iems_v3/config/ems_cfg.json:12` |
| 5 柜 | `/home/edge/iems_v3/config/dev_group_cfg.json` 共 5 个 `"group"` 项（Cabinet1..5） |
| 站点额定 = 单柜 × 柜数 | `/home/edge/iems_v3/src/ems/strategy/strategy_basic.c:87-103`（`single_cab_max_power * valid_cab_num`） |
| `Pmlmax=1000` 是变压器容量，不是 PCS 额定 | spec 非目标/业务规则；8005 量程不放宽 |
| 8005 量程 -500/500 kW | `cmd/iems/iems_driver_adapter.c:568`（`{ .id = 8005, ... .min = -500, .max = 500 }`） |
| v3 符号正充负放 | `PcsActivePower` 注释 `/home/edge/iems_v3/src/ems/jsonct.h:244`；`BATT_CHADIS_POWER_LIMIT` 注释 `/home/edge/iems_v3/src/ems/deviceLayer.c:561` |
| EdgeC 内部符号正放负充 | `cmd/iems/iems_node.h` 中 `iems_pcs_command_t.p_kw` 注释；spec R7 |

由规格推导的期望值：

- 站点额定 `100 × 5 = 500 kW`；测试 fixture `80 × 5 = 400`；`120 × 5 = 600`。
- 500 kW 节点收到 600 kW 命令：8005 ingress 夹到 500，execution 与 shadow 都是 500，`hardware_clamp_count` +1。
- 500 kW 节点收到 400 kW：execution 与 shadow 都是 400，计数不变。
- 符号 +120 kW 与 -80 kW：sink、execution、shadow、PCS `current_active_kw` 同号，不反转。
- 800 kW 配置节点：boot 夹到 8005 max 500，计数 +1，不拒绝启动。

## 2. 红证据（WIP tip `a190f1a7`，测试冻结）

构建（focused targets）：

```
$ cmake --build /tmp/edgec-build/a1-8005-rating -j2 --target \
    test_iems_node test_iems_pcs_sink test_iems_pcs_settings test_iems_app_observe_app
build_rc=1
tests/test_iems_pcs_settings.c:30:1: error: static assertion failed: "ems schema has 42 retained scalar keys"
tests/test_iems_pcs_settings.c:192:27: error: 'iems_ems_settings_t' has no member named 'PcsRatingKw'
tests/test_iems_pcs_settings.c:193:24: error: implicit declaration of function 'iems_pcs_settings_rating_kw'
```

运行：

```
$ ctest --test-dir /tmp/edgec-build/a1-8005-rating -R '^(test_iems_node|test_iems_pcs_sink|test_iems_app_observe_app|test_config_convert)$' --output-on-failure
ctest_rc=8
0% tests passed, 4 tests failed out of 4
```

| 测试 | 红输出 |
| --- | --- |
| test_iems_node | 16 run，14 passed，2 failed：`test_iems_node_power_envelope_800kw`（800.000 != 500.000）、`test_iems_node_rating_above_8005_max_clamped`（800.000 != 500.000） |
| test_iems_pcs_sink | 15 run，13 passed，2 failed：`test_a3_tag_and_direction_clamps`、`test_a3_tag_contract_beats_rating`（ingress 夹未计数） |
| test_iems_app_observe_app | 19 run，11 passed，8 failed；首败 `test_c17_app_golden_envelope`（500 != 400），app 单例未释放导致后续级联 |
| test_config_convert | 26 run，1 failed：`test_pcs_rating_derived_from_cab_power_and_cabinets`（无 `PcsRatingKw`） |

原始日志：`/home/power/worktrees/logs/a1-8005-rating-red-focused-build.log`、
`/home/power/worktrees/logs/a1-8005-rating-red-ctest.log`。

## 3. 实现（设计约束）

- 单一来源：转换器从 v3 `cab_power × dev_group` 柜数派生 `PcsRatingKw`（`tools/migration/convert_config.py`），
  typed loader 唯一解析（`cmd/iems/iems_pcs_settings.c`，present 且 ≤0 拒载），组合根在创建 node 前读取一次并传入
  `iems_node_config_t.max_pcs_power_kw`（`cmd/iems/iems_app.c`）。app/node 不再各自硬编码 500。
- 单一 owner：node 在创建时解析额定；仅 `max_pcs_power_kw<=0` 时取唯一默认 500，并打印来源。
- boot invariant：额定 > 8005 metadata max 时显式夹到 max、WARN、`hardware_clamp_count`+1，不拒绝启动。
- 显式计数：8005 ingress 夹（`_iems_node_clamp_pcs_tag`）与 dispatch 额定夹都计数，不静默。
- 符号：内部 sink/dispatch/execution/shadow 同号不反转；本切片没有 v3 8005 暴露点，反转规则只写在文档与 spec。
- 8005 仍只有 `iems_node_apply_pcs_command` 一个 execution sink 与 `_iems_node_publish_pcs_control` 一个 shadow 发布点。

## 4. 绿证据（merge `dac261ca` 后）

```
$ cmake --build /tmp/edgec-build/a1-8005-rating -j2 --target <14 focused targets>
build_rc=0   # merged-build; 0 FAILED 行
$ cmake --build /tmp/edgec-build/a1-8005-rating -j2 --target <14 focused targets>   # final tree
build_rc=0
$ ctest --test-dir /tmp/edgec-build/a1-8005-rating -R '^(test_iems_node|test_iems_pcs_sink|test_iems_pcs_settings|test_iems_app_observe_app|test_iems_tag_catalog|test_iems_protocol_routes|test_iems_app_host_ports|test_iems_cli_write|test_iems_execution_port|test_iems_shadow_gate|test_iems_strategy_exec_io|test_iems_app_observe|test_mpc_dispatcher|test_iems_full_stack|test_config_convert)$' --output-on-failure
final_ctest_rc=0
100% tests passed, 0 tests failed out of 15
```

按测试二进制的用例数（merge 后直接运行）：`test_iems_node` 18/18、`test_iems_pcs_sink` 16/16、
`test_iems_pcs_settings` 17/17、`test_iems_app_observe_app` 19/19、`test_config_convert` 26/26。

原始日志：`/home/power/worktrees/logs/a1-8005-rating-merged-build.log`、
`/home/power/worktrees/logs/a1-8005-rating-final-build.log`、
`/home/power/worktrees/logs/a1-8005-rating-final-ctest.log`。

## 5. 合并检查

- `git merge dac261ca` 干净（`git merge-tree` 预演无冲突），merge commit `ce562693`。
- D2 语义保留：merge 后 `iems_node_dispatch_power` 同时包含 coordinator SOC bounds 读失败 fail-closed
  （`:396-408`）与 A1 额定夹计数（`:414` 起）。
- 文档行号漂移：本切片在 `iems_node.c`/`iems_app.c` 的插入使 `docs/architecture/*.md` 的 `path:line`
  引用漂移；按内容映射重定向 21 处引用，`check_doc_references.py` 与 `check_doc_ref_content.py` 均 rc=0，
  内容基线仅发生行号重命名（哈希不变，21 进 21 出）。
- main 先合 A1（`31121b34`），因 `run_guard_selftest` 的 SRP 门红而 revert（`cef92062`）：
  `iems_app_assemble` 达 202 行（limit 200）。在 `cef92062` 上重放 A1（`972dfa86`），把额定加载抽成
  static helper `_assemble_load_pcs_settings`（`iems_app.c:392`），行为不变，
  `check_single_responsibility.py` rc=0。重放后 focused 15/15 rc=0
  （`/home/power/worktrees/logs/a1-8005-rating-reapply-ctest.log`）。
- main 第二次合并 `8820a6c4` 后（`156422d3`），composition budget 红（`iems_app.c` 620→626）且 doc content
  6 处失配，revert 为 `33a3ec77`。在 `33a3ec77` 上重放 A1（`b5ea4cd5`）：把 `_assemble_load_pcs_settings`
  移出组合根，改在 `iems_pcs_settings.c` 提供 `iems_pcs_settings_load_dir_logged`，`iems_app.c` 落到 613
  （ledger 620）；doc 引用按真实行重定向（`00-debt-register` 390-587、`02-build-and-composition` 446-585、
  `06-product-domains` 390-587、`10-external-review-adoption` 512），
  `check_doc_ref_content.py --update-baseline` 重生成到 464 refs。预检：SRP/budget/doc refs/content/warnings
  rc=0，focused 15/15 rc=0（`/home/power/worktrees/logs/a1-8005-rating-final2-precheck.log`、
  `final2-ctest4.log`、`final2-warnings.log`）。

## 6. 变异表（每条先红，`git checkout -- <file>` 恢复后重建再绿）

| # | 变异位置 | 变异 | 红 rc 与失败用例 | 恢复后绿 |
| --- | --- | --- | --- | --- |
| M1 | `tools/migration/convert_config.py` | `derive_pcs_rating` 返回 `None` | `test_config_convert` rc=1，2 failures：golden 缺 `PcsRatingKw` + rating fixture 不匹配 | rc=0, OK (26 tests) |
| M2 | `cmd/iems/iems_app.c` | 额定改回 app 字面量 `500.0` | `test_iems_app_observe_app` rc=8，8 failed，含 `test_a1_app_rating_from_config`（期望 420 得 500） | rc=0, 19/19 |
| M3 | `cmd/iems/iems_node.c` | `rating_clamped=false`，删 boot invariant | `test_iems_node` rc=2，2 failed：`test_iems_node_power_envelope_800kw`、`test_iems_node_rating_above_8005_max_clamped` | rc=0, 18/18 |
| M4 | `cmd/iems/iems_node.c` | 删 8005 ingress 的 `hardware_clamp_count++` | `test_iems_pcs_sink` rc=2，2 failed：`test_a3_tag_and_direction_clamps`、`test_a3_tag_contract_beats_rating` | rc=0, 16/16 |
| M5 | `cmd/iems/iems_node.c` | execution 写口 `actual_kw` 取反 | `test_iems_pcs_sink` rc=11，11 failed，含 `test_a3_sign_contract_both_directions` | rc=0, 16/16 |

原始日志：`/home/power/worktrees/logs/a1-8005-rating-mut{1..5}-red.log`、
`/home/power/worktrees/logs/a1-8005-rating-mut{1..5}-green.log`、
`/home/power/worktrees/logs/a1-8005-rating-mut{2..5}-restore-build.log`。

### 6.1 Guardian 登记

5 条已按现有 7 列格式登记到 `ci/mutation_guards.tsv`：`IEMS-A1-convert-rating-derive`、
`IEMS-A1-app-rating-literal`、`IEMS-A1-boot-rating-clamp`、`IEMS-A1-ingress-clamp-count`、
`IEMS-A1-exec-sign`。复跑：

```sh
python3 ci/scripts/run_mutation_guards.py --build /tmp/edgec-build/a1-8005-rating \
  --only IEMS-A1-convert-rating-derive,IEMS-A1-app-rating-literal,IEMS-A1-boot-rating-clamp,IEMS-A1-ingress-clamp-count,IEMS-A1-exec-sign
# rc=0; ✅ [MUTATION_GUARDS] 5/5 guards sensitive, build refreshed
```

重放 `972dfa86` 后复跑同一命令 rc=0，5/5 red→green，日志
`/home/power/worktrees/logs/a1-8005-rating-reapply-mutation.log`；首跑日志
`/home/power/worktrees/logs/a1-8005-rating-registered-mutation.log`。最终重放 `b5ea4cd5` 后复跑
rc=0，5/5 red→green，日志 `/home/power/worktrees/logs/a1-8005-rating-final2-mutation2.log`。

## 7. 守卫（最终树）

| 守卫 | rc | 日志 |
| --- | --- | --- |
| `check_iems_command_egress.py --selftest` | 0 | `/home/power/worktrees/logs/a1-8005-rating-egress-selftest-final.log` |
| `check_iems_command_egress.py --root .` | 0（9 allowed egress，无 bypass） | `/home/power/worktrees/logs/a1-8005-rating-egress-live-final.log` |
| `check_build_warnings.py --log <green-rebuild+merged-build>` | 0（0 new violations） | `/home/power/worktrees/logs/a1-8005-rating-warnings-final-check.log` |
| `check_doc_references.py --root .` | 0 | `/home/power/worktrees/logs/a1-8005-rating-docrefs-final.log` |
| `check_doc_ref_content.py --root .` | 0（466 references match baseline） | `/home/power/worktrees/logs/a1-8005-rating-docrefcontent-final.log` |
| `check_composition_root_budget.py` | 0（`cmd/iems/iems_app.c 620 -> 617`，shrink-only 提醒） | `/home/power/worktrees/logs/a1-8005-rating-comproot-budget-merged.log` |

## 8. 残余与开放决策

1. **文档语义陈旧（先于本切片，未修）**：`docs/architecture/10-external-review-adoption.md:46` 的
   `cmd/iems/iems_app.c:504` 在 `dac261ca` 指向 `return NULL;` 而不是 `stream_engine_start`（实际在
   `:516`）；`docs/architecture/06-product-domains.md` 的 setter `:576` 在 `dac261ca` 指向
   `iems_node_reset_watchdog_degrade`（setter 实际在其后）。本次按内容等值重定向（504→501、576→605），
   保留原引用目标，不顺手改语义。建议 verifier 另立 docs 切片修正。
2. `docs/design/NORTHBOUND_ARCHITECTURE.md` 的 B-P1-1 引用 `cmd/iems/iems_app.c:276` 原指向被本切片
   删除的 `_load_pcs_settings`；已重定向到 `_setup_buses`（`:228`）。该文件不在 doc 守卫扫描范围内。
3. handover addendum 需写入 `/home/power/worktrees/migration/iems-handover-2026-12-01.md` 的残余段；
   该目录是另一个 worktree，本切片未写入。建议文本：
   `P5-03e-A1: PcsRatingKw = v3 cab_power x 柜数（100x5=500）为唯一额定来源；node boot 夹到 8005 max
   并计数；8005 ±500 与唯一 sink/shadow 发布点不变；内部正放负充、符号只在未来 v3 暴露边界反转一次。
   残余：Go catalog PCS_CONTROL 单位 W 未修（spec 非目标）；证据 docs/evidence/P5-03e-a1-8005-rating/。`
4. Go catalog `PCS_CONTROL` 单位写 W、合同为 kW：spec 列为 out of scope。
5. ASan、live 台架、全量 ctest、sanitizer、formal、`run_guard_selftest.py` 按 brief 留给 verifier 6h 窗口。
6. `/tmp/edgec-build/a1-8005-rating` 保留到验收后删除；本切片未 push、未动 main。
