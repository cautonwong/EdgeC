# DCU-D3-07b 五栏规格：停电检测 (`dcu_outage_detector`) 接本地 SOE 事件引擎 (`3011`/`3106`)

## 1. 业务规则
1. 新建 `cmd/dcu/dcu_698_outage_bridge.h` 与 `cmd/dcu/dcu_698_outage_bridge.c`，将 `dcu_outage_detector_evaluate` 的状态跃迁（`NORMAL <-> FULL_BLACKOUT` / `SINGLE_PHASE`）桥接到 `dcu_soe_event_engine`：
   - 进入 `FULL_BLACKOUT` 时产生 `0x3011`（停电事件）与 `0x3106`（停上电事件）发生记录；恢复 `NORMAL` 时产生对应恢复记录。
   - 保持幂等与去抖：同一稳态连续评估不重复产生事件。

## 2. 不变量
- 零动态内存；稳态不重复发事件；不修改 `dcu_698_object_model.c` 或 `ADR-0017` 上报通道。

## 3. 可观测输出
- 电压跌落至停电阈值触发事件发生记录，恢复供电触发事件恢复记录，连续稳态采样无重复记录。

## 4. 验收判据
- `tests/test_dcu_698_outage_bridge.c` 全绿、`ctest -R 'dcu_698_outage_bridge'` 全绿、0 warning、ASAN 绿、`check_no_dynamic_memory.py` 通过。

## 5. 非目标
- 不在本单实现 `ADR-0017` 主站主动上报推送（继续等待通道就绪）。
