# DCU-AUDIT-27 验证记录（verify）

- 工单：DCU-AUDIT-27 6013 任务单元空时标
- 分支：`dcu/AUDIT-27-empty-time`
- 基于 main：`dac261ca`（分支 merge `a0c938dd`）
- 红提交：`022039dc`
- 修复提交：`95ce527c`

## 独立预期推导

期望值来自标准，不来自实现输出。

1. `date_time_s` 的编码见 `docs/698_parsed.md:2213-2226`（表49）。`year` 为 long-unsigned（2 字节），`year=FFFFH` 表示无效（`:2219`）；month/day/hour/minute/second 各 1 字节，`FFH` 表示无效（`:2220`）。
2. 6013 属性 2 的 12 字段结构中，第 5、6 字段为开始/结束时间，类型 `date_time_s`，且是必选字段（`:8326-8327`）。
3. 因此无排程时两个字段的线上字节为 `1C`（`DLT698_TAG_DATE_TIME_S=28`）加 `FF FF FF FF FF FF FF`，共 8 字节 `1C FF FF FF FF FF FF FF`。

## baseline / treatment

红测试在修复前提交（`022039dc`）。baseline 是旧实现，treatment 是 `95ce527c`。

| 用例 | baseline | treatment |
| --- | --- | --- |
| `test_a2_bytes_are_exact` | fail，实际 `1c 00...`，期望 `1c ff...` | pass |
| `test_a2_empty_time_is_table49_invalid` | fail，实际 7×`00`，期望 7×`ff` | pass |
| `test_dcu_698_tasks`（ctest） | rc=8 | rc=0 |

baseline/treatment 只证明差异存在。期望值的正确性由上节的标准推导独立支撑。

## 测试 helper 偏差说明

spec 验收 #2 要求把 `_empty_time` 期望 helper 改为表49 无效值。该 helper 同时被 `_unit` 用于构造 6012 Add 入站帧，产品按非目标 #1 只接受全 0 的开始/结束时间，非 0 返回 `EDGE_SLAVE_SRC_TEMPORARY`。直接全局改为 FF 会让 8 个入站用例失败，等同于改动 6012 接受策略。

实现改为给 `_unit` 增加 `stamp` 参数：入站帧传 `0x00`（策略不变），出站期望 `_encode_expected_unit` 传 `0xFF`。红运行收敛为两个出站时标用例失败，业务目标不变。

## 命令与原始结果

| 项 | 命令 | rc | 证据 |
| --- | --- | --- | --- |
| 配置 | `cmake -S . -B /tmp/edgec-build/dcu-AUDIT-27 -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF` | 0 | `configure.log` |
| 红 | 构建 `test_dcu_698_tasks` rc=0；`ctest --test-dir /tmp/edgec-build/dcu-AUDIT-27 -R '^test_dcu_698_tasks$' --output-on-failure` | 8 | `red.log`、`red-build.log` |
| 绿 | 构建 `test_dcu_698_tasks test_dcu_698_axdr` rc=0；ctest `test_dcu_698_tasks` | 0 | `green.log`、`green-build.log` |
| focused 回归 | ctest `test_dcu_698_axdr` | 0 | `focused.log` |
| 变异 | `python3 ci/scripts/run_mutation_guards.py --build /tmp/edgec-build/dcu-AUDIT-27 --only DCU-AUDIT-27-empty-time` | 行红 8 / 绿 0；收尾 catch-up build rc=124 | `mutation.log` |
| ASAN | configure / build / ctest `test_dcu_698_tasks`，`ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` | 0（1/1 通过，0 报告） | `asan-configure.log`、`asan-build.log`、`asan.log` |
| 守卫 | `check_no_dynamic_memory.py --root .`；`run_guard_selftest.py` | 0 / 0 | `guards.log` |

## 残余风险

1. mutation runner 的行本身红 rc=8、恢复绿 rc=0；收尾的 catch-up 全量构建在负载下 rc=124，按交接文档属环境，留给 6h 全量窗口复跑。
2. 全量 ctest、全量构建、Web 构建未跑；按调度只跑 focused。
3. 6012 Add 入站“全 0 = 无窗口”策略未改，属非目标。
