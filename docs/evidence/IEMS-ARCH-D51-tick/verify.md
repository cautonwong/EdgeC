# D-51 消防 interlock 产品 tick 接线验证记录（v3 立即 trip）

- 单元：D-51（IEMS-ARCH-D51-tick，接线闭包，不是功能闭包）
- 规格：`/home/edge/migration/d51-fire-interlock-tick-2026-12-01.md`
- 裁决：operator 2026-12-01 书面裁决采用 v3 立即 trip 语义，取代 30 s 倒计时/释放版本；旧实现 tip `524a9d86` 不合并
- 分支：`worktree-D51-tick-fix`（修复分支；原 `worktree-D51-tick` 已合入并清理）
- worktree：`/home/power/worktrees/d51-tick-fix`
- 规格基线 main `1a5bb3e4`；`worktree-D51-tick` 合并 main `2ddf00af`；修复分支合并 main `bf13eb59`
- 冻结测试：`2f7a5304`（既有 10 例未改；终审新增 1 例）
- 实现 SHA：`f3e84f59`；修复 SHA：`d32fa079`
- 构建：Release + Ninja，CMake 4.2.1 / Ninja 1.10.1 / gcc 11.4.0，`-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`
- 运行日志：历史 `/tmp/d51v3-*`；修复轮 `/home/power/worktrees/logs/d51-fix-*`

## 结论

VERIFIED（focused 范围）。产品 100 ms observe timer 每拍调用一次
`iems_fire_interlock_tick`，是唯一产品调用者。tick 按
`valid_mask & active_mask & IEMS_FIRE_INPUT_MASK_ALL` 计算险情：任一有效位为 true
时同一拍置 `is_pcs_emergency_stop=true`，无险情同拍复位；不设倒计时，不置
`is_gas_released`、breaker、damper、fan 或声光报警。输入缺失、过期或全不可用时不 trip。
B1 点表未到，`s_fire_input_tags` 全 0，live tick 按构造恒不 trip；消防功能未闭环。
D-51 状态记为【部分修复 2026-12-01：tick 已接、v3 立即 trip、B1 未到、功能闭环待 B1】。

本轮只跑 focused 构建与 ctest、五项守卫、6 条手工变异、1 条登记进
`ci/mutation_guards.tsv` 的 `IEMS-D51-tick-trip`，以及 40 s live；全量电池、
arch/formal、fanalyzer 由 verifier 复核。

## v3 语义依据

- `config/automatic_control.json:110-318` 的 `EMS.Fire` 是 LC1..LC10 的
  `PCS.SmokeDetectStatus == 1` 或 `PCS.TempDetectStatus == 1` 条件 OR，`actVal=1`。
- v3 的消防动作是快速停机：`src/ems/deviceLayer.c:373-377` 的 `fast_stop_fire_tab`
  监视 `EMS.EXTERN_FIRE` 与 `EMS.FIRE`；`fast_stop_fire_cb`（`:2529-2590`）置
  `ALL_FIRE=1`、`do_trip()`、`CONTROL_MODE=0`。没有倒计时，没有气体释放。
- v3 没有 CO/H2 模拟量门限与喷放逻辑。`iems_fire_interlock_evaluate` 的三级模拟量
  路径是 EdgeC 本地扩展，tick 不接线，产品代码无调用者。

以上路径来自规格引用的 v3 仓库，不在本仓库。

## 五栏规格到实现/用例的映射

| 规格栏目 | 实现 / 用例 |
| --- | --- |
| 业务规则：唯一产品 tick 调用者；20 位 valid/active；3000 ms 新鲜度；险情 = valid & active；同一拍 trip；无险情复位；无锁存；失败安全不 trip；时钟回退跳拍不改 trip | `cmd/iems/iems_app_lifecycle.c:27-70`（输入表、读取、tick、日志）；`cmd/iems/iems_fire_safety_interlock.c:81-102`；`cmd/iems/iems_fire_safety_interlock.h:31-61` |
| 不变量：trip 只由本拍有效险情决定；tick 不写 `is_gas_released`、breaker、damper、fan、声光报警、stage、`release_countdown_s`；tick 无堆/锁/阻塞；唯一调用者 | `test_tick_never_sets_gas_released`、`test_tick_any_valid_danger_trips_same_tick`、`test_tick_danger_gone_resets_trip`、`test_tick_unavailable_resets_trip`；静态检查见下 |
| 可观测输出：tick_count / unavailable_ticks / clock_regressions；last_valid_mask / last_active_mask；trip 变化、不可用（每 300 拍）、30 s 心跳日志 | `cmd/iems/iems_fire_safety_interlock.h:54-60`；`cmd/iems/iems_app_lifecycle.c:56-69` |
| 验收判据：同拍 trip、复位、400 拍连续险情无其他输出、400 拍不可用恒不 trip、无效位 true 不能 trip、全 valid 全 false 不增 unavailable、时钟回退、唯一调用者、focused 与变异 | `tests/test_iems_fire_interlock_tick.c` 的 10 个用例；变异表 |
| 非目标：不改 v3 语义；不做倒计时、气体释放、锁存；不接模拟量、B1、执行器、UI/北向/告警/去抖 | 未改 `iems_fire_interlock_evaluate` 行为；未新增 tag id；tick 不写 DataHub/PCS/DO |

## 变更文件

实现提交 `f3e84f59`（7 files, +27/-72）：

- `cmd/iems/iems_fire_safety_interlock.h`：删除 `release_countdown_ms`、`dt_clamped`、
  `releases`、`IEMS_FIRE_RELEASE_DELAY_MS`；保留 tick 计数/快照与 evaluate 的
  `release_countdown_s`，并标注“仅 evaluate”。
- `cmd/iems/iems_fire_safety_interlock.c:81-102`：tick 改为 v3 立即 trip；init 去掉
  已删除字段的初始化；evaluate 行为未改。
- `cmd/iems/iems_app_lifecycle.c:44-70`：日志改为 trip / unavailable / heartbeat，
  删除 stage、gas_release、countdown 行；100 ms 单调用者与全 0 输入表、3000 ms
  新鲜度保持不变。
- `docs/architecture/00-debt-register.md`、`06-product-domains.md`、
  `10-external-review-adoption.md`：D-51 状态与证据引用同步到 v3 语义。
- `ci/baseline/doc_ref_content.tsv`：引用行内容重新登记（见守卫节）。

## 冻结测试

```
$ git diff 2f7a5304 HEAD -- tests/test_iems_fire_interlock_tick.c
(empty)

$ git diff 44c62d48 f3e84f59 -- tests/
(empty)
```

冻结测试与 `tests/CMakeLists.txt` 条目本单均未修改。

## 红先（实现前，tip `44c62d48` 的 30 s 语义）

命令：`ctest --test-dir build -R '^test_iems_fire_interlock_tick$' --output-on-failure`，
日志 `/tmp/d51v3-red-tick.log`，`rc=8`：

```
[  ERROR   ] --- fire.is_hv_breaker_tripped is not false
[   LINE   ] --- /tmp/iems-d51-tick/wt/tests/test_iems_fire_interlock_tick.c:90: error: Failure!
[  FAILED  ] test_tick_any_valid_danger_trips_same_tick
[  ERROR   ] --- fire.is_hv_breaker_tripped is not false
[   LINE   ] --- /tmp/iems-d51-tick/wt/tests/test_iems_fire_interlock_tick.c:121: error: Failure!
[  FAILED  ] test_tick_never_sets_gas_released

0% tests passed, 1 tests failed out of 1
```

旧 tick 在险情拍还置 breaker/damper/声光报警，违反 v3 最小输出集；其余 8 个用例为绿。

## 绿（focused，逐个串行）

构建命令（日志 `/tmp/d51v3-configure.log`、`/tmp/d51v3-build-tests.log`、
`/tmp/d51v3-build-iems.log`）：

```
$ cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
$ ninja -C build test_iems_fire_interlock_tick test_iems_advanced_delivery \
      test_iems_app_observe_app test_iems_app_teardown -j4      # rc=0
$ ninja -C build iems -j4                                       # rc=0
```

| 命令 | 原始输出 |
| --- | --- |
| `ctest --test-dir build -R '^test_iems_fire_interlock_tick$' --output-on-failure` | `1/1 Test #147: test_iems_fire_interlock_tick ....   Passed    0.00 sec`；`100% tests passed, 0 tests failed out of 1` |
| `ctest --test-dir build -R '^test_iems_advanced_delivery$' --output-on-failure` | `1/1 Test #146: test_iems_advanced_delivery ......   Passed    0.00 sec`；`100% tests passed, 0 tests failed out of 1` |
| `ctest --test-dir build -R '^test_iems_app_observe_app$' --output-on-failure` | `1/1 Test #192: test_iems_app_observe_app ........   Passed    2.59 sec`；`100% tests passed, 0 tests failed out of 1` |
| `ctest --test-dir build -R '^test_iems_app_teardown$' --output-on-failure` | `1/1 Test #193: test_iems_app_teardown ...........   Passed    5.93 sec`；`100% tests passed, 0 tests failed out of 1` |

完整日志：`/tmp/d51v3-final-tick.log`、`/tmp/d51v3-final-advanced.log`、
`/tmp/d51v3-final-observe.log`、`/tmp/d51v3-final-teardown.log`。
`test_iems_advanced_delivery` 覆盖未改动的 evaluate 三级语义，保持绿。

## 静态证据（日志 `/tmp/d51v3-static.log`）

```
$ rg -n 'iems_fire_interlock_tick\(' cmd/
cmd/iems/iems_fire_safety_interlock.h:98:int iems_fire_interlock_tick(...)
cmd/iems/iems_fire_safety_interlock.c:81:int iems_fire_interlock_tick(...)
cmd/iems/iems_app_lifecycle.c:54:    if (iems_fire_interlock_tick(fire, &inputs, now_ms) != 0) return;

$ rg -n 'iems_fire_interlock_evaluate\(' cmd/
cmd/iems/iems_fire_safety_interlock.h:82:int iems_fire_interlock_evaluate(...)
cmd/iems/iems_fire_safety_interlock.c:17:int iems_fire_interlock_evaluate(...)

$ sed -n '81,102p' cmd/iems/iems_fire_safety_interlock.c | rg -n 'malloc|calloc|realloc|free\(|pthread|mutex|usleep|sleep\(|datahub_write|apply_pcs_command|emergency_trip'
(no matches)

$ rg -n 'release_countdown_ms|dt_clamped|IEMS_FIRE_RELEASE_DELAY_MS' cmd tests
(no matches)
```

产品代码只有 `_fire_tick` 一处调用 tick；evaluate 只有声明与定义。tick 内无堆分配、
无锁、无阻塞调用、无 DataHub/PCS 写，也无倒计时字段。

## 守卫

| 守卫 | 命令 | 原始结果 |
| --- | --- | --- |
| SRP / 文件与函数预算 | `python3 ci/scripts/check_single_responsibility.py --root .` | `✅ [SRP_BLOAT_GUARD] All files and functions respect Single Responsibility bounds.` rc=0 |
| 编译告警（测试构建） | `python3 ci/scripts/check_build_warnings.py --log /tmp/d51v3-build-tests.log --root .` | `✅ [BUILD_WARNING_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` rc=0 |
| 编译告警（产品二进制） | `python3 ci/scripts/check_build_warnings.py --log /tmp/d51v3-build-iems.log --root .` | 同上 rc=0 |
| 文档引用 | `python3 ci/scripts/check_doc_references.py --root .` | 无输出，rc=0 |
| 文档引用内容漂移 | `python3 ci/scripts/check_doc_ref_content.py --root .` | `✅ [DOC_REF_CONTENT] 465 reference(s) match the baseline content` rc=0 |
| 组合根预算 | `python3 ci/scripts/check_composition_root_budget.py --root .` | `⚠️ roots shrank: cmd/iems/iems_north_listener.c 170 -> 163; cmd/dcu/dcu_north_adapter.c 205 -> 203`；`✅ clean. 16 root(s).` rc=0 |

日志：`/tmp/d51v3-guard-srp.log`、`/tmp/d51v3-guard-warn.log`、
`/tmp/d51v3-guard-warn-iems.log`、`/tmp/d51v3-guard-docref.log`、
`/tmp/d51v3-guard-docref-content.log`、`/tmp/d51v3-guard-cr.log`。
组合根缩水项与本单无关，未改 baseline。

## 变异（6 条，均先红后绿）

对 `cmd/iems/iems_fire_safety_interlock.c` 逐条修改 → `ninja` 重建
`test_iems_fire_interlock_tick` → 运行冻结测试 → 恢复原文件。汇总
`/tmp/d51v3-mutations.log`，逐条日志 `/tmp/d51v3-mut-<名称>-{build,run}.log`。

| 变异 | 结果 | 触发用例与原始断言 |
| --- | --- | --- |
| M1 险情去掉 valid 门（只看 active） | `RED rc=8` | `test_tick_stale_active_bits_cannot_trip`: `fire.is_pcs_emergency_stop is not false`；`test_tick_unavailable_resets_trip` 同红 |
| M2 只置位不清除（锁存） | `RED rc=8` | `test_tick_danger_gone_resets_trip`: `fire.is_pcs_emergency_stop is not false`；clock reset、valid-danger、unavailable 共 4 例红 |
| M3 删除 unavailable_ticks 自增 | `RED rc=8` | `test_tick_all_inputs_unavailable_never_trips`: `0 != 400`；另 3 例红 |
| M4 时钟回退判据 `<=` 改 `<` | `RED rc=8` | `test_tick_clock_regression_skips_without_trip_change`: 回退拍被评估，`fire.is_pcs_emergency_stop is not false` |
| M5 险情拍同时置 `is_gas_released` | `RED rc=8` | `test_tick_never_sets_gas_released`: `fire.is_gas_released is not false`；同拍 trip 用例同红 |
| M6 要求全部 valid 才 trip | `RED rc=8` | `test_tick_valid_danger_wins_over_missing_inputs`: `fire.is_pcs_emergency_stop is not true` |
| 恢复原实现 | `GREEN rc=0` | 无失败行；恢复构建与 ctest 日志 `/tmp/d51v3-mut-restore-{build,run}.log` |

### 登记进 manifest 的变异

`ci/mutation_guards.tsv` 新增 `IEMS-D51-tick-trip`，find 为
`fire->is_pcs_emergency_stop = danger != 0u;`，replace 为
`fire->is_pcs_emergency_stop = false;`，目标 `test_iems_fire_interlock_tick`。

命令：`python3 ci/scripts/run_mutation_guards.py --build build --only IEMS-D51-tick-trip`

结果：`[mutated] build rc=0, test rc=8`；`[restore] original bytes and hash verified`；
`[restored] build rc=0, test rc=0`；`1/1 guards sensitive`，runner rc=0。
日志 `/tmp/d51v3-mutation-guard.log`。

## live 产品二进制（PTY 顶替 RS485）

`python3 /tmp/d51v3-live-run.py`，40 s，SIGINT 退出 rc=0，393 拍。
本机无 RS485/CAN 硬件，`OMNIS_BUS_0_DEV` 指向 PTY；CAN 缺失，启动判据 1/2 started。
日志 `/tmp/d51v3-live.log`：

```
[2026-12-01 09:20:25][WARN][CORE] [IEMS-FIRE] inputs unavailable mask=0x000fffff
[2026-12-01 09:20:25][INFO][CORE] [IEMS-FIRE] heartbeat trip=0 valid=0x00000000 active=0x00000000
[2026-12-01 09:20:34][INFO][CORE] [IEMS-OBSERVE] ticks=393 sample_ok=0 sample_invalid=393 ...
```

无 `trip=1` 行，符合 B1 前恒不 trip 的预期。

## 独立预期（来自规格，不来自实现输出）

1. 20 位掩码 = `(1u << 20) - 1 = 0x000FFFFF`。
2. 险情在同一拍生效：首拍 `active=1<<19` 即 `is_pcs_emergency_stop=true`，无需前一拍或倒计时。
3. 400 拍连续险情中 `is_gas_released`、breaker、damper、vent、alarm 恒 false。
4. 400 拍全不可用：`tick_count=400`、`unavailable_ticks=400`、trip 恒 false。
5. `now_ms <= last_tick_ms` 的拍跳过并令 `clock_regressions` 递增；回退拍上的险情不评估，已有 trip 不变。
6. 不可用限频与心跳都以 300 拍为周期，即 100 ms × 300 = 30 s。
7. 无效位上的 true 不是险情；有效位 true 不被其他位缺失压制。

## 终审缺陷修复：无 observe host 时 fire tick 不运行

缺陷：`_assemble_observe` 在 `pcs_settings.ems_present == false` 时返回，`observe_host` 为 NULL；
`iems_app_start` 只在 `observe_host` 非空时启动 100 ms timer；`_on_observe_timer` 首行
`!app->observe_host` 直接返回。无 EMS/PCS 的 IEMS 部署 fire tick 从不运行。

修复：

- `iems_app_start` 无条件初始化并启动 100 ms timer。
- `_on_observe_timer` 先 `_fire_tick(app, now_ms)`；`observe_host` 为空时只返回，不再跳过 fire。
- 新增 `test_fire_tick_runs_without_observe_host`：配置目录不放 `ems_cfg.json`，装配后
  `iems_app_get_observe(app) == NULL`，跑 loop 5 s，断言 `tick_count >= 20`（5 s 窗口留 load
  余量；红跑用更严的 30，旧实现 tick_count=0 同样红）且
  `is_pcs_emergency_stop == false`。既有 10 例不改，新用例进同一
  `test_iems_fire_interlock_tick` 二进制。

红（main `3e31c819`，fix 反向 stash）：

```
$ ctest --test-dir /var/tmp/d51-fix-build -R '^test_iems_fire_interlock_tick$' --output-on-failure
[  ERROR   ] --- fire->tick_count >= 30u is not true
[   LINE   ] --- .../tests/test_iems_fire_interlock_tick.c:321: error: Failure!
10 passed, 1 failed; rc=8
```

日志 `/home/power/worktrees/logs/d51-tick-fix-red.log`。

绿（修复后）：

```
$ ctest --test-dir /var/tmp/d51-fix-build \
    -R '^(test_iems_fire_interlock_tick|test_iems_app_observe_app|test_iems_app_teardown)$'
test_iems_fire_interlock_tick  Passed  5.14 sec
test_iems_app_observe_app      Passed  2.67 sec
test_iems_app_teardown         Passed  5.52 sec
100% tests passed, 0 failed out of 3; rc=0
```

增量 build+ctest 91.7 s，load ~13-15。日志 `/home/power/worktrees/logs/d51-tick-fix-green.log`。
阈值 20 复跑：`test_iems_fire_interlock_tick` 1/1 Passed 5.16 s，日志
`/home/power/worktrees/logs/d51-fix-green2.log`。
本次 red/green 用 `/var/tmp/d51-fix-build`；ASAN focused 用
`/var/tmp/edgec-build/d51-tick-fix-asan`。2026-12-01 operator 中途把 build 根改为
`/tmp/edgec-build/<name>`；实际路径照实记录，后续构建用新根，worktree/日志仍在
`/home/power`。

修复 commit `d32fa079`；merge main `bf13eb59` 后分支 tip `c7343583`，合并树
`check_doc_references.py` 与 `check_doc_ref_content.py` rc=0。

ASAN focused（`-DENABLE_ASAN=ON -DCMAKE_BUILD_TYPE=Debug`，build
`/var/tmp/edgec-build/d51-tick-fix-asan`）：

```
test_iems_fire_interlock_tick  Passed  5.11 sec
test_iems_app_observe_app      Passed  1.70 sec
test_iems_app_teardown         Passed  5.21 sec
100% tests passed, 0 failed out of 3; rc=0
```

日志 `/home/power/worktrees/logs/d51-fix-asan.log`，无 ASAN 报告。

## 残余

- B1 点表未到：`s_fire_input_tags` 全 0，live 输入恒不可用，live tick 按构造恒不 trip；
  产品消防保护不成立，本单只证明“路径已接、失败安全成立”。B1 到位后需映射
  LC1..LC10 的 smoke/temp tag，并确认缺失按 unavailable 处理。
- 无执行器：trip 仅标志位；tick 不写 DataHub、不写 PCS、不调用紧急停机，
  现场仍依赖独立消防主机。
- 输入失效（valid=0/过期）会把已置 trip 复位。这是 v3 条件语义
  （`fast_stop_fire_cb` 在条件清除时也清 `ALL_FIRE`）。执行器接入前需产品确认
  是否要安全态锁存；当前无执行器，风险为零。
- 传感器在火情中失效时 trip 会丢失，需现场评估。
- 最坏检测时延 4.1 s（采集 1 s + 新鲜度 3 s + tick 100 ms）在 B1 未到时没有真实输入，不成立。
- 全量 ctest 电池、arch gates、formal、fanalyzer、guard selftest 与 mutation manifest
  的全量运行未在本单运行；本单只跑了 `IEMS-D51-tick-trip` 一条 manifest 变异。
  全量由 verifier 复核。
- live 已在本单跑 40 s、393 拍：`inputs unavailable mask=0x000fffff`，
  `heartbeat trip=0 valid=0x00000000`，无 `trip=1`；PTY 顶替 RS485、CAN 缺失，
  只证明失败安全与 tick 路径，不代表现场总线。
- 终审修复后，无 EMS/PCS 部署也每 100 ms 跑 fire tick；该路径由
  `test_fire_tick_runs_without_observe_host` 锁定。全量 6 小时窗口由 verifier 统一跑。

## 偏差与备注

- 文档引用从 evaluate 倒计时行改到 tick 实现行：
  `cmd/iems/iems_fire_safety_interlock.c:81-102` 与
  `cmd/iems/iems_app_lifecycle.c:44-70`。代码行号移动后，
  `check_doc_ref_content.py --update-baseline` 重新登记了 4 条基线。
- 合并后的树里，本单在 `tests/CMakeLists.txt` 新增 4 行使架构守卫注册行从 2079 移到 2083，后续新增 `target_compile_definitions` 两行再移到 2085；`08-quality-and-gates.md:70` 的引用已改到 2085，基线按新行重新登记。没有为无关漂移放宽基线。
