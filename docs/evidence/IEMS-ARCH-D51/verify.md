# IEMS-ARCH-D51 消防三级倒计时验证（2026-11-30）

基线 `2753d7e8`。worktree `/tmp/iems-arch-d51/wt`，分支 `worktree-IEMS-ARCH-D51`。规格来源 `/home/edge/migration/iems-arch-d51-fire-countdown-2026-11-30.md`（五栏：业务规则、不变量、可观测输出、验收判据、非目标）。来源债务 `docs/architecture/00-debt-register.md:118`（D-51）。

## 结论

VERIFIED。三级事件进入后立即分断高压断路器，`is_gas_released` 保持 false；`release_countdown_s` 每拍按 `dt_s` 递减，到 0 才置喷放。2、1、Normal 级重置 30 秒并清除喷放标志。聚焦测试 `test_iems_advanced_delivery` 红后绿，5 条变异全部变红并已恢复。

改动文件：

- `cmd/iems/iems_fire_safety_interlock.c`：实现递减与释放门控，Stage 2/1 重置倒计时。
- `cmd/iems/iems_fire_safety_interlock.h`：`release_countdown_s` 由 `uint32_t` 改为 `double`，以累积 100ms 步长。
- `tests/test_iems_advanced_delivery.c`：原立即喷放 pin 改为倒计时断言，新增 `test_iems_fire_safety_release_countdown`。

## 独立手算（期望值由规格推导，不取自实现输出）

- `dt_s=1.0`：第 n 拍前剩余 `30-(n-1)` 秒。29 拍后剩 1.0 秒，第 29 拍仍在递减，false；第 30 拍 `1.0 - 1.0 = 0`，true。
- `dt_s=0.1`：299 拍消耗 `299*0.1 = 29.9` 秒，剩 `0.1` 秒，false；第 300 拍消耗 `0.1`，剩 `0`，true。
- `dt_s<=0`：规格要求沿用 0.1 秒步长。第一拍 `30-0.1=29.9`，第二拍 `29.8`，均 false。
- Stage 2 中途出现：喷放 false，倒计时回 30。

## 红先

测试 commit `9fdff847`。命令：

```
cd /tmp/iems-arch-d51/wt
PYTHONDONTWRITEBYTECODE=1 cmake --build build --target test_iems_advanced_delivery -j"$(nproc)"
./build/tests/test_iems_advanced_delivery
```

旧实现原始输出（rc=2）：

```
[ RUN      ] test_iems_fire_safety_3_stages
[  ERROR   ] --- fire.is_gas_released is not false
[   LINE   ] --- /tmp/iems-arch-d51/wt/tests/test_iems_advanced_delivery.c:94: error: Failure!
[  FAILED  ] test_iems_fire_safety_3_stages
[ RUN      ] test_iems_fire_safety_release_countdown
[  ERROR   ] --- fire.is_gas_released is not false
[   LINE   ] --- /tmp/iems-arch-d51/wt/tests/test_iems_advanced_delivery.c:117: error: Failure!
[  FAILED  ] test_iems_fire_safety_release_countdown
 2 FAILED TEST(S)
```

两个失败点都是旧实现“空倒计时分支后立即置 `is_gas_released=true`”。

## 绿后

修复 commit `2ce8279e`。同一命令原始输出（rc=0）：

```
[==========] tests: Running 4 test(s).
[ RUN      ] test_iems_multi_pcs_load_sharing
[       OK ] test_iems_multi_pcs_load_sharing
[ RUN      ] test_iems_fire_safety_3_stages
[       OK ] test_iems_fire_safety_3_stages
[ RUN      ] test_iems_fire_safety_release_countdown
[       OK ] test_iems_fire_safety_release_countdown
[ RUN      ] test_iems_site_commissioning_preflight
[       OK ] test_iems_site_commissioning_preflight
[==========] tests: 4 test(s) run.
[  PASSED  ] 4 test(s).
```

变异恢复后重跑同一命令，`4 test(s)` 全绿，rc=0。

## 结构体布局不变证明

`uint32_t` 是该结构最后一个成员，偏移 40 且 8 字节对齐；改为 `double` 后偏移与总大小不变。用 `git show 2753d7e8:cmd/iems/iems_fire_safety_interlock.h` 与当前头分别编译 `sizeof`/`offsetof` 探针：

```
OLD (uint32_t):
sizeof=48
co=0 h2=8 temp=16 smoke=24 water=25 stage=28 alarm=32 fan=33 damper=34 pcs=35 hv=36 gas=37 countdown=40
NEW (double):
sizeof=48
co=0 h2=8 temp=16 smoke=24 water=25 stage=28 alarm=32 fan=33 damper=34 pcs=35 hv=36 gas=37 countdown=40
```

## 变异表（每条红后恢复）

恢复方式：每条变异后 `git checkout -- cmd/iems/iems_fire_safety_interlock.c`，再增量重建运行。最终恢复后整组测试全绿（见上节）。

| # | 变异 | 预期失败点 | 实测 rc | 原始输出关键行 |
| --- | --- | --- | --- | --- |
| 1 | 删除递减，直接置喷放 | 进入三级即喷放 | 2 | `fire.is_gas_released is not false`，`test.c:94`、`:117` |
| 2 | 30 改成 0 | Stage 2 倒计时与首拍喷放 | 2 | `fabs(fire.release_countdown_s - 30.0) < 1e-9 is not true`，`test.c:86`；`is_gas_released is not false`，`:117` |
| 3 | Stage 3 每拍重新武装 30 | 倒计时永不归零 | 2 | `fire.is_gas_released is not true`，`test.c:103`、`:120` |
| 4 | 忽略 `dt_s`，固定 1 秒 | 0.1 秒步长下第 30 拍提前喷放 | 2 | `fabs(fire.release_countdown_s - 29.9) < 1e-9 is not true`，`test.c:95`、`:137` |
| 5 | Stage 2 不重置倒计时 | 回 30 失败 | 1 | `fabs(fire.release_countdown_s - 30.0) < 1e-9 is not true`，`test.c:131` |

## 守卫 rc

在 worktree 根执行 `PYTHONDONTWRITEBYTECODE=1 python3 ci/scripts/<guard>.py --root .`：

| 守卫 | rc |
| --- | --- |
| check_no_dynamic_memory | 0 |
| check_stack_usage | 0 |
| check_alloc_null | 0 |
| check_component_boundary | 0 |
| check_plane_isolation | 0 |
| check_open_closed_plugins | 0 |

## 残余风险

- 规格写“不改结构体布局”。本改动的 `sizeof` 与全部成员偏移不变（上节探针），但 `release_countdown_s` 的字段类型由 `uint32_t` 改为 `double`。若评审把“布局”理解为连字段类型也不得改，需要评审人裁决。
- 释放边界用 `remaining > step` 判断，依赖 IEEE754 双精度减法。当前 gcc/x86-64 下 300 拍精确释放；若未来启用 x87 超精度或 `-ffast-math`，边界可能偏移一拍。
- Stage 1 与 Normal 的重置已实现，测试只断言 Stage 2 重置；Normal 重置原有代码已覆盖初始化路径。
- interlock 仍未接入产品 tick（本单非目标，D-44），修复在接线前是潜伏行为。
- 按要求只跑聚焦目标，未跑全量 ctest 与全量电池；未新增文件，未使用 `/dev/shm`。
- 构建使用主仓库 `.venv` 只读执行（`PYTHONDONTWRITEBYTECODE=1`），未写入主仓库。
