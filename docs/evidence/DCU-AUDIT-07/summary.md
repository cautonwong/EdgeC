# DCU-AUDIT-07 证据包总结（Summary）

- **工单**: DCU-AUDIT-07
- **标题**: 未采样统计项的无效 date_time_s（表49）
- **状态**: Done（focused 验证通过；全量构建/全量 ctest 按调度要求留给 6h 窗口）
- **日期**: 2026-12-01
- **分支**: `dcu/AUDIT-07-invalid-stamp`，基于 main `5663f6d9`

## 结论

1. 缺陷已按根因修复：无样本（或非公历时标）的极值统计时标由 `1C` + 7 个 `0x00` 改为表49 无效值 `1C FF FF FF FF FF FF FF`。
2. 无效时标编码收敛为唯一实现 `dcu_698_put_invalid_date_time_s`（`cmd/dcu/dcu_698_axdr.c`）；`dcu_698_class_event.c` 的重复实现删除，事件 A6 结束时间行为不变。
3. 有样本且公历时标继续编码设备本地公历时标，`dcu_698_date_time_s_to_epoch` 往返一致。
4. 变异守卫 `DCU-AUDIT-07-invalid-stamp` 已登记；变异后新用例红（rc=8），恢复后绿（rc=0），源码 sha256 还原一致。

## 提交

| 提交 | 内容 |
| --- | --- |
| `95c70152` | `test(DCU-AUDIT-07)`: 规格 + 红测试 + `red.log` |
| `830db53f` | `fix(DCU-AUDIT-07)`: 共享 helper + 统计/事件改用 + 注释同步 |
| 本证据提交（分支 tip） | `ci/mutation_guards.tsv` 守卫行 + 本证据包 + spec 措辞修正 |

## 原始结果（命令与 rc）

构建根：`/var/tmp/edgec-build/dcu-AUDIT-07`（本地 overlayfs；`spec.md` 验收 #7 已记录；`/tmp/edgec-build` 为提议口径，待 main 的 AGENTS.md 更新落盘，本单未使用）。

| 项目 | 命令 | rc | 证据 |
| --- | --- | --- | --- |
| 配置（Release，ENABLE_WEB_BUILD=OFF） | `cmake -S . -B /var/tmp/edgec-build/dcu-AUDIT-07/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF` | 0 | `configure.log` |
| 红（父提交 `5663f6d9`，旧 9p 根 `worktree/build`） | `ctest --test-dir build -R '^test_dcu_698_stat$' --output-on-failure` | 8 | `red.log`（实际 `1c 00 00 00 00 00 00 00`，期望 `1c ff ff ff ff ff ff ff`） |
| 绿（新根） | 构建 `test_dcu_698_stat test_dcu_698_p4_matrix` rc=0；`ctest --test-dir <新根>/build -R '^test_dcu_698_stat$'` | 0 | `green.log` |
| focused 事件回归 | `ctest --test-dir <新根>/build -R '^test_dcu_698_p4_matrix$'` | 0 | `focused.log` |
| focused 过滤单测 | `CMOCKA_TEST_FILTER=test_stat_unsampled_invalid_stamp ctest --test-dir <新根>/build -R '^test_dcu_698_stat$' -V` | 0（只运行 1 个用例） | `focused.log` |
| 变异 | 按 `ci/mutation_guards.tsv` 行：find 出现 1 次；变异构建 0；变异测试 8；还原 sha256 一致；还原构建 0；还原测试 0 | 红 8 / 绿 0 | `mutation.log` |
| ASAN 配置 | `cmake -S . -B /var/tmp/edgec-build/dcu-AUDIT-07/build-asan -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF -DENABLE_ASAN=ON` | 0 | `asan-configure.log` |
| ASAN 目标 | `cmake --build /var/tmp/edgec-build/dcu-AUDIT-07/build-asan --target test_dcu_698_stat -j4` | 0 | `asan.log` |
| ASAN 运行 | `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 /var/tmp/edgec-build/dcu-AUDIT-07/build-asan/tests/test_dcu_698_stat` | 0（5/5 通过，0 报告） | `asan.log` |

> `red.log` 是旧 9p 构建根（worktree 内 `build/`）下抓取的历史证据，内容原样保留；其余 focused 证据均在 `/var/tmp/edgec-build/dcu-AUDIT-07` 下重跑。
> `run_mutation_guards.py` 的收尾“全量 catch-up build”按调度要求留给 6h 窗口；本单只对该守卫行做了与 `check_entry` 等价的红/绿步骤（只构建/运行 `test_dcu_698_stat`）。6h 窗口内应复跑：
> `python3 ci/scripts/run_mutation_guards.py --build /var/tmp/edgec-build/dcu-AUDIT-07/build --only DCU-AUDIT-07-invalid-stamp`

## 改动文件

- `tests/test_dcu_698_stat.c`：新增 `test_stat_unsampled_invalid_stamp`（无样本无效时标 + 有样本公历时标往返）；旧零字节注释同步。
- `cmd/dcu/dcu_698_axdr.h` / `.c`：新增 `dcu_698_put_invalid_date_time_s`（表49 语义注释，位于 `dcu_698_put_date_time_s` 之后）。
- `cmd/dcu/dcu_698_stat.c`：`_put_stat_ts` 改用共享 helper。
- `cmd/dcu/dcu_698_class_event.c`：删除 `_put_invalid_stamp`，A6 结束时间改调同一 helper。
- `ci/mutation_guards.tsv`：新增 `DCU-AUDIT-07-invalid-stamp`（`0xFF` → `0x00`，find 在 `dcu_698_axdr.c` 内唯一）。
- `docs/evidence/DCU-AUDIT-07/`：spec 与原始日志。

## 残余风险 / 未做

1. 变异守卫的 runner 收尾全量 catch-up build 未跑（调度要求留给 6h 窗口）；守卫行已按 runner 解析器验证（7 列、find 唯一）。合入前需在 6h 窗口复跑 runner 该条。
2. 6013 任务单元的 `_put_empty_time`（`cmd/dcu/dcu_698_axdr.c`）同样编码 7 个零字节 date_time_s；属另一对象面，本单非目标，需独立审计单确认标准要求。
3. 全量 ctest、全量构建、Web 构建未跑（按调度只跑 focused）。
4. 构建根 `/tmp/edgec-build` 仅为提议，待 main 的 AGENTS.md 更新后对后续工单生效；本单证据均记录实际路径 `/var/tmp/edgec-build/dcu-AUDIT-07`。
