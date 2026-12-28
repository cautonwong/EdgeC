# ADR-0022: Core 统一故障降级严格偏序仲裁格（Failsafe Escalation Lattice）与定值锁

**状态**：已通过 (Accepted，2026-12-28，按 #645 v2 总规划第七部分 7.2/7.4/7.5
草案落盘，Stage 1 Sprint 3 实施；新增
`components/control/include/edge_failsafe_lattice.h` 与
`components/paramset/include/edge_param_lock.h`）

消防、失联、孤岛、插件崩溃同时发生时只能有一个确定性胜出动作；
调测验收后的保护定值不许被任何远程通道改掉。

## 背景

1. 安全联锁此前局限在单一产品域：`domain/iems_ess/include/iems_fire_safety_interlock.h`
   已实现 4 级消防联锁与失效保护，但消防、并网失压/孤岛、云端/BMS 失联、
   `.eapp` 崩溃并存时没有 Core 级统一仲裁，各域各自动作可能互相打架
   （如削峰填谷正常指令与消防急停同时下发）。
2. 参数元数据缺步长与锁定语义：`edge_param_info_t` 已有
   `unit/min/max/reboot_required`，但没有 `increment/locked`；
   `edge_param_set_float()` 只查 min/max，验收后无定值锁，
   CLI、Web API、配置导入任一通道都能改保护定值。
3. 外部参考：PX4 Safety Escalation 的严格严重度偏序仲裁与去抖保持窗口；
   ArduPilot 参数元数据（unit/min/max/increment/reboot_required）与
   param lock。

## 决策

1. **6 级严格偏序仲裁格。**
   - 纯逻辑在 `components/control/include/edge_failsafe_lattice.h`：
     `EDGE_FS_NORMAL(0) < EDGE_FS_WARN(1) < EDGE_FS_HOLD_POWER(2) <
     EDGE_FS_RAMP_ZERO(3) < EDGE_FS_ISLAND_PROTECT(4) <
     EDGE_FS_EMERGENCY_TRIP(5)`，定长投票表、无动态分配、时间由调用方
     注入（单调毫秒），与 `edge_sbo` 同为调用方分配存储。
   - 故障源只投票不动作：消防、孤岛/并网、失联（云/BMS）、插件崩溃、
     人工各占一个源槽（`EDGE_FS_SRC_*`，共 16 槽）。每周期
     `edge_failsafe_evaluate()` 取 `max(severity)` 唯一胜出，并回报告
     胜出源位图，验收场景（正常指令 + BMS 超时 `RAMP_ZERO` + 消防二级
     `EMERGENCY_TRIP`）确定性输出 `EMERGENCY_TRIP`。
   - 去抖只挡降级不挡升级：升级立即生效；投票带 `hold_ms` 最小保持窗，
     窗内同源降级投票与清除请求一律不生效，窗满且源恢复后才降级，
     因此高危动作的清除必须满足所有高危源都恢复并过保持窗。
     `hold_ms=0` 表示锁存到显式清除。
   - 不可行回退：组合根按硬件能力声明 `feasible_mask`（如无黑启动能力
     时 `ISLAND_PROTECT` 不可行），仲裁按预设回退表降级
     （`ISLAND_PROTECT→RAMP_ZERO→EMERGENCY_TRIP`、
     `HOLD_POWER→RAMP_ZERO`、`WARN→NORMAL`），
     `EMERGENCY_TRIP` 恒可行，是显式硬件安全默认态；结果同时回报告
     请求级与生效级，回退不静默。
2. **统一投票适配层（最小闭环）。**
   - `edge_failsafe_vote_fire()` 把 iems 消防联锁的 stage 与急停标志映射
     为投票（stage1→`WARN`、stage2/3 或急停→`EMERGENCY_TRIP`），
     `edge_failsafe_vote_island()`、`edge_failsafe_vote_comms_lost()`、
     `edge_failsafe_vote_app_crash()` 分别覆盖孤岛、失联、插件隔离态。
   - 适配层只依赖 stage 数值不依赖 domain 头文件，domain 不反向依赖
     control；iems 组合根把消防 tick 结果喂入仲裁格的接线随产品闭包
     引入 control 时完成，本 ADR 先交付仲裁语义与适配映射并以单测锁定。
3. **定值元数据与定值锁。**
   - `edge_param_info_t` 尾部追加 `increment/locked`（既有 designated
     initializer 不受影响）；`edge_param_set_float()` 新增 locked 拒绝与
     increment 步长对齐校验。
   - `components/paramset/` 新增 `edge_param_lock.h`：定值描述符
     `edge_param_desc_t` 带 `unit/min/max/increment/reboot_required/locked`
     全套元数据；`edge_param_lock_set()` 做范围/步长/锁定三重校验并回报告
     是否需重启；调测验收后 `param_lock_commit()` 把整表定值锁死，
     之后任何写入（含配置导入走同一入口）一律拒绝。
   - 解锁必须经组合根注入的授权端口（物理按键或双人签名令牌在组合根
     实现），未注入端口时不可解锁；锁本身不读时钟、不做 IO。

## 后果

- 并发故障的胜出动作 100% 确定且可单测复现（见
  `tests/test_failsafe_lattice_param_lock.c`：偏序胜出、去抖保持、
  不可行回退、消防/失联/孤岛/插件四源投票、定值锁写入保护）。
- 仲裁格与定值锁均为纯逻辑、零分配；未接线的产品行为不变。
- 组合根接线（iems 消防 tick 喂票、生效级驱动 PCS 动作、解锁授权端口
  的物理按键/令牌实现、定值表与 `edge_param_info_t` 的单一来源合并）
  是后续产品级工作，不在本 ADR 宣称已完成。
