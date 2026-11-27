# P5-03d-c3 验证记录：策略组仲裁 `iems_strategy_group_step`

- 单元：P5-03d-c3（策略组编排，纯模块）
- ticket：`/home/edge/migration/p5-03d-c3-strategy-group-step-2026-11-27.md`
- 分支：`worktree-P5-03d-c3`
- 基线：`feat/iems` `58c2998b`
- worktree：`/tmp/iems-p5-03d-c3/wt`
- 红 SHA：`484767b2`（测试 + stub）
- 绿 SHA：`2ff3be43`（实现）
- 证据日志：`/tmp/p5-03d-c3-verify/`

## 变更文件

```
cmd/iems/iems_strategy_port.h       新增 187 行（契约 §4.2 数据形状）
cmd/iems/iems_strategy_group.h      新增  60 行（组结构 + step 声明 + 顺序说明）
cmd/iems/iems_strategy_group.c      新增  73 行（唯一实现文件）
tests/test_iems_strategy_group.c    新增 525 行（A1-A8 + 确定性）
cmd/iems/CMakeLists.txt             +1（注册 iems_app_lib）
tests/CMakeLists.txt                +4（注册 test_iems_strategy_group）
```

`git diff --stat 58c2998b..HEAD`：6 files changed, 850 insertions(+)。

## 五栏规格到实现的映射

| 规格 | 实现位置 |
| --- | --- |
| 业务规则 1 固定顺序 | `iems_strategy_group_step` 内的单一顺序：soc → economic → anti_rev → pf |
| 规则 2 SOC OK 覆盖 P，跳过 econ/anti，PF 仍跑 | SOC 分支只填 `chosen`，不 `return`；PF 合并在函数尾部 |
| 规则 3 SOC 非 OK 忽略输出；无经济 → IDLE/全零/`group:no-economic` | 局部 `keep` 只在 OK 时采用；`!have_p` 分支写 IDLE + 静态 reason + `clock.ts_ms` |
| 规则 4 经济非 OK → 取 eco，anti 不调，PF 照跑 | `if (eco_rc != OK) chosen = eco;` 后不进入 anti 分支 |
| 规则 5 经济 OK → `limited = *in; desired = &eco.setpoints`；anti OK 取 env 否则取 eco；anti 缺失取 eco | anti 分支按 `ops->step` 返回码选择 `env` / `eco` |
| 规则 6 PF 存在即调用，OK 时只合并 `valid_mask & OUT_PCS_Q` 与 `pcs_q_kvar` | 函数尾部 `|=` 仅 Q 位 + 单字段赋值 |
| 规则 7 入口清零；静态 reason；ts 取最终 P 或 clock | `memset(final,...)` 入口；字面量 `"group:no-economic"`；`final->setpoints.ts_ms = in->clock.ts_ms` 仅在无 P 输出时 |
| 规则 8 NULL → BAD_CONFIG，不写 final，不调用 | 函数第一行三指针检查，早于任何 `memset`/调用 |
| 规则 9 纯/确定 | 无 IO/时钟/全局/分配（下方 grep）；doubles 固定输出下两次调用 final 相同（A9 用例） |

与契约 §4.7 草图的差异（ticket 明确要求的修正）：草图在 SOC OK 时 `return`，跳过 PF；本实现 SOC OK 后继续调用 PF 并只合并 Q。草图用 `env.result` 判断 anti 是否 OK，本实现按业务规则 5「`anti_rev` 返回 OK」使用 `step` 的返回码（ticket 数据形状也注明「`step` 返回非 OK 时输出仍可能被写；组只按规格决定是否采用」）。A3 用例专门固定该差异：anti 返回码 `INTERNAL_FAULT`、输出 `result=OK` 时，final 必须取 eco。

## 验收命令与原始输出

全部命令在 `/tmp/iems-p5-03d-c3/wt` 下执行；build 目录在 worktree 内；构建 `-j2`。

### 配置

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
...
-- Configuring done (4.5s)
-- Generating done (2.4s)
-- Build files have been written to: /tmp/iems-p5-03d-c3/wt/build
rc=0
```

### 红（stub）

```
$ cmake --build build --target test_iems_strategy_group -j2   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_group' --output-on-failure
ctest rc=8

Test project /tmp/iems-p5-03d-c3/wt/build
    Start 139: test_iems_strategy_group
1/1 Test #139: test_iems_strategy_group .........***Failed    0.00 sec
[==========] tests: Running 9 test(s).
[ RUN      ] test_a1_soc_override
A1 seq= rc=3 result=0 mask=0x00 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=0.0 ts=0 reason=(null)
[  ERROR   ] --- 3 != 0
[  FAILED  ] test_a1_soc_override
[ RUN      ] test_a2_soc_non_ok
[  ERROR   ] --- 3 != 0
[  FAILED  ] test_a2_soc_non_ok
[ RUN      ] test_a3_anti_non_ok
[  ERROR   ] --- 3 != 0
[  FAILED  ] test_a3_anti_non_ok
[ RUN      ] test_a4_economic_non_ok
[  ERROR   ] --- 3 != 4
[  FAILED  ] test_a4_economic_non_ok
[ RUN      ] test_a5_no_economic
[  ERROR   ] --- 3 != 1
[  FAILED  ] test_a5_no_economic
[ RUN      ] test_a6_pf_non_ok
[  ERROR   ] --- 3 != 0
[  FAILED  ] test_a6_pf_non_ok
[ RUN      ] test_a7_pf_whole_mask
[  ERROR   ] --- 3 != 0
[  FAILED  ] test_a7_pf_whole_mask
[ RUN      ] test_a8_null_args
A8 seq= (all BAD_CONFIG, no calls)
[       OK ] test_a8_null_args
[ RUN      ] test_determinism
[  ERROR   ] --- 3 != 0
[  FAILED  ] test_determinism
[==========] tests: 9 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 8 test(s), listed below:
[  FAILED  ] test_a1_soc_override
[  FAILED  ] test_a2_soc_non_ok
[  FAILED  ] test_a3_anti_non_ok
[  FAILED  ] test_a4_economic_non_ok
[  FAILED  ] test_a5_no_economic
[  FAILED  ] test_a6_pf_non_ok
[  FAILED  ] test_a7_pf_whole_mask
[  FAILED  ] test_determinism

0% tests passed, 1 tests failed out of 1
```

A8 在 stub 下也通过：stub 只满足「NULL → BAD_CONFIG、不写 final、不调用」这一条契约，正是红阶段唯一应绿的用例。

### 绿

```
$ cmake --build build --target test_iems_strategy_group -j2
[3/3] Linking C executable tests/test_iems_strategy_group          # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_group' --output-on-failure
Test project /tmp/iems-p5-03d-c3/wt/build
    Start 139: test_iems_strategy_group
1/1 Test #139: test_iems_strategy_group .........   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1
rc=0
```

直接运行测试二进制拿到逐用例的调用序列与最终值：

```
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_strategy_group   # rc=0
A1 seq=SQ rc=0 result=0 mask=0x07 p=50.0 q=12.5 pv=30.0 pf=0.95 ev=7.0 ts=1111 reason=soc:keep
A2 seq=SEAQ rc=0 result=0 mask=0x07 p=33.0 q=6.5 pv=20.0 pf=0.97 ev=2.0 ts=4444 reason=anti:cap
A3 seq=EAQ rc=0 result=0 mask=0x03 p=41.0 q=4.0 pv=0.0 pf=0.92 ev=0.0 ts=3333 reason=eco:run
A4 seq=EQ rc=4 result=4 mask=0x03 p=12.0 q=3.0 pv=0.0 pf=0.00 ev=0.0 ts=3333 reason=eco:fault
A5a seq= rc=1 result=1 mask=0x00 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=0.0 ts=777 reason=group:no-economic
A5b seq=Q rc=1 result=1 mask=0x02 p=0.0 q=5.0 pv=0.0 pf=0.00 ev=0.0 ts=777 reason=group:no-economic
A6 seq=EQ rc=0 result=0 mask=0x01 p=20.0 q=0.0 pv=0.0 pf=0.90 ev=0.0 ts=3333 reason=eco:run
A7 seq=EQ rc=0 result=0 mask=0x03 p=20.0 q=8.0 pv=10.0 pf=0.90 ev=2.0 ts=3333 reason=eco:run
A8 seq= (all BAD_CONFIG, no calls)
determinism seq=EAQEAQ reason=anti:cap
[==========] tests: 9 test(s) run.
[  PASSED  ] 9 test(s).
```

### 五守卫

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .    # rc=0
✅ [ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
$ python3 ci/scripts/check_stack_usage.py --root .          # rc=0
✅ [STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
$ python3 ci/scripts/check_alloc_null.py --root .           # rc=0
✅ [ALLOC_NULL_GUARD] No violations.
$ python3 ci/scripts/check_component_boundary.py --root .   # rc=0
✅ [COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
$ python3 ci/scripts/check_plane_isolation.py --root .      # rc=0
✅ [PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
```

纯度抽查：

```
$ grep -nE "malloc|calloc|realloc|strdup|clock_gettime|time\(|getenv|^static |static [a-zA-Z_].*=" cmd/iems/iems_strategy_group.c
purity grep: no allocation/clock/global matches
```

## 独立预期推导（来自规格，不是来自实现）

预期值在实现之前写进测试，来源是 ticket 五栏规格，不是跑实现反推。以下给 verifier 两条可独立复算的推导。

### A1：SOC OK 的调用序列与掩码

前提（测试 setup，与规格无关的任意取值）：soc 输出 `mask=P|PV, p=50, q=-9, pv=30, pf=0.95, ev=7, ts=1111, reason=soc:keep`；PF 输出 `mask=P|Q|PV|EV, q=12.5, p/pv/ev=999, pf=0.5, ts=4444`。

1. 业务规则 2：SOC 返回 OK → final 的 P 通道取 soc 的 result/setpoints/reason。
2. 不变量 3：经济与防逆流调用 0 次，PF 调用 1 次。测试断言 `eco.calls==0, anti.calls==0, pf.calls==1`，调用序列 `SQ`。
3. 业务规则 6：PF OK 时只合并 `q.valid_mask & OUT_PCS_Q`（= `Q`）和 `q.pcs_q_kvar`（= 12.5）。
   最终掩码 = `P|PV` ∪ `Q` = `0b00111` = `0x07`；`p=50, pv=30, pf=0.95, ev=7, ts=1111` 全部保持 soc 值；`q` 从 -9 变成 12.5。
4. 若整掩码覆盖（变异 c），掩码会是 `0x17`；若恢复草图早退（变异 a），序列是 `S`、q 保持 -9、掩码 `0x05`。两者均被 A1 判红。

### A7：Q 通道与 P/PV/EV 正交

前提：eco 输出 `mask=P, p=20, pv=10, pf=0.90, ev=2, ts=3333`；PF 输出 `mask=P|Q|PV|EV, p=555, q=8, pv=555, pf=0.5, ev=555, ts=4444`。

业务规则 6 只允许合并 `valid_mask & OUT_PCS_Q`（= `Q`）与 `pcs_q_kvar`（= 8）。所以 final 掩码 = `P|Q` = `0x03`，`p=20, pv=10, pf=0.90, ev=2, ts=3333`。任何「PF 整结构/整掩码覆盖」都会把 `PV|EV` 加入掩码或改写 P 值，A7 判红。

### 其余用例的可观察契约

| 用例 | 规格来源 | 断言的可观察值 |
| --- | --- | --- |
| A2 | 规则 3/5/6，不变量「anti 的 desired 指向本拍经济输出」 | soc 非 OK 输出被丢弃；序列 `SEAQ`；anti 在调用时看到 `in->desired == &eco_output.setpoints`；final = env（p=33, pv=20, reason=anti:cap）+ PF 的 Q=6.5 |
| A3 | 规则 5/6 | anti 返回码非 OK（输出字段却写 OK）→ final = eco（p=41, pv=0, reason=eco:run），Q 仍合并 |
| A4 | 规则 4/6 | final result = eco 的 `INPUT_FAULT`；anti 调用 0；PF 调用 1；Q 合并；序列 `EQ` |
| A5 | 规则 3/6/7 | 无经济 → `IDLE`、掩码 0、所有功率 0、`ts = in.clock.ts_ms = 777`（不是 PF 的 4444）、reason 静态 `group:no-economic`；仅 PF 时 Q 位与 5.0 仍合并 |
| A6 | 规则 6，不变量 2 | PF 非 OK → Q 位不置、`pcs_q_kvar` 保持 echo 的 0；P result/reason 不变 |
| A8 | 规则 8 | `g/in/final` 任一 NULL → `BAD_CONFIG`，final 哨兵字节不变，doubles 调用 0 |
| 确定性 | 规则 9 | 同一输入与同一组策略输出，两次调用的 final 逐字段相同，调用序列 `EAQEAQ` |

## 变异记录（A9，4 条 > 要求的 3 条）

每条：改提交绿文件 → 重建 → focused ctest → 记录红 → `git checkout --` 恢复 → 重建复绿。日志 `/tmp/p5-03d-c3-verify/mutation-*.log`。

| # | 变异 | 红 rc | 红用例与关键断言 | 恢复绿 |
| --- | --- | --- | --- | --- |
| a | 恢复 §4.7 草图早退：SOC OK 时 `*final = keep; return OK;` 跳过 PF | 8 | `test_a1_soc_override`：`A1 seq=S ... mask=0x05 ... 5 != 7`（PF 0 次、Q 未合并） | rc=0 |
| b | 经济返回非 OK 时仍调用 anti_rev | 8 | `test_a4_economic_non_ok`：`A4 seq=EAQ ... 1 != 0`（anti.calls 1） | rc=0 |
| c | PF 合并整掩码：`\|= q.setpoints.valid_mask` | 8 | `test_a1_soc_override`：`mask=0x17 ... 23 != 7`；`test_a7_pf_whole_mask`：`mask=0x17 ... 23 != 3` | rc=0 |
| d | anti 返回码非 OK 但 `env.result == OK` 时仍采用 env | 8 | `test_a3_anti_non_ok`：`... reason=anti:ignored`，`"anti:ignored" != "eco:run"`（p=99 来自被忽略的 env） | rc=0 |

恢复后：`ctest rc=0, 100% tests passed`，HEAD `2ff3be43`。

## 偏离与解释（verifier 需裁决）

1. **reason 词表残差（规格内部张力，未静默改写）。** 可观测输出列出 `group:soc-override`、`group:economic`、`group:anti-reverse`、`group:no-economic`、`group:bad-input` 五个仲裁字符串。但业务规则 2/4/5 明确要求 final 取所选策略输出的 `reason`，A1 也写明「result/reason 来自 soc」；只有规则 3 显式给组自己分配的字符串（`group:no-economic`）。本实现按规则 2/3/4/5 执行：采用策略时传播其 reason，仅无经济时用 `group:no-economic`；其余四个字符串没有任何规则指定写入点（`group:bad-input` 在规则 8 下也无处可写，因为 final 不许写）。若产品意图是 final.reason 恒为组标签，需要改规则 2/4/5 与 A1/A2/A3/A4；本切片没有擅自选这一读法。
2. **anti 采用判据用返回码而非输出的 `result` 字段。** 依据业务规则 5 的「返回 OK」与 ticket 数据形状「step 返回非 OK 时输出仍可能被写」。契约 §4.7 草图用的是 `env.result`，与规则字面不一致；A3 用例固定本实现的选择。
3. **策略实例前置条件。** 组只把 NULL 指针视为「不存在」；非 NULL 策略必须带 `ops` 与 `ops->step`（port 契约的前置条件），组不做运行时校验。规则 8 只把 `g/in/final` NULL 定义为 bad input。
4. **组结构不含 EV 字段**（ticket 允许：不含或含 NULL 但不调用）。本实现不含。
5. **未使用字段的解释。** 采用某策略时整份 `setpoints` 被复制（规则 2/4/5「取 setpoints」），所以 final 中该策略自己写了的非 P 位（如 PV/EV）会原样出现；组的额外写入只有 Q 合并与无 P 时的 `ts_ms`。入口 `memset` 保证未被任何策略写入的字节为 0。
6. **diff 规模。** `58c2998b..HEAD` 共 850 行新增（实现 73 + 组头 60 + port 契约头 187 + 测试 525 + CMake 5），超过 ticket 的「预期 <500 行」。ticket 的补救是「进 `feat/iems` 前补 `/interrogate`」，本 handback 上报，未自行运行对抗评审。port 头是契约 §4.2 的逐类型落地，测试行数主要来自 9 个用例的显式期望值与调用序列断言。
7. **A5「全零 setpoints」与规则 7 的 ts。** A5 写「全零」，规则 7 写「无 P 输出时 `ts_ms` 取 `in->clock.ts_ms`」。本实现按更具体的规则 7：无 P 时除 `ts_ms` 外全零，`ts_ms` 取时钟（A5 断言 `ts=777` 而非 PF 的 4444）。若 verifier 认为「全零」包含 `ts_ms`，需要撤回规则 7 的该句。

## 残余

- 无具体策略实现（TOU/需量/PF/SOC/EV/PV）、无 EV 合并、不接 coordinator/main/app host（ticket 非目标）。
- 无 v3 轨迹 oracle；本单元是纯编排，验证口径为规格推导的调用序列/通道正交/边界。
- 按指令未跑全量 ctest、arch gates、ASAN、fanalyzer；五守卫已跑且 rc=0。
- 未 push、未合并；仅在 `worktree-P5-03d-c3` 上两个本地提交。

## Post-interrogation fix (2026-11-27)

Two adversaries found one real defect and one misuse precondition:
- CONFIRMED: a contract-compliant failing economic leaves `out` untouched, so `out.result == OK`; the group adopted that buffer and returned OK, hiding INPUT_FAULT. Fix: carry the step return code and ignore any written setpoints/reason. Repro: /tmp/iems-interrogate-p5-03d-c3-a/wt/tests/repro_econ_nonok_rc.c (before: group_rc=0; after: group_rc=4).
- Aliased slots called one instance twice, breaking "each strategy at most once". Fix: reject aliased group pointers with BAD_CONFIG before any call.
- The A4 test double wrote `out` on non-OK (contract §4.3 forbids it), which masked the defect. A4 now uses a compliant double; A4b pins the non-compliant failure (written target ignored).
- A5c pins anti-without-economic; A8b pins alias rejection.
- Mutations: revert the rc carry -> A4/A4b red; remove the alias check -> A8b red; both restore green. Logs /tmp/p5-03d-c3-verify/mutation-*-2.log.
- The stale 6/850 stat earlier in this file predates the evidence commit; `git diff --stat 58c2998b..HEAD` is the truth.
