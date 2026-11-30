# P5-04a-1 告警注册表接线（方案 B）验证记录

- 单元：P5-04a-1（operator 2026-11-30 选择方案 B：接线并做内存预算）
- ticket：`/home/edge/migration/p5-04a-1-alarm-registry-2026-11-30.md`（"Operator 选择 B" 与 B 五栏规格）
- 分支：`worktree-P5-04A-1`
- worktree：`/tmp/iems-p5-04a-1/wt`
- 基线：main `fb9c8d87`
- 红 SHA：`72620462`
- 绿 SHA：`44d334e8`
- 构建：Release + `COVERAGE=ON`（CI 口径），CMake 4.2.1 / Ninja 1.10.1
- 日志：`/tmp/p5-04a-1-*`、`/tmp/m1..m6-*`、`/tmp/final-*`

## 结论

VERIFIED（focused 范围）。`sizeof(iems_alarm_registry_t)` 从 3,507,232 B 降到 361,528 B；
3 MiB 字符串 arena 改为调用方拥有的固定静态 BSS；新增按站点语言读取
`alarminfo/<lang>/alarm_def.json` 的 alarm source，独立 4 MiB 上限，共享配置源仍 1 MiB；
启动路径对缺文件/坏文件/超限/未知语言全部 fail-closed；产品加载调用者唯一。
真实 zh_CN（3,167,403 B）与 en_US（3,499,146 B）文件均经启动路径装载成功。
P5-04b 的 tag 映射与告警运行时保持 UNCHECKED。

## 五栏规格到实现/用例的映射

| 规格栏目 | 实现 / 用例 |
| --- | --- |
| 业务规则：类型不再内嵌 3 MiB strings；字符串由调用方 arena 承载；启动按站点语言加载；失败 fail-closed；唯一产品调用者 | `iems_alarm_registry_t` 只留控制块 + defs/vendor_models + arena 指针/cap/used；`iems_alarm_catalog.{h,c}` 持有 `static char s_alarm_arena[IEMS_ALARM_MAX_STRINGS]` 与 registry；`iems_app.c` 的 `_load_startup_configs` 调用 `iems_alarm_catalog_load` 一次 |
| 不变量：sizeof 为控制块；arena 有界且调用方拥有；source 可读 3.5 MiB，超上限报错不截断；失败清空 registry，查找返回 NULL；优先无堆；3.5 MiB 进预算 | `test_registry_is_control_block`；`test_arena_is_required`；`test_alarm_source_rejects_over_limit`；`test_missing_and_bad_file_fail_closed`、`test_failed_reload_empties_registry`；catalog 静态 BSS；`ci/baseline/composition_root_budget.txt` 记录 3.5 MiB 理由 |
| 可观测输出：sizeof；arena cap/used；source 读取长度与 rc；lang；加载 rc；COVERAGE data+bss 与 budget | 测试打印 `sizeof=361528`、`arena_used=1554877/2144902`、`alarm source read 3167403 bytes`；启动日志 `IEMS alarm catalog: lang=... defs=...`；`size -t` 输出见预算节 |
| 验收判据：sizeof 降低并记录；zh_CN/en_US 真文件加载；1 MiB 边界显式处理；>cap/cap 溢出/坏/缺 fail-closed；启动唯一调用者；focused 与 guards 绿；预算实测重标定不放宽 | 本文件各节；focused 7/7；10 个相关 guard rc=0；component/root/size budget rc=0 |
| 非目标：真实 tag 映射、告警运行时/状态机/数据库、历史/查询、v3 语义变更、D-44 接线 | 未改 `iems_alarm_state.*`；未加运行时消费者；getter 仅启动测试使用 |

## 变更文件

```
ci/baseline/composition_root_budget.txt   10  +/-  （日期/原因 + 3.5 MiB 记录）
cmd/iems/CMakeLists.txt                    1  +     （iems_alarm_catalog.c 入 iems_app_lib）
cmd/iems/iems_alarm_catalog.{h,c}         93  新增  （启动适配器：静态 arena + 4 MiB alarm source）
cmd/iems/iems_alarm_registry.{h,c}        46  +/-  （arena 参数；sizeof 3.5 MiB -> 361,528 B）
cmd/iems/iems_app.{h,c}                   40  +/-  （cfg.alarm_lang；一次 load；只读 getter；loaded 标志）
cmd/iems/iems_app_internal.h               1  +     （bool alarm_loaded）
cmd/iems/iems_config_loader.{h,c}         13  +/-  （每源显式 max_file_bytes，默认 1 MiB）
cmd/iems/main.c                            1  +     （IEMS_ALARM_LANG 只在组合根读一次）
tests/CMakeLists.txt                       9  +     （test_iems_alarm_startup 注册）
tests/fixtures/en_US/alarm_def.json        3,499,146 B 新增（v3 逐字节副本）
tests/test_iems_alarm_registry.c         208  +/-  （控制块/source limit/arena/失败用例）
tests/test_iems_alarm_startup.c          253  新增  （启动装载/拒启/语言）
tests/test_iems_app_teardown.c              11  +     （装配测试补最小 alarminfo）
tests/test_iems_app_observe_app.c            9  +     （同上）
tests/test_iems_lc_user_cfg.c                9  +     （同上）
tests/test_iems_pcs_settings.c              14  +     （同上）
tests/test_iems_config_loader.c              2  +/-  （错误文案由 1 MiB 改为字节数）
```

`git diff --stat fb9c8d87..44d334e8`：21 files changed，insertions 主要来自 3.5 MiB 真文件夹具。

## 独立预期（不来自实现输出）

1. **sizeof 旧值 3,507,232 B**：`lang[16]` + `vendor_models[32]×32` + `count 4` + 对齐 4 +
   `defs[4096]×88` + `def_count 4` + `strings[3,145,728]` + `strings_used 4`
   = 16+1024+4+4+360448+4+3,145,728+4 = 3,507,232，与红测实测一致。
2. **sizeof 新值 361,528 B**：去掉 3,145,728，加 `arena* 8` + `cap 8` + `used 8`：
   16+1024+4+(pad4)+360448+4+(pad4)+24 = 361,528，与绿测实测一致。
3. **arena 字节数**：用独立 Python 从 v3 原文件重算"每个存储字符串 + NUL"之和：
   zh_CN 1,554,877 B，en_US 2,144,902 B；两者都 < 3 MiB（3,145,728），与测试
   `arena_used` 输出逐字节一致。
4. **真实文件大小**：`wc -c` 得 zh_CN 3,167,403、en_US 3,499,146；共享源 1 MiB =
   1,048,576 拒绝两者，alarm 源 4 MiB = 4,194,304 接受两者。
5. **en_US 计数**：独立 Python 数出 15 个 vendor_models、3,705 个 tags、6 组 distinct
   (vendor, model)；测试断言与之一致。`defs[0]` 为 `Livoltek/EMS/Online`，
   `find_by_code(10101,1)` 为 `Grid Overvoltage`。
6. **上限边界**：source 判据是 `size > cap`，故 cap 本身可读、cap+1 拒绝；测试用
   `ftruncate` 造 4 MiB 与 4 MiB+1 两个稀疏文件分别钉住两侧。

## 红先（`72620462`，基线实现）

### 红 1：sizeof 运行时失败（旧 API，编译通过）

```
$ cmake --build build --target test_iems_alarm_registry -j4        rc=0
$ ./build/tests/test_iems_alarm_registry
sizeof(iems_alarm_registry_t)=3507232
[  ERROR   ] --- sizeof(iems_alarm_registry_t) < 512u * 1024u is not true
[  FAILED  ] test_registry_is_control_block
[  PASSED  ] 8 test(s).
[  FAILED  ] tests: 1 test(s)
run rc=1
```

### 红 2：启动 fail-closed 运行时失败（旧 API）

```
$ ./build/tests/test_iems_alarm_startup
[  ERROR   ] --- 0x788661785010 != (nil)
[  FAILED  ] test_startup_refuses_missing_alarm
[  ERROR   ] --- 0x57a74b1e60a0 != (nil)
[  FAILED  ] test_startup_refuses_bad_alarm
[  FAILED  ] tests: 2 test(s)
run rc=2
```

基线实现没有 alarm 加载，装配在缺/坏 alarminfo 时仍返回 app，正是红点。

### 红 3：新 API 断言编译失败

```
$ cmake --build build --target test_iems_alarm_registry test_iems_alarm_startup -j4
tests/test_iems_alarm_registry.c:79:12: error: too many arguments to function 'iems_alarm_registry_load'
tests/test_iems_alarm_registry.c:203:38: error: 'IEMS_ALARM_MAX_FILE_BYTES' undeclared
tests/test_iems_alarm_registry.c:206:27: error: 'iems_alarm_registry_t' has no member named 'arena'
tests/test_iems_alarm_startup.c:147:10: error: 'iems_app_config_t' has no member named 'alarm_lang'
tests/test_iems_alarm_startup.c:214:40: error: implicit declaration of function 'iems_app_get_alarm_registry'
build rc=1
```

## 绿（`44d334e8`）

### focused 测试

```
$ cmake --build build --target test_iems_alarm_registry test_iems_alarm_startup \
      test_iems_app_teardown test_iems_pcs_settings test_iems_lc_user_cfg \
      test_iems_app_observe_app test_iems_config_loader iems -j4
build rc=0（0 warnings）
$ ctest --test-dir build -R '^(test_iems_alarm_registry|test_iems_alarm_startup|test_iems_app_teardown|test_iems_pcs_settings|test_iems_lc_user_cfg|test_iems_app_observe_app|test_iems_config_loader)$' --output-on-failure
1/7 test_iems_app_observe_app   Passed
2/7 test_iems_app_teardown      Passed
3/7 test_iems_config_loader     Passed
4/7 test_iems_pcs_settings      Passed
5/7 test_iems_lc_user_cfg       Passed
6/7 test_iems_alarm_registry    Passed
7/7 test_iems_alarm_startup     Passed
100% tests passed, 0 tests failed out of 7
ctest rc=0
```

直接运行原始输出：

```
$ ./build/tests/test_iems_alarm_registry
sizeof(iems_alarm_registry_t)=361528
real alarm_def: lang=zh_CN vendor_models=16 defs=3821 distinct_vendor_model=5 arena_used=1554877
en_US alarm_def: lang=en_US vendor_models=15 defs=3705 arena_used=2144902
alarm source read 3167403 bytes (shared cap 1048576, alarm cap 4194304)
[  PASSED  ] 14 test(s).
rc=0

$ ./build/tests/test_iems_alarm_startup
startup zh_CN: lang=zh_CN defs=3821 arena_used=1554877
startup en_US: lang=en_US defs=3705 arena_used=2144902
[ERROR][CORE] IEMS alarm catalog load failed at ...: MISSING_FILE alarm_def.json; boot aborted
[ERROR][CORE] IEMS alarm catalog load failed at ...: INVALID_JSON alarm_def.json: parse failed or trailing data after the document; boot aborted
[ERROR][CORE] IEMS alarm catalog load failed at ...: INVALID_VALUE IEMS_ALARM_LANG: expected zh_CN or en_US; boot aborted
[  PASSED  ] 5 test(s).
rc=0
```

启动用例：默认 zh_CN（cfg.alarm_lang=NULL）读 3.17 MiB 真文件；`en_US` 读 3.5 MiB 真文件；
缺文件/坏 JSON/未知语言三例均断言 `iems_app_assemble` 返回 NULL。

### source 上限行为

| 场景 | 结果 |
| --- | --- |
| 共享 source（默认 1 MiB）+ zh_CN 3,167,403 B | `IEMS_CONFIG_SOURCE_ERROR`，err `file exceeds 1048576 bytes`，data=NULL；loader rc=-1、registry 空 |
| alarm source（4 MiB）+ zh_CN 3,167,403 B | OK，len=3,167,403，loader rc=0 |
| alarm source（4 MiB）+ en_US 3,499,146 B | OK，loader rc=0，defs=3705 |
| 4 MiB+1 文件 | source ERROR，err 含 `exceeds`，loader rc=-1、registry 空（不截断） |
| 恰好 4 MiB 文件 | source 读满 cap（rc=OK），随后严格 JSON 拒绝零字节内容；err 不含 `exceeds` |
| 缺失目录/文件 | `MISSING_FILE`，rc=-1，lang=""、counts=0，查找 NULL |
| 坏 JSON | `INVALID_JSON`，rc=-1，registry 空 |

### 唯一产品调用者

```
$ rg -n "iems_alarm_registry_load\(" cmd/iems
cmd/iems/iems_alarm_registry.h:102  declaration
cmd/iems/iems_alarm_registry.c:230  definition
cmd/iems/iems_alarm_catalog.c:47    call（唯一）
$ rg -n "iems_alarm_catalog_load\(" cmd/iems
.../iems_alarm_catalog.h:31 declaration
.../iems_app.c:332 call（唯一产品调用者）
.../iems_alarm_catalog.c:27 definition
```

## sizeof 前后

| 状态 | sizeof(iems_alarm_registry_t) | 组成 |
| --- | --- | --- |
| 基线 `72620462` | 3,507,232 B | 含 `char strings[3,145,728]` + `strings_used` |
| 绿 `44d334e8` | 361,528 B | defs 360,448 + vendor_models 1,024 + lang 16 + 4 个 4 B 计数 + arena 指针/cap/used 24 + 对齐 |

下降 3,145,704 B；type 内不再有 3 MiB 数组。

## 内存预算（COVERAGE data+bss，`size -t` TOTALS）

基线测量方法：`git stash` 绿改动回到红树，`cmake --build build --target iems` 后取
`size -t`，`git stash pop` 恢复绿并重建；两次测量在同一 build dir、同一 COVERAGE 口径。

| 产物 | data | bss | data+bss | 备注 |
| --- | --- | --- | --- | --- |
| `libiems_app_lib.a` 基线 | 57,416 | 62,644 | 120,060 | 无 catalog |
| `libiems_app_lib.a` 绿 | 57,808 | 3,570,164 | 3,627,972 | +3,507,912 |
| `iems` 基线 | 241,872 | 2,415,588 | 2,657,460 | |
| `iems` 绿 | 243,152 | 5,924,388 | 6,167,540 | +3,510,080 |

- 增量来源：`iems_alarm_catalog.o` 的 `.bss` 3,507,424 B = arena 3,145,728 + registry
  361,528（对齐后 +168）；其余差异是 COVERAGE 计数器/对齐（data +1,280）。
- **3.5 MiB 记录**：真实 en_US 文件 3,499,146 B，经 4 MiB alarm source 读入；arena
  稳态上限 3 MiB（实测 zh_CN 1,554,877 / en_US 2,144,902）。理由、日期与明细写入
  `ci/baseline/composition_root_budget.txt` 的 iems_app.c 条目；未放宽任何阈值。
- 门禁：`check_component_budgets.py --root . --build build` rc=0（focused 构建缺少
  `libedge_mcp_industry.a` 时曾报 archive missing；补建该组件后绿，未抬 budget）。
  `check_binary_sizes.sh` rc=0：iems stripped 4.79 MB < 5.00 MB 警告线（BSS 不进文件）。
- 未新增堆分配：catalog/arena 全静态；source 的临时读缓冲沿用既有 malloc/free 且
  `check_alloc_null` 绿。

## 守卫

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_caller_allocated_storage.py | 0 | Caller-Allocated Storage ... verified cleanly. |
| check_component_boundary.py | 0 | clean |
| check_plane_isolation.py | 0 | No new violations. |
| check_single_responsibility.py | 0 | All files and functions respect bounds. |
| check_public_structs.py | 0 | clean: 10 public structs audited. |
| check_composition_root.py | 0 | No new violations. |
| check_composition_root_budget.py | 0 | clean. 16 root(s). |
| check_component_budgets.py | 0 | clean. |
| scripts/check_binary_sizes.sh | 0 | ARCH-GATE PASS |

SRP 过程记录：初版把 `iems_config_file_source_init_limited` 写进 `iems_config_loader.c`
把该文件推到 1505 行（>1500），guard 红。改为只加 `max_file_bytes` 字段（init 默认
1 MiB，消费者直接设置），该文件 1496 行，guard 绿；未加豁免、未抬门禁。

## 变更（红后恢复）

每条：改绿树 → 重建 focused target → 运行 → 记录 → `git checkout -- <file>`。日志 `/tmp/m1..m6-*`。

| # | 变异 | 结果 | 关键输出 |
| --- | --- | --- | --- |
| M1 | 结构体加回 `char strings[IEMS_ALARM_MAX_STRINGS]` | 红 rc=1 | `sizeof=3507256`，`test_registry_is_control_block` FAILED |
| M2 | catalog 的 alarm source 上限改回 1 MiB | 红 rc=2 | zh_CN/en_US 启动装载 FAILED，日志 `file exceeds 1048576 bytes` |
| M3 | 删掉装配层对 catalog 失败的 `return -1` | 红 rc=3 | missing/bad/unknown-language 三个拒启用例 FAILED |
| M4 | 删掉 arena 上界检查 | 红 rc=2 | `test_arena_is_required`、`test_string_arena_overflow_fails_closed` FAILED |
| M5 | 默认语言 zh_CN 改 en_US | 红 rc=1 | `test_startup_loads_zh_cn_real_file` FAILED（默认路径找不到文件） |
| M6 | source 判据 `>` 改 `>=` | 红 rc=1 | `test_alarm_source_rejects_over_limit` FAILED（恰好 cap 被拒） |

全部恢复后重跑 focused 7/7 绿（`/tmp/final-ctest.log`）。

## 残余与风险

- 新增 3.5 MiB 真文件夹具（3,499,146 B，sha256
  `4195c81c5ecea96fd249589c987b30073d7a894b4878992c868c55e75312ceb7`）；仓库体积增加。
  如需避免，可改在 CI 从 v3 checkout 取数，但那会破坏"CI 不依赖 v3"的既有约定。
- 稳态多出约 3.36 MB 静态 BSS，而 P5-04b 之前没有运行时消费者；这是 operator 选 B
  的已知代价，预算已记录。
- 部署要求：显式 `EDGE_CONFIG_DIR` 下必须存在 `alarminfo/<lang>/alarm_def.json`，
  否则启动失败。既有只含转换产物的配置目录需要补该文件。
- `IEMS_ALARM_LANG` 只接受 zh_CN/en_US；新增语言需同时扩白名单、夹具和预算。
- 静态 catalog 依赖 `iems_app_owner_claim` 的进程单例。若未来允许同进程多 app，
  arena/registry 必须改为 app 自有存储。
- 共享 file source 的错误文案从 `file exceeds 1 MiB` 变为
  `file exceeds 1048576 bytes`；仓库内唯一断言已更新，外部日志消费者会看到新文案。
- 稳定性观察：启动测试直接运行 30 次中有 1 次 SIGSEGV（发生在装配期，REST/AppMgr
  初始化附近）；随后连续 25 次重跑与后续 ctest 均绿，未复现。REST 端口按
  `19000+pid%1000` 派生，跨 worktree 并发测试可能撞端口；本 worktree 未并发跑全量。
  若集成环境复现，先排查端口/共享段冲突再合入。
- 未跑全量 ctest、ASAN/UBSAN、fanalyzer、formal；按 ticket 只跑 focused、相关
  app 测试、guards 与预算。CI 全量负责其余门禁。
- 唯一调用者目前靠 `rg` 证据，没有常驻守卫；如后续 PR 增加第二调用点，需要评审拦截。
