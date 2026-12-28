# ADR-0023: `edge_io` 被动从站异常驱逐（Outlier Detection）与北向 Retry Budget

**状态**：已通过 (Accepted，2026-12-28，按 #645 v2 总规划第七部分 7.2/7.4/7.5
草案落盘，Stage 1 Sprint 2 实施；扩展
`components/edge_core/include/arbiter.h` 与
`components/edge_north/include/northbound_mgr.h`）

一台坏电表不许拖死整条 RS-485 轮询，云端抖动时万台网关不许同步重连
打崩 Broker，流式补发不许挤占实时通道。

## 背景

1. 南向时序调度已收口至 arbiter（`components/edge_core/src/arbiter.c`），
   但 arbiter 只按总线排队：单个故障从站每次轮询都吃满超时
   （默认 1500–2000 ms），同总线其余从站采样周期被反复拉长。
2. `cmd_msg_t.device_id` 此前在 `edge_api` 读/写/控制路径未填充
   （恒为 0），arbiter 无从区分命令属于哪个从站。
3. 北向重连与补发无重试配额、无抖动退避、无流式带宽上限；ADR-0025 的
   `_archive_backfill` 令牌桶只限条数，不限链路字节配额。
4. 外部参考：Envoy Outlier Detection（被动驱逐 +
   `max_ejection_percent` 护栏）与 Envoy Circuit Breaking Retry Budgets
   （并发重试 ≤ 活跃流量 25%、保底并发、全抖动指数退避）。

## 决策

1. **arbiter 按 (bus_id, slave_id) 被动驱逐。**
   - 从站身份取 `cmd_msg_t.device_id`；`edge_api` 读/写/控制三条路径
     显式填入 slave_id。device_id 为 0（广播/未知/旧调用方）不跟踪、
     不驱逐，既有行为不变。
   - 纯逻辑在 `components/edge_core/include/arbiter_outlier.h`：
     每从站一条定长记录（连续超时数、驱逐次数、驱逐到期、探活在途），
     全表 128 条定长、无动态分配，时间由调用方注入（单调毫秒）。
   - 连续超时达阈值（默认 3 次）即驱逐：退避
     `min(base_backoff_ms * eject_count, max_backoff_ms)`
     （默认 5 s × N、上限 60 s）。驱逐期内该从站的常规命令留在队列
     不派发（不丢弃、不结算），同总线其他从站命令越过它继续派发；
     到期只放行 1 个探活帧（半开），探活成功清零恢复，探活再超时
     按递增退避重新驱逐。EMERGENCY 优先级命令不被驱逐拦截。
   - 队列全被驱逐挡住时，arbiter 用既有 gap 定时器在最近驱逐到期时
     唤醒重试派发，不靠 20 ms 周期轮询空转。
2. **`max_ejection_percent` 护栏（默认 50%）。**
   - 同一总线已驱逐从站占比将超过上限时停止继续驱逐，并经
     `arbiter_set_outlier_alarm_cb()` 上报总线级告警事件
     （判定为总线物理故障/短路，而非单表损坏），避免整条总线静默假死。
   - 占比分母是该总线已被 arbiter 见过的从站数；单从站总线永不驱逐
     （100% > 50%），故障表现为持续超时 + 告警而非静默跳过。
   - 表满（128 条）时新从站不跟踪、照常派发（fail-open），不因
     驱逐表容量问题阻塞业务。
3. **北向 Retry Budget 与全抖动退避。**
   - 纯逻辑在 `components/edge_north/include/north_retry_budget.h`：
     并发重试上限 `max(min_retry_concurrency, active * 25%)`
     （默认保底 10）。`northbound_mgr_retry_try_acquire()` /
     `northbound_mgr_retry_release()` 供重连与补发路径在发起重试前
     取额度、结束后归还；活跃正常流量由
     `northbound_mgr_retry_set_active()` 维护。
   - 退避为全抖动指数退避：`rand01 * min(cap, base * 2^attempt)`，
     随机数由调用方注入（纯函数可测），
     `northbound_mgr_retry_backoff_ms()` 提供管理器入口。
4. **流式带宽 70% 令牌桶。**
   - `northbound_mgr_set_link_rate()` 配置链路字节率后，流式/补发
     通道 `northbound_mgr_publish_stream()` 受 70% 配额令牌桶限速
     （突发上限为 1 秒配额），超额返回 `NB_ERR_RATE_LIMITED` 不阻塞
     调用方。未配置链路率（默认 0）时不限速，既有部署行为不变。
   - 实时遥测与遥控回执走 `northbound_mgr_publish_all()`，不受此桶
     限制；ADR-0025 的 `_archive_backfill` 条数令牌桶与本字节桶叠加
     取严。

## 后果

- 8 台从站总线拔掉 1 台：3 次超时后该从站被驱逐跳过，其余 7 台
  不再被其超时拖住（本地单测以虚拟时钟验证驱逐/探活/护栏语义，
  见 `tests/test_arbiter_outlier_retry.c`；真机采样抖动 < 5% 的
  验收门禁待目标板卡实测，本 ADR 不宣称已达）。
- 整条 485 总线断开：驱逐至 50% 后停止并上报告警，不静默假死。
- 驱逐期内被挡命令留在队列占队列容量（有界，满队仍按既有
  QUEUE_FULL / RATE_LIMITED 背压拒绝），探活恢复后按序派发；
  命令自身的 deadline 语义不变（deadline 自提交起算，见 arbiter
  既有约定）。
- 北向重试额度与流式配额默认不改变现网行为（活跃数未维护时保底
  10 并发、链路率未配置时不限速）；组合根接入活跃流量与链路率后
  才形成完整闭环。
