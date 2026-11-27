# P5-03d c4 策略组 EV 限制槽 verify（2026-11-28 夜批）

目标：给 `iems_strategy_group_t` 增加第五槽 `ev`，在 SOC→经济→防逆流→PF Q 之后独立调用一次，只合并
`IEMS_STRAT_OUT_EV_LIMIT` 位与 `ev_limit_kw`；五槽别名检查先于任何调用；现有四槽行为逐字节不变。

- Worktree `/tmp/iems-p5-03d-c4/wt`，branch `worktree-P5-03d-c4`，base `integration-night-2026-11-27` `8f49f4fc`。
- 未 push，未 merge。
- 规格：`/home/edge/migration/p5-03d-c4-group-ev-slot-2026-11-28.md` 五栏（业务规则 1-6，不变量，A1-A9）。
  实现、测试、本文件引用同一份 ticket 规格；本文 A2-A6 期望值由规格手算，不取自实现输出。
- 红：`36e17a62`（仅测试，对 `8f49f4fc` 的结构编译失败，9 个 `has no member named 'ev'`）。
- 绿：`8193cafd`（实现 + 测试）。

判定：**VERIFIED**。可证伪命题“EV 槽只影响 EV_LIMIT 位与 `ev_limit_kw`，四槽路径不变，别名先拒”在
focused ctest A1-A7、四条变异（全部红后恢复绿）与六守卫下成立。

## 命令与原始输出

构建与 focused 测试（`/tmp/p5-03d-c4-verify/` 下保留原始日志）：

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_strategy_group -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_group' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_strategy_group
```

`configure.log` rc=0；`baseline-build.log` rc=0；`green-build.log` rc=0；`green-test.log`：

```
100% tests passed, 0 tests failed out of 1
```

`green-test-raw.log`（18 cases，A1-A8b 为 c3 既有用例，期望值未改）：

```
[==========] tests: Running 18 test(s).
A1 seq=SQ rc=0 result=0 mask=0x07 p=50.0 q=12.5 pv=30.0 pf=0.95 ev=7.0 ts=1111 reason=soc:keep
A2 seq=SEAQ rc=0 result=0 mask=0x07 p=33.0 q=6.5 pv=20.0 pf=0.97 ev=2.0 ts=4444 reason=anti:cap
A3 seq=EAQ rc=0 result=0 mask=0x03 p=41.0 q=4.0 pv=0.0 pf=0.92 ev=0.0 ts=3333 reason=eco:run
A4 seq=EQ rc=4 result=4 mask=0x02 p=0.0 q=3.0 pv=0.0 pf=0.00 ev=0.0 ts=0 reason=(null)
A4b seq=EQ rc=4 result=4 mask=0x02 p=0.0 q=3.0 pv=0.0 pf=0.00 ev=0.0 ts=0 reason=(null)
A5a seq= rc=1 result=1 mask=0x00 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=0.0 ts=777 reason=group:no-economic
A5b seq=Q rc=1 result=1 mask=0x02 p=0.0 q=5.0 pv=0.0 pf=0.00 ev=0.0 ts=777 reason=group:no-economic
A5c seq= rc=1 result=1 mask=0x00 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=0.0 ts=777 reason=group:no-economic
A6 seq=EQ rc=0 result=0 mask=0x01 p=20.0 q=0.0 pv=0.0 pf=0.90 ev=0.0 ts=3333 reason=eco:run
A7 seq=EQ rc=0 result=0 mask=0x03 p=20.0 q=8.0 pv=10.0 pf=0.90 ev=2.0 ts=3333 reason=eco:run
A8 seq= (all BAD_CONFIG, no calls)
A8b seq= rc=3 result=123 mask=0x00 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=0.0 ts=0 reason=sentinel
C4-A2 seq=V rc=1 result=1 mask=0x10 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=50.0 ts=777 reason=group:no-economic
C4-A3 seq=QV rc=1 result=1 mask=0x12 p=0.0 q=-3.5 pv=0.0 pf=0.00 ev=50.0 ts=777 reason=group:no-economic
C4-A4 seq=EV rc=0 result=0 mask=0x05 p=20.0 q=0.0 pv=10.0 pf=0.90 ev=2.0 ts=3333 reason=eco:run
C4-A4 seq=EV rc=0 result=0 mask=0x05 p=20.0 q=0.0 pv=10.0 pf=0.90 ev=2.0 ts=3333 reason=eco:run
C4-A5 seq=V rc=1 result=1 mask=0x10 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=50.0 ts=777 reason=group:no-economic
C4-A6 ev==pf seq= rc=3 result=-1515870811 mask=0xa5a5a5a5 ... reason=sentinel
C4-A6 ev==soc seq= rc=3 result=-1515870811 mask=0xa5a5a5a5 ... reason=sentinel
C4-A7 10000 cases: aliased=1264 ev_present=4311, no counterexample
[==========] tests: 18 test(s) run.
[  PASSED  ] 18 test(s).
```

红态（`36e17a62` 树，实现未落盘时）`red-build.log` rc=1：

```
tests/test_iems_strategy_group.c:620:34: error: 'iems_strategy_group_t' has no member named 'ev'
```

变异恢复后 `post-mutation-green-build.log` rc=0，`post-mutation-green.log` 18/18 PASS。
重跑 `recheck-green.log` 与 `green-test-raw.log` `diff` 为空。

## A2-A6 手算（从规格独立推导）

记 `P=0x01, Q=0x02, PV=0x04, PF=0x08, EV=0x10`（port 中位定义）。无 P 源时 group 合成
`result=IDLE, reason="group:no-economic", ts_ms=in.clock.ts_ms`，其余 setpoints 为 0（规则 3）。
EV OK 时 `mask |= ev.mask & EV` 且 `ev_limit_kw = ev.ev_limit_kw`，其他字段不动；EV 非 OK 时 final 不变。

- A2（`C4-A2`）：仅 EV，in.ts=777，EV OK mask=EV，ev=50。无 P/Q 源 → IDLE，mask=0，
  p/q/pv/pf=0，ts=777；合并后 mask=0|(EV&EV)=0x10，ev=50。期望 result=IDLE，reason
  `group:no-economic`，mask=0x10，P/Q/PV 位 0，ts=777。观测一致。
- A3（`C4-A3`）：PF OK Q=-3.5 mask=Q → mask=0x02，q=-3.5；EV OK mask=EV，ev=50 → mask=0x12，ev=50；
  无 P 源 → IDLE，P 位 0。期望 mask=0x12，q=-3.5，ev=50，p=0。观测一致，调用序 `QV`。
- A4（`C4-A4`）：经济 OK P|PV，p=20，pv=10，ts=3333。EV 分别 BAD_CONFIG / IDLE，且 EV 缓冲区
  故意写入 P|Q|PV|PF|EV 与 555 等值。按“非 OK 忽略”，final 与无 EV 运行逐字节相同：result=0，
  mask=0x05，p=20，q=0，pv=10，pf=0.90，ev=2，ts=3333。`assert_memory_equal` 通过。
- A5（`C4-A5`）：仅 EV，EV OK mask=P|Q|PV|PF|EV，p=q=pv=555，pf=0.5，ev=50。无 P 源 → IDLE，
  mask=0；合并只取 `0x1F & 0x10 = 0x10`，只写 ev_limit_kw=50。期望 mask=0x10（其他位不出现），
  p/q/pv/pf=0，ev=50。观测一致。
- A6（`C4-A6`）：ev==pf（或 ev==soc）使 5 指针中有两个非 NULL 相同。别名检查先于
  `memset(final)` 与任何 step → BAD_CONFIG，final 哨兵不变，五个计数器全 0，seq 空。观测一致。

## A7 性质（10k 随机）

每轮随机 5 槽 present/absent、随机 rc（6 种）、随机 mask 0..31、随机值、随机 ts；1/8 轮随机选
`i≠j` 制造别名。预言机来自规格：先跑 `ev=NULL` 的 c3 组得到 f4（含每槽调用次数与 seq），再跑含
EV 的组：

- 别名轮：BAD_CONFIG、final 哨兵不变、五槽零调用、seq 空。
- 非别名轮：每槽调用次数与 f4 轮一致；EV 存在时恰调用一次且 seq = f4.seq + `V`；EV OK 时
  mask = f4.mask | (ev.mask & EV)、ev 值取自 EV 输出，其余 result/reason/P/Q/PV/PF/ts 与 f4 相同；
  EV 非 OK 时与 f4 逐字节相同；EV absent 时与 f4 逐字节相同。

结果：10000 轮，aliased=1264，ev_present=4311，0 反例。

## 变异表（A8，红后恢复绿）

| 变异 | 改动 | 期望红 | 观测 | rc | 日志 |
| --- | --- | --- | --- | --- | --- |
| a | EV 合并掩码改为 `EV_LIMIT \| PCS_P` | A5 | `C4-A5 mask=0x11`（期望 0x10）；A5、A7 红 | 2 | `mutation-a.log` |
| b | `group_aliased` 只查前 4 槽（slots[4]，循环 <4） | A6 | `C4-A6 ev==pf seq=SVV rc=0`（应 BAD_CONFIG 且零调用）；A6、A7 红 | 2 | `mutation-b.log` |
| c | EV 非 OK 分支 `memset(final,0,sizeof *final)` | A4 | `C4-A4 ... mask=0x00 result=0`（应与无 EV 运行逐字节相同）；A4、A7 红 | 2 | `mutation-c.log` |
| d | 删除 EV 调用与合并块 | A2 | `C4-A2 seq= mask=0x00`（应调用一次并得 0x10）；A2/A3/A4/A7 红 | 5 | `mutation-d.log` |

每条变异后 `git checkout -- cmd/iems/iems_strategy_group.c` 恢复，重建后 18/18 绿
（`post-mutation-green.log`）。

## 守卫（A9，rc 全 0）

| 守卫 | rc | 日志 |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `guard-check_no_dynamic_memory.log` |
| `check_stack_usage.py --root .` | 0 | `guard-check_stack_usage.log` |
| `check_alloc_null.py --root .` | 0 | `guard-check_alloc_null.log` |
| `check_component_boundary.py --root .` | 0 | `guard-check_component_boundary.log` |
| `check_plane_isolation.py --root .` | 0 | `guard-check_plane_isolation.log` |
| `check_open_closed_plugins.py --root .` | 0 | `guard-check_open_closed_plugins.log` |

守卫原始结语（日志保留完整输出）：`No new violations` / `No violations` / `clean`（OCP 同为
`No new violations`）。

## 兼容性与范围

- 现有调用方（`iems_microgrid_coordinator.c`、`tests/test_iems_coordinator_strategies.c`）全部用指定
  初始化器，未列出的新字段按 C 语义为 NULL；`iems_app_lib` 全量构建 rc=0，无需改其他模块。
- 测试 diff 仅新增（313 行，0 行删除），既有 12 个用例的输入与期望未动。
- 改动范围仅 `cmd/iems/iems_strategy_group.{h,c}` 与新增测试；未动 port 与任何策略。
- 非目标（未做）：不接 coordinator/配置；不改 EV 适配器；不做 v3 轨迹对拍。
- 构建启用 `COVERAGE=ON`，恢复变异后重建时 gcov 打印一次 `.gcda timestamp` 警告，非测试失败，
  测试进程 rc=0。

## 工件路径

- 证据目录 `/tmp/p5-03d-c4-verify/`（构建、ctest、raw、变异、守卫日志）。
- 代码 `/tmp/iems-p5-03d-c4/wt/cmd/iems/iems_strategy_group.{h,c}`，测试
  `/tmp/iems-p5-03d-c4/wt/tests/test_iems_strategy_group.c`。
