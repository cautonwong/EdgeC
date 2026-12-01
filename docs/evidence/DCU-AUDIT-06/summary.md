# DCU-AUDIT-06 证据包

- 分支：`dcu/AUDIT-06-stat-aggregation`
- 合并：main `09cb2384`（PLAT-21）merge 进分支 → `0a063f70`，本证据提交在其上
- 实现：`0a67298f`；红测试 `e0f39aaf`；mutation 行 `2e347d6a`；spec 修正 `127181e1`
- 树：5848

## 红

旧实现（`4adee4ef` 的 `dcu_698_stat.c/.h`）下 `test_dcu_698_stat` 8/8 新用例失败：
四向量 `test_class15_{month_bucket_sum,hour_window_buckets,quarter_hour_window,minute_window}`
与四边界 `test_class15_{bucket_boundary,timestamp_rollback,bucket_gap,count_zero_and_window_switch}`，
0% tests passed。见 `red.log`、`red-build.log`。

## 绿

`127181e1` 上四个 focused 目标 4/4：`test_dcu_698_stat`、`test_dcu_node_pipeline`、
`test_dcu_698_p4_matrix`、`test_dcu_698_catalog`。见 `green.log`、`green-build.log`。

合并 main `09cb2384` 后（`0a063f70`）：增量构建 + 同四目标 4/4。见 `merged-green.log`。

## mutation

- `DCU-AUDIT-06-class15-period-aggregation`：红 rc=8，恢复绿 rc=0，sha256 还原。
- `DCU-AUDIT-06-period-oi-unit`：红 rc=8，恢复绿 rc=0，sha256 还原。
- runner 收尾全量 catch-up build rc=124（超时，环境），不作产品结论。见 `mutation.log`。

## 未跑/延后

用户要求“别跑全量，太慢了”：ASAN focused 未跑（构建已停），mutation 未在合并树重跑。
两者留给 6h 全量窗口（sanitizer matrix 与 mutation manifest）覆盖。

## 残余

- 无自动窗口轮转（AUDIT-28）；连续不重置的饱和估算见 spec D6。
- 既有三样本用例期望 66575/22192 保持不变。
- O5 的 2112/2114 窗口映射与 TI 忽略已补 decode-only 用例
  `test_class15_window_unit_and_ti_ignored`（2112 cycles=2 → 172800、2114 cycles=1 → 31536000、
  2110 改 TI 仍 60s）。运行日志：`/home/power/worktrees/logs/dcu-AUDIT-06-decode.log`。
