# DCU-AUDIT-27 五栏规格：6013 任务配置单元的无排程时标

> 标准（6013 字段）：`docs/698_parsed.md:8312-8334`。OI 6013（任务配置单元）属性 2 是 12 字段 `structure`。第 5 字段"开始时间"在 `:8326`，第 6 字段"结束时间"在 `:8327`，两者类型都是 `date_time_s`。结构内这两个字段是必选字段，没有 union、可选位或 NULL 分支。
> 标准（date_time_s 编码）：`docs/698_parsed.md:2213-2226`（表49）。`date_time_s ∷= SEQUENCE{year long-unsigned, month/day/hour/minute/second unsigned}`。`:2219` 规定 `year=FFFFH` 表示无效，`:2220` 规定其余字段 `FFH` 表示无效。标准没有为 `date_time_s` 定义 NULL、缺省或其它"空"编码。
> 标准结论：6013 A2 的无排程时标必须编码表49 无效值 `1C FF FF FF FF FF FF FF`。`1C` 是 `DLT698_TAG_DATE_TIME_S = 28`（`foundation/include/dlt698_codec.h:392`）。7 字节依次是 year（2 字节）、month、day、hour、minute、second，全部为 `FF`。标准原文没有出现"未排程"字样，本结论由 6013 字段无 NULL/可选分支与表49 无效值定义共同推出。
> 现状缺陷：`cmd/dcu/dcu_698_axdr.c:656-661` 的 `_put_empty_time` 写 `1C` 加 7 个 `0x00`。`:670` 在 `_encode_task_unit` 的 12 字段结构里用它编码开始时间与结束时间。零字节既不是有效公历时间，也不是表49 定义的无效值。
> 影响面：6013 A2 单条结构，以及 6012 A2 数组中的每个 6013 单元。`_encode_task_unit` 在 `cmd/dcu/dcu_698_axdr.c:728` 与 `:741` 被调用。6013 的其它 10 个字段不变。
> 阶段说明：本阶段按调度要求只落规格，不做实现、红测试、变异、构建或测试。第 4 栏的验收步骤在后续实现阶段执行。

## 1. 业务规则（Business Rules）

1. 6013 A2 单元无排程时，开始时间与结束时间都编码表49 无效 `date_time_s`，即 `1C FF FF FF FF FF FF FF`。
2. 有排程时，开始时间与结束时间编码公历 `date_time_s`，与 `dcu_698_put_date_time_s`（`cmd/dcu/dcu_698_axdr.c:67-83`）输出逐字节一致。本产品运行时任务单元 `dcu_task_unit_t` 不保存时间窗口，`_encode_task_unit` 的入参没有开始/结束字段，因此当前编码路径只有"无排程"一种。有排程规则保留给未来窗口支持。
3. 无效时标编码只保留一份实现。复用 `dcu_698_put_invalid_date_time_s`（实现 `cmd/dcu/dcu_698_axdr.c:85-91`，声明 `cmd/dcu/dcu_698_axdr.h:125`），删除 `_put_empty_time` 中重复的 7 次零写入。
4. 6012 Add（方法 127）入站解码的窗口策略不变。`_take_date_time` 收 7 字节（`cmd/dcu/dcu_698_axdr.c:167-171`），`_validate_unit` 对非全 0 的开始或结束时间返回 `EDGE_SLAVE_SRC_TEMPORARY`（`cmd/dcu/dcu_task_store.c:184-193`）。本单不改"全 0 = 无窗口"的接受策略。
5. 6013 A2 的 12 字段计数、字段顺序、元素索引（0 = 最小现有 task_id）以及其它字段的编码不变。

## 2. 不变量（Invariants）

1. 6013 A2 无排程时，两个 `date_time_s` 字段的线上字节恒为 8 字节 `1C FF FF FF FF FF FF FF`。单条编码、任一元素、6012 数组内任一单元都一致。
2. 有排程时标的线上字节与 `dcu_698_put_date_time_s` 输出逐字节相同，`dcu_698_date_time_s_to_epoch` 能回读原秒值。
3. 容量检查先于写入。`cap < *off + 8` 时 helper 返回 -1，不写任何字节，不越界。
4. 代码库只保留一处无效 `date_time_s` 编码循环。`_put_empty_time` 不得保留 7 个 `0x00` 的写法。
5. 6013 A2 其它字段（任务 ID、执行频率 TI、方案类型、方案编号、延时、优先级、状态、前后脚本 id、运行时段）的线上字节不因本单改变。

## 3. 可观测输出（Observable Outputs）

默认台架由 `_bench_init` 首启播种任务 1（TI(秒,5)，方案 1，normal）。调用 `dcu_north_resolve_axdr(NULL, MK_OAD(OI_TASK_UNIT, 2), buf, cap, &len)` 输出一条 6013 结构。其中两个时标字段的期望字节如下。

| 字段 | 期望字节 | 现状字节（缺陷） |
| --- | --- | --- |
| 开始时间 date_time_s | `1C FF FF FF FF FF FF FF` | `1C 00 00 00 00 00 00 00` |
| 结束时间 date_time_s | `1C FF FF FF FF FF FF FF` | `1C 00 00 00 00 00 00 00` |

6012 A2 调用 `dcu_north_resolve_axdr(NULL, MK_OAD(OI_TASK_SCHEDULER, 2), ...)` 时，输出是 `01 01`（array，1 个元素）后接同一单元字节，两个时标字段同样为 `1C FF FF FF FF FF FF FF`。

单元其它字节不变，整段字节由现有 `tests/test_dcu_698_tasks.c::test_a2_bytes_are_exact`（`:321`）与 `_encode_expected_unit`（`:313`）覆盖。

有排程正例：当前产品没有运行时窗口路径。判据保留公历编码往返，未来支持窗口时适用，不阻塞本单。

## 4. 验收判据（Acceptance Criteria）

1. **规格先行**：本文件在任何代码改动前提交。本阶段只落规格，实现、红测试、变异、构建、测试在后续阶段执行。
2. **红先**：实现阶段先在父提交上新增无排程用例 `tests/test_dcu_698_tasks.c::test_a2_empty_time_is_table49_invalid`，并同步 `test_a2_bytes_are_exact` 的期望 helper `_empty_time`（`tests/test_dcu_698_tasks.c:95-98`）为表49 无效值。旧实现下用例失败，cmocka rc=8，实际字节 `1C 00 00 00 00 00 00 00`，期望 `1C FF FF FF FF FF FF FF`，原始输出存 `docs/evidence/DCU-AUDIT-27/red.log`。
3. **绿后**：`_put_empty_time` 改调 `dcu_698_put_invalid_date_time_s` 后，`test_dcu_698_tasks` 的全部用例通过，原始输出存 `green.log`。`test_dcu_698_tasks` 是唯一覆盖 6013 A2 的测试目标（`tests/CMakeLists.txt:203-205`）。`test_dcu_698_p4_matrix` 不引用 `OI_TASK_UNIT`，不作为本单相关目标。
4. **回归**：共享 helper 改动后跑 `test_dcu_698_axdr`，输出存 `focused.log`。不跑全量 ctest。
5. **变异守卫**：`ci/mutation_guards.tsv` 新增 `DCU-AUDIT-27-empty-time`，file=`cmd/dcu/dcu_698_axdr.c`，find 为 `for (int i = 0; i < 7; i++) buf[(*off)++] = 0xFF;`（文件内唯一，与 `DCU-AUDIT-07-invalid-stamp` 同一行），replace 为 `for (int i = 0; i < 7; i++) buf[(*off)++] = 0x00;`，build_target=`test_dcu_698_tasks`，test_cmd 为 `CMOCKA_TEST_FILTER=test_a2_empty_time_is_table49_invalid ctest --test-dir {build} -R '^test_dcu_698_tasks$' --output-on-failure`。变异后该用例红（rc=8），恢复后绿（rc=0），输出存 `mutation.log`。
6. **ASAN**：Release、`ENABLE_WEB_BUILD=OFF`、`-DENABLE_ASAN=ON`，构建并运行 `test_dcu_698_tasks`，0 报告，输出存 `asan.log`。
7. **构建根**：`/tmp/edgec-build/dcu-AUDIT-27`（Release、`ENABLE_WEB_BUILD=OFF`）。证据与日志写在 `docs/evidence/DCU-AUDIT-27/`。
8. **守卫自测**：`ci/scripts/check_no_dynamic_memory.py` 与 `ci/scripts/run_guard_selftest.py` 的相关项通过，输出存 `guards.log`。
9. **注释同步**：删除或改写任何描述"7 个零字节空时标"的文字。测试 helper 名 `_empty_time` 应改为无效时标口径，避免名字暗示零值。`cmd/dcu/dcu_poller.h:154` 的"全 0 = 无窗口"描述的是 6012 入站解码策略，不改。

## 5. 非目标（Non-Goals）

- 不改 6012 Add 解码策略，包括"全 0 = 无窗口"的接受与非 0 窗口的拒绝。
- 不改 6013 A2 的其它字段、12 字段计数、元素索引与数组语义。
- 不改 `dcu_698_put_date_time_s` 的公历编码与 TZ 语义，不处理越界墙钟映射。
- 不处理其它 `date_time_s` 编码点。发现的新问题停下报告，不在本单顺手改。
- 不新增动态内存、全局状态、配置项或测试目标。
- 不跑全量 ctest、全量构建、Web 构建。
