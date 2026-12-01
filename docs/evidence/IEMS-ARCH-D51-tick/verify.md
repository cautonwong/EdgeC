# D-51 消防 interlock 产品 tick 接线验证记录

- 单元：D-51（IEMS-ARCH-D51-tick，接线闭包，不是功能闭包）
- 规格：`/home/edge/migration/d51-fire-interlock-tick-2026-12-01.md`（edgec-verifier 2026-12-01 批准）
- 分支：`worktree-D51-tick`
- worktree：`/tmp/iems-d51-tick/wt`
- 基线：main `1a5bb3e4`
- 红 SHA：`3a0ced56`（冻结测试，本单未修改）
- 实现 SHA：`632d09f5`
- 构建：Release + Ninja，CMake 4.2.1 / Ninja 1.10.1 / gcc 11.4.0，`-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`
- 运行日志：`/tmp/d51-*`

## 结论

VERIFIED（focused 范围）。产品 100 ms observe timer 每拍调用一次
`iems_fire_interlock_tick`，是唯一产品调用者；20 路输入按 3000 ms 新鲜度从 DataHub 读取。
B1 点表未到，`s_fire_input_tags` 全 0，live 产品二进制 301 拍保持
`stage=0`、`valid=0x00000000`、无释放。D-51 状态记为
【部分修复：interlock 已接产品 tick，B1 未到、功能闭环待 B1】。

未跑全量 ctest 电池、arch/formal/fanalyzer、guard selftest 与 mutation manifest；
全树 build freshness 不适用于 focused 构建（见守卫节）。

## 五栏规格到实现/用例的映射

| 规格栏目 | 实现 / 用例 |
| --- | --- |
| 业务规则：唯一产品 tick 调用者；20 位 valid/active；3000 ms 新鲜度；证据 = valid & active；进入拍不递减、持续险情按 ≤1 s dt 递减、30 s 释放一次并锁存；无险情回 NORMAL；时钟回退跳拍 | `cmd/iems/iems_app_lifecycle.c:27-75`（输入表、读取、tick、日志），`:103` 在 `iems_observe_tick` 后调用；`cmd/iems/iems_fire_safety_interlock.c:82-139` 状态机；`cmd/iems/iems_fire_safety_interlock.h:18-37` 宏与输入类型 |
| 不变量：无证据不得释放；无效位不是险情也不是正常；产品代码 evaluate 无调用者；tick 无堆/锁/阻塞；时钟回退不改倒计时；大间隔夹 1 s | `test_tick_all_inputs_unavailable_never_releases`、`test_tick_stale_active_bits_cannot_release`、`test_tick_valid_danger_wins_over_missing_inputs`、`test_tick_clock_regression_skips_without_countdown_change`、`test_tick_large_gap_clamps_dt`；`rg` 调用者证据见下 |
| 可观测输出：tick_count / unavailable_ticks / clock_regressions / dt_clamped / releases；last_valid_mask / last_active_mask；阶段、倒计时、释放与五个输出；阶段迁移、释放、不可用（每 300 拍）、30 s 心跳日志 | `cmd/iems/iems_fire_safety_interlock.h:55-66`；`cmd/iems/iems_app_lifecycle.c:55-77`；live 日志见下 |
| 验收判据：100 ms × 300 拍释放、299 拍不释放；中断复位后重新满 30 s；400 拍不可用恒 NORMAL；无效位 true 不能释放；全 false 不增 unavailable；时钟回退；10.5 s 夹 1 s；释放锁存；tick 不写下游；唯一调用者；focused/守卫/变异；live 日志 | `tests/test_iems_fire_interlock_tick.c` 的 12 个用例（本记录全部 focused 绿）；变异表；live 日志；`rg` 证据 |
| 非目标：不接 v3 语义、不接模拟量路径、不补 B1、不接执行器、不做 UI/北向/告警、不做去抖 | 未改 `iems_fire_interlock_evaluate` 行为；未新增 tag id；未写 DataHub/PCS/DO；头文件标注 evaluate“EdgeC 本地扩展，tick 不接线” |

## 变更文件

`git show --stat 632d09f5`：

```
 cmd/iems/iems_app_lifecycle.c                    | 60 ++++++++++++++++++++++--
 cmd/iems/iems_fire_safety_interlock.c            | 60 ++++++++++++++++++++++++
 cmd/iems/iems_fire_safety_interlock.h            | 46 +++++++++++++++++-
 docs/architecture/00-debt-register.md            |  2 +-
 docs/architecture/06-product-domains.md          |  6 +--
 docs/architecture/10-external-review-adoption.md |  2 +-
 6 files changed, 166 insertions(+), 10 deletions(-)
```

三份架构文档只改 D-51 状态句与 `.c` 行号引用（36-42 → 37-43），原因是
`release_countdown_ms` 初始化新增一行，`check_doc_references.py` 要求引用行非空；
同时把 D-51 状态同步为批准规格要求的部分修复口径。

## 红先（`3a0ced56` 头文件 + 冻结测试）

用当前构建的测试编译命令，把 `-I` 指向从 `3a0ced56` 取出的旧头文件，
编译冻结测试（未改测试）：

```
$ bash /tmp/d51-red-cmd.sh            # 旧头文件 + build/compile_commands.json 的同一命令
rc=1
tests/test_iems_fire_interlock_tick.c:19:5: error: unknown type name 'iems_fire_inputs_t'; did you mean 'iems_fire_stage_t'?
tests/test_iems_fire_interlock_tick.c:19:44: error: 'IEMS_FIRE_INPUT_MASK_ALL' undeclared (first use in this function)
```

完整日志 `/tmp/d51-red-compile.log`。红态与该单规格第 3 节一致：头文件未声明
`iems_fire_interlock_tick`、`iems_fire_inputs_t`、`IEMS_FIRE_INPUT_MASK_ALL`，
测试编译红。

## 绿（focused，逐个串行）

构建命令（日志 `/tmp/d51-build.log`、`/tmp/d51-build-iems.log`）：

```
$ cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
$ ninja -C build test_iems_fire_interlock_tick test_iems_advanced_delivery \
      test_iems_app_observe_app test_iems_app_teardown iems -j4    # rc=0
```

| 命令 | 原始输出 |
| --- | --- |
| `ctest --test-dir build -R '^test_iems_fire_interlock_tick$' --output-on-failure` | `1/1 Test #146: test_iems_fire_interlock_tick ....   Passed    0.01 sec`；`100% tests passed, 0 tests failed out of 1` |
| `ctest --test-dir build -R '^test_iems_advanced_delivery$' --output-on-failure` | `1/1 Test #145: test_iems_advanced_delivery ......   Passed    0.00 sec`；`100% tests passed, 0 tests failed out of 1` |
| `ctest --test-dir build -R '^test_iems_app_observe_app$' --output-on-failure` | `1/1 Test #191: test_iems_app_observe_app ........   Passed    6.90 sec`；`100% tests passed, 0 tests failed out of 1` |
| `ctest --test-dir build -R '^test_iems_app_teardown$' --output-on-failure` | `1/1 Test #192: test_iems_app_teardown ...........   Passed    6.20 sec`；`100% tests passed, 0 tests failed out of 1` |

完整日志：`/tmp/d51-final-tick.log`、`/tmp/d51-final-advanced.log`、
`/tmp/d51-final-observe.log`、`/tmp/d51-final-teardown.log`。
冻结测试目录相对 `3a0ced56` 无 diff（`git diff --stat 3a0ced56 -- tests/` 为空）。

## 产品调用者唯一性

```
$ rg -n 'iems_fire_interlock_tick\(' cmd/
cmd/iems/iems_app_lifecycle.c:55:    if (iems_fire_interlock_tick(fire, &inputs, now_ms) != 0) return;
cmd/iems/iems_fire_safety_interlock.c:82:int iems_fire_interlock_tick(...)
cmd/iems/iems_fire_safety_interlock.h:102:int iems_fire_interlock_tick(...)

$ rg -n 'iems_fire_interlock_evaluate\(' cmd/
cmd/iems/iems_fire_safety_interlock.c:18:int iems_fire_interlock_evaluate(...)
cmd/iems/iems_fire_safety_interlock.h:86:int iems_fire_interlock_evaluate(...)
```

产品代码只有 `_fire_tick` 一处调用 tick；evaluate 只有声明与定义，无产品调用者。
tick 内无 `datahub_write_*`、无 `iems_node_apply_pcs_command`、无
`iems_node_emergency_trip`（见 `.c:82-139` 源码）。

## live 产品二进制 tick 日志

构建 `iems` 产品二进制后，用 golden 配置启动真实进程；本机无 RS485/CAN 硬件，
用一个 PTY 顶替 RS485 总线（`OMNIS_BUS_0_DEV=/dev/pts/8`），CAN 保持缺失，
启动判据为 1/2 started。运行 33 s 后 SIGINT 退出，`rc=0`。
运行脚本 `/tmp/d51-live-run.py`，日志 `/tmp/d51-live.log`。

```
[PHYSICS-SUCCESS] Bus 0 CONNECTED via UART: /dev/pts/8
[2026-12-01 08:23:38][INFO][CORE] [IEMS-INIT] southbound: 1/2 started (bus 1 CAN_Main missing)
[2026-12-01 08:23:38][INFO][CORE] IEMS Application started successfully
[2026-12-01 08:24:09][WARN][CORE] [IEMS-FIRE] inputs unavailable mask=0x000fffff
[2026-12-01 08:24:09][INFO][CORE] [IEMS-FIRE] heartbeat stage=0 countdown=30.0 valid=0x00000000 active=0x00000000
[2026-12-01 08:24:09][INFO][CORE] [IEMS-OBSERVE] ticks=301 sample_ok=0 sample_invalid=301 ...
```

live 行为符合失败安全预期：B1 未到，`valid=0x00000000`，第 300 拍
`unavailable_ticks=300` 限频日志与 30 s 心跳同拍出现，`stage=0`，
无 `stage=` 迁移行、无 `gas_release` 行。消防功能未闭环。

## 守卫

| 守卫 | 命令 | 原始结果 |
| --- | --- | --- |
| SRP / 文件与函数预算 | `python3 ci/scripts/check_single_responsibility.py --root .` | `✅ [SRP_BLOAT_GUARD] All files and functions respect Single Responsibility bounds.` rc=0 |
| 编译告警 | `python3 ci/scripts/check_build_warnings.py --log /tmp/d51-build.log --root .` | `✅ [BUILD_WARNING_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` rc=0 |
| 编译告警（产品二进制日志） | `python3 ci/scripts/check_build_warnings.py --log /tmp/d51-build-iems.log --root .` | 同上 rc=0 |
| 文档引用 | `python3 ci/scripts/check_doc_references.py --root .` | 无输出，rc=0 |
| 组合根预算 | `python3 ci/scripts/check_composition_root_budget.py --root .` | `⚠️ roots shrank: cmd/iems/iems_north_listener.c 170 -> 163; cmd/dcu/dcu_north_adapter.c 205 -> 203`；`✅ clean. 16 root(s).` rc=0。缩水项与本单无关，未改 baseline |
| 全树 build freshness | `python3 ci/scripts/check_build_freshness.py --root . --build build` | rc=1：`build has pending work`（`ninja -n` 报 994 条未建目标）。这是 focused 构建的预期结果，不是本单产物过期；全树干净构建不在本单 CPU 窗口内 |

未跑：全量 ctest、arch gates、formal、fanalyzer、`run_guard_selftest.py`、
`run_mutation_guards.py` manifest。

## 变异（6 条，均先红后绿）

对 `cmd/iems/iems_fire_safety_interlock.c` 逐条修改 → `ninja` 重建
`test_iems_fire_interlock_tick` → 运行冻结测试 → 恢复原文件。恢复后重跑绿。
日志 `/tmp/d51-mut-<名称>-{build,run}.log`、汇总 `/tmp/d51-mutations.log`。

| 变异 | 结果 | 触发用例与原始断言 |
| --- | --- | --- |
| M1 进入拍递减（进入分支写成 30000-100） | `RED rc=5` | `test_tick_fire_entry_sets_stage3_without_release`: `fabs(fire.release_countdown_s - 30.0) < 1e-9 is not true`；另 4 个时序用例红 |
| M2 倒计时到 0 不置释放、不计数 | `RED rc=3` | `test_tick_releases_only_after_30s`: `fire.is_gas_released is not true`；中断复位与锁存用例同红 |
| M3 删除 unavailable_ticks 自增 | `RED rc=3` | `test_tick_all_inputs_unavailable_never_releases`: `0 != 400`；stale、valid-danger 用例同红 |
| M4 时钟回退判据 `<=` 改 `<` | `RED rc=1` | `test_tick_clock_regression_skips_without_countdown_change`: `1 != 2` |
| M5 证据改为只看 active_mask | `RED rc=1` | `test_tick_stale_active_bits_cannot_release`: `3 != 0`（错误进入 Stage 3） |
| M6 删除 1 s dt 夹取 | `RED rc=1` | `test_tick_large_gap_clamps_dt`: `0 != 1` |
| 恢复原实现 | `GREEN rc=0` | 无失败行 |

## 独立预期（来自规格，不来自实现输出）

1. 30 s 释放 = 300 拍 × 100 ms；进入拍不递减，故第 300 个持续险情拍减到 0，
   第 299 拍剩 0.1 s。
2. 20 位掩码 = `(1u << 20) - 1 = 0x000FFFFF`；全缺失时 `mask=0x000fffff`。
3. 新鲜度 3000 ms = 3 个 1 s 采集周期。
4. 单拍 dt 上限 1000 ms；10.5 s 间隔只减 1 s 并计一次 `dt_clamped`。
5. 第一拍没有前一时间戳，按规格不递减。
6. 不可用限频与心跳都以 300 拍为周期，即 100 ms × 300 = 30 s。

## 残余

- B1 点表未到：`s_fire_input_tags` 全 0，live 输入恒不可用，产品消防保护不成立；
  本单只证明路径已接、失败安全成立。B1 到位后需映射 LC1..LC10 的
  smoke/temp tag，并确认缺失按 unavailable（本单口径）。
- 无执行器：`is_gas_released` 不产生 DO、DataHub 写或物理动作；现场仍依赖独立消防主机。
- v3 没有气体释放语义，30 s 释放是 EdgeC 本地扩展，释放策略需产品 owner 确认。
- 输入不可用会重置倒计时；真实火情下传感器抖动可能延迟或取消释放，是失败安全方向的取舍。
- 最坏 34.1 s 检测时延在 B1 未到时没有真实输入，不成立。
- 本单只跑 focused；全量电池、arch/formal、fanalyzer、变异 manifest 与全树
  build freshness 未跑，需在合并前后的常规门禁补跑。
- live 运行用 PTY 顶替 RS485，CAN 缺失（1/2 started），仅用于取 tick 日志，
  不代表现场总线状态。
