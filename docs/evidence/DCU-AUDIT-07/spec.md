# DCU-AUDIT-07 五栏规格：未采样统计项的无效 date_time_s

> 标准：`docs/698_parsed.md:2214-2224`（表49）date_time_s ∷= SEQUENCE{year long-unsigned, month/day/hour/minute/second unsigned}，year=FFFFH 表示无效，其余字段=FFH 表示无效。
> 现状缺陷：`cmd/dcu/dcu_698_stat.c:124-132` 的 `_put_stat_ts` 在无样本（`count == 0`）时编码 `1C` + 7 个 `0x00`；`1C` 即 `DLT698_TAG_DATE_TIME_S = 28`（`foundation/include/dlt698_codec.h:392`）。
> 已有正确实现：`cmd/dcu/dcu_698_class_event.c:131-137` 的 `_put_invalid_stamp`（表194 A6 未结束事件用）；本单把它提升为共享 helper，删除重复实现。
> 影响对象：Class 16 极值统计（OI 0x2120..0x2124）A2 中每项的 max_ts/min_ts。Class 14 区间统计与 Class 15 平均值统计的 A2 不含 date_time_s，不受影响。

## 1. 业务规则（Business Rules）

1. 表49 的无效 date_time_s 编码为 `1C FF FF FF FF FF FF FF`（标签 + 7 字节全 FF）；年 `FFFF`、其余字段 `FF`。
2. 统计项已配置但无样本（`count == 0`）时，极值时标没有真实来源，必须编码为表49 无效值，不得编码 `1C` + 7 个 `0x00`（零字节不是标准定义的有效时间，也不是标准定义的无效时间）。
3. 有样本且时标是公历秒（`dcu_698_epoch_is_civil`，[2000, 2100)）时，继续用 `dcu_698_put_date_time_s` 编码设备本地公历时标，逐字节不变。
4. 有样本但时标不是公历秒（如 0 或单调纳秒误用）时，同样没有可编码的墙钟，按无效值编码；与"无样本"可观测输出一致。
5. 唯一的无效时标编码实现是 `cmd/dcu/dcu_698_axdr.h/.c` 新增的 `dcu_698_put_invalid_date_time_s`；`dcu_698_class_event.c` 的 `_put_invalid_stamp` 删除，A6 未结束事件改调同一 helper，行为不变。
6. 表194 A14 未发生/未结束编 NULL（`0x00`）的既有语义不变；只有 A6 结束时间（表194）与统计时标使用无效时标。

## 2. 不变量（Invariants）

1. 任何无样本或非公历时标的统计项，其 date_time_s 线上字节恒为 8 字节 `1C FF FF FF FF FF FF FF`。
2. 有样本且时标公历时，线上 date_time_s 与 `dcu_698_put_date_time_s` 输出逐字节相同；`dcu_698_date_time_s_to_epoch` 回读等于原秒值（设备本地 TZ 往返）。
3. 容量检查先于写入：`cap < *off + 8` 时 helper 返回 -1，不写任何字节，不越界。
4. 统计项其它字段（structure 头、OAD、max/min 数值、数组长度、元素索引语义）不因本单改变。
5. 代码库不再存在第二份无效 date_time_s 编码循环；A6 未结束事件的线上字节不变（仍为 `1C FF FF FF FF FF FF FF`）。

## 3. 可观测输出（Observable Outputs）

用 `_encode_m3_c15_16` 配置 0x2120 的 `src = 0x20000200`（方法 3），不 ingest 任何样本，调用 `dcu_698_stat_encode_axdr(0x21200201u, buf, cap, &len)`（元素 1，不含外层 array）：

| 字段 | 期望字节 |
| --- | --- |
| structure(5) | `02 05` |
| OAD | `51 20 00 02 00` |
| max（double-long，无样本为 0） | `05 00 00 00 00` |
| max_ts（date_time_s） | `1C FF FF FF FF FF FF FF` |
| min（double-long，无样本为 0） | `05 00 00 00 00` |
| min_ts（date_time_s） | `1C FF FF FF FF FF FF FF` |

整项 33 字节，`len == 33`；max_ts 位于 `buf+12`，min_ts 位于 `buf+25`。数组形式 `dcu_698_stat_encode_axdr(0x21200200u, ...)` 为 `01 01` + 上述 33 字节（`len == 35`）。

有样本正例：同一项 ingest `(src, 220.5, 1700000120)` 后重新编码，`len == 33`，两处 date_time_s 均为 `1C` + 公历 7 字节，`dcu_698_date_time_s_to_epoch` 回读 == `1700000120`。

事件侧回归：`dcu_698_class_event.c` 的 A6 未结束事件仍编码 `1C FF FF FF FF FF FF FF`（既有事件测试不改、保持绿）。

## 4. 验收判据（Acceptance Criteria）

1. **规格先行**：本文件在改代码前落盘，五栏齐全，实现/测试/证据引用同一规格。
2. **红先**：在父提交 `5663f6d9` 上先加测试 `tests/test_dcu_698_stat.c::test_stat_unsampled_invalid_stamp` 并跑红；实际字节为 `1C 00 00 00 00 00 00 00`，cmocka 失败 rc=8；原始输出存 `docs/evidence/DCU-AUDIT-07/red.log`。
3. **绿后**：修复后同一用例及 `test_dcu_698_stat` 全绿；原始输出存 `green.log`；focused 运行存 `focused.log`。
4. **正例不变**：新用例的有样本断言与既有 `test_stat_interval_avg_extremum_ingest_and_axdr` 的 Class 16 公历时标断言同时通过。
5. **变异守卫**：`ci/mutation_guards.tsv` 新增 `DCU-AUDIT-07-invalid-stamp`，file=`cmd/dcu/dcu_698_axdr.c`，把 helper 中的 `0xFF` 变异为 `0x00`（find 字符串在文件内唯一），build_target=`test_dcu_698_stat`，test_cmd 用 `CMOCKA_TEST_FILTER=test_stat_unsampled_invalid_stamp` 跑 `ctest -R '^test_dcu_698_stat$'`；runner 必须报变异红 rc=8、恢复绿 rc=0，输出存 `mutation.log`。
6. **ASAN**：仓库支持 `-DENABLE_ASAN=ON`（`CMakeLists.txt:229-236`）；该目标在 ASAN 构建下 0 报告，输出存 `asan.log`。若环境不具备则记录未跑原因。
7. **构建**：Release、`ENABLE_WEB_BUILD=OFF`；build 根为 `/var/tmp/edgec-build/dcu-AUDIT-07`（本地 overlayfs，worktree 内不建 `build/`）；不跑全量 ctest。历史 `red.log` 是在旧 9p 构建根（worktree 内 `build/`）下抓取的，内容原样保留并注明旧路径，不修改历史日志。提议改 `/tmp/edgec-build`，待 main 的 AGENTS.md 更新落盘后生效；本单实际仍用 `/var/tmp`。
8. **注释同步**：`tests/test_dcu_698_stat.c:329` 描述"7 zero bytes"的旧注释改为表49 无效值口径；不得留下描述零字节时标的文字。

## 5. 非目标（Non-Goals）

- 不改 Class 14/15 的 A2 编码（不含 date_time_s）；不改统计样本采集、求值、reset/delete 语义。
- 不改 `dcu_698_put_date_time_s` 的公历编码与 TZ 语义，不处理越界墙钟的新映射。
- 不处理 6013 任务单元 `_put_empty_time`（`cmd/dcu/dcu_698_axdr.c:646-651`）的零填充 date_time_s；它属于另一对象面，需独立审计单。
- 不改事件对象 A14 的 NULL 语义与 A6 结束时间的既有输出。
- 不新增动态内存、全局状态、配置项或测试目标；不跑全量 ctest / Web 构建。
- 不扩大扫描到其它 date_time_s 编码点；发现的新问题按"停下报告"处理，不在本单顺手改。
