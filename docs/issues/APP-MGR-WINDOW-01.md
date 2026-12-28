# APP-MGR-WINDOW-01：upgrade/rollback 与熔断滑窗边界语义（issue 草稿，出口 PR 正文带）

状态：2026-12-28 Stage 2 尾项核查。基线 `97c2904d`。本文是建单草稿，
不实际开 GitHub issue；结论与修复随 Stage 2 出口 PR 正文带出。

## 语义表（ADR-0024 滑窗：5 分钟、窗口内崩溃 >5 即 QUARANTINED）

| 路径 | 注册表 restart_count/last_fault_ms | 进程内 crash_slots 环 | state |
| --- | --- | --- | --- |
| report_fault | 窗口内计数重算后写入 | 追加时间戳 | FAULTED / 超 cap 转 QUARANTINED |
| 人工 start（QUARANTINED） | 清零 | 清 | RUNNING |
| 人工 start（FAULTED） | 保留 | 保留 | RUNNING（滑窗继续累计，刻意：未熔断不复位） |
| upgrade 成功 | 清零 | 清（全部回滚路径通过后才清） | QUARANTINED/FAULTED 按 desired_state → RUNNING/STOPPED |
| upgrade 失败（换包/注册表/授权任一步） | 旧行原样 | 原样 | 隔离态保留 |
| rollback 成功 | **修复前：恢复升级前快照值；修复后：清零** | **修复前：不清（新版本环残留）；修复后：清** | **修复前：快照 state（可为 QUARANTINED）；修复后：QUARANTINED/FAULTED 按 desired_state → RUNNING/STOPPED** |
| rollback 失败（save 失败） | 不变 | 不变 | 不变 |
| 进程重启 | 注册表值保留（QUARANTINED 持久化、不自动拉起） | 空（进程内状态） | QUARANTINED 保持；首崩计数从 1 重算并覆盖注册表值 |
| 中断升级恢复（boot recovery 调 rollback_impl） | 同 rollback 成功行 | 空（刚启动） | 同 rollback 成功行 |

## 本次修复的两个边界 bug

1. **rollback 不清滑窗**（与 upgrade 不对称）：回滚恢复的是升级前快照行
   （restart_count/state 可能是熔断前一刻的值），而 crash_slots 里是新版本
   升级后的崩溃环。下一次 report_fault 用环重算计数覆盖注册表值，恢复的
   已知好版本首崩即可重新熔断。修复：rollback 成功后与 upgrade 同口径
   清计数、清环、隔离态按 desired_state 恢复；save 失败时原样保留。
   回归锚：`test_edge_app_mgr.c::test_quarantine_upgrade_rollback_window_reset`。
2. **窗口边界差 1**：环路径判窗 `now - ts < window`（恰 window 前已出窗），
   槽满 fallback streak 路径判重置 `now - last > window`（恰 window 前仍
   在窗）。统一为半开区间：fallback 改 `>= window` 重置。

## 已核查、无需修复的边界

- QUARANTINED 升级且 desired_state=false → STOPPED，不会被 reconcile 拉起。
- upgrade 失败三条回滚路径（换包失败、注册表 save 失败、授权继承失败）
  均不清环、不动旧行，隔离态保留（Stage 1 已修，本次复核）。
- 滑窗环容量 16 > cap+1=6，窗口计数不会被环容量截断；槽数 16 满时
  fallback streak 计数不丢故障（仅精度降为间隔 streak，已在代码注释）。
- last_fault_ms 为 CLOCK_MONOTONIC 毫秒；重启后单调时钟重置、旧值大于
  now 时 fallback 按出窗处理，无无符号下溢。
- report_fault 对 QUARANTINED 应用继续累计计数、保持隔离（不自动复位）；
  对 UNINSTALLED 直接拒绝。

## 遗留问题（需产品/评审拍板，本次不动）

1. 人工 start FAULTED 不复位滑窗：运维显式 start 是否应视为复位？
   当前语义是「未熔断不复位」，与 ADR-0024「人工 start 清除滑窗」表述
   只在 QUARANTINED 分支成立，ADR 文字与实现口径建议对齐一处。
2. 进程重启后注册表 restart_count 与空环不一致（首崩覆盖为 1）：
   QUARANTINED 靠 state 持久化兜底，FAULTED 应用重启后等效获得新窗口。
   是否要把环持久化或重启时清计数，属 ADR-0024 范围决策。
3. rollback 不版本化授权（grant rows 不随回滚），头文件已明说，属既定语义。
