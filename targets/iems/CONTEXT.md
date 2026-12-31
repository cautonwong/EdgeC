# IEMS 限界上下文规范 (Industrial Energy Management System Context)

> **所属域**: 工商业光储充综合微电网 / 储能能量管理系统 (BESS EMS)  
> **设计模式**: Domain-Driven Design (DDD) & Clean Architecture  
> **代码物理路径**: `targets/iems/`（`app/` 组合根与产品实现、`mappings/` 点表与 Profile、`systemd/` 单元）；领域核心在 `domain/iems_ess/`

---

## 1. 领域模型全景 (Domain Model Overview)

IEMS 领域负责工商业储能集装箱（BESS）、光伏逆变器、双向变流器（PCS）、电池管理系统（BMS）与微电网能量协调控制（防逆流、峰谷套利、需量削峰、微网孤岛保护）。当前代码中的主要类型：

- **产品聚合根**: `iems_node_t`（`targets/iems/app/iems_node.h`，结构体在私有实现内），持有 BMS 簇、PCS 控制器、协调器、消防联锁、PCS 分派器与看门狗状态。
- **BESS 聚合**: `iems_bess_t`（`domain/iems_ess/include/iems_bess_aggregate.h`，调用方分配 `iems_bess_storage_t`）。
- **PCS 控制与分派**: `iems_pcs_controller_t`（`domain/iems_ess/include/iems_pcs_controller.h`）、`iems_multi_pcs_dispatcher_t`（`domain/iems_ess/include/iems_multi_pcs_dispatcher.h`）。
- **BMS 与消防**: `iems_bms_cluster_engine_t`（`domain/iems_ess/include/iems_bms_cluster_engine.h`）、`iems_fire_safety_interlock_t`（`domain/iems_ess/include/iems_fire_safety_interlock.h`）。
- **微网协调**: `iems_microgrid_coordinator_t`（`targets/iems/app/iems_microgrid_coordinator.h`）。

```mermaid
classDiagram
    class iems_node_t {
        +point_store port
        +execution port
        +watchdog stats
    }
    class iems_bess_t
    class iems_pcs_controller_t
    class iems_bms_cluster_engine_t
    class iems_fire_safety_interlock_t
    class iems_microgrid_coordinator_t

    iems_node_t *-- iems_bess_t
    iems_node_t *-- iems_pcs_controller_t
    iems_node_t *-- iems_bms_cluster_engine_t
    iems_node_t *-- iems_fire_safety_interlock_t
    iems_node_t *-- iems_microgrid_coordinator_t
```

---

## 2. 核心聚合根与实体 (Aggregates & Entities)

### 2.1 产品运行态聚合根 (`iems_node_t`)
- 节点是调用方存储结构（`iems_node_storage_t`），由 `iems_node_create_in` 创建，持有 BMS、PCS、协调器、消防、PCS 分派器与看门狗统计；
- 控制写经节点安全梯（阴影/写闸/看门狗/消防/BMS/SOC/额定）后才到执行端口。

### 2.2 储能系统聚合 (`iems_bess_t`)
- 固定 20 柜的调用方存储聚合（`IEMS_BESS_MAX_CABINETS`），包含仲裁与功率分配状态机、SOC 策略与 BESS 端口；
- 当前节点接入状态见 `docs/architecture/06-product-domains.md`（BESS 聚合已编译但尚未接入节点）。

### 2.3 电池安全包络与消防 (`iems_bms_cluster_engine_t` / `iems_fire_safety_interlock_t`)
- BMS 簇引擎按 `BMS_RACK_FIELD_*` 有效位评估单体极值、SOC/SOH 与热失控分级；
- 消防联锁按 100ms 周期 tick 评估有效输入；险情锁存 `is_pcs_emergency_stop` 并关闭写闸，经 SAFETY 路由下发零功率。

### 2.4 变流器工作模式 (`iems_pcs_mode_t`)
- `PCS_MODE_STANDBY`: 待机；
- `PCS_MODE_GRID_PQ`: 并网恒功率 PQ；
- `PCS_MODE_ISLAND_VF`: 离网 VF 孤岛黑启动；
- `PCS_MODE_VSG`: 虚拟同步机；
- `PCS_MODE_FAULT`: 故障停机保护。

---

## 3. 统一语言对照表 (Ubiquitous Language Dictionary)

| 术语 (中文) | 英文术语 (Ubiquitous Term) | 代码符号 / 结构体 | 物理量纲 / 数据类型 | 业务定义与含义 |
|---|---|---|---|---|
| **储能变流器** | Power Conversion System (PCS) | `iems_pcs_controller_t` | `domain/iems_ess/include/iems_pcs_controller.h` | 双向交直流变换装置，负责电池与电网之间的能量双向流动 |
| **电池管理系统** | Battery Management System (BMS) | `iems_bms_cluster_engine_t` | `domain/iems_ess/include/iems_bms_cluster_engine.h` | 监测电芯电压、温度、均衡状态并计算充放电极限功率 |
| **储能柜聚合** | BESS Aggregate | `iems_bess_t` | `domain/iems_ess/include/iems_bess_aggregate.h` | 多柜仲裁、功率分配与状态机 |
| **荷电状态** | State of Charge (SOC) | `iems_soc_policy.h` 中的策略函数 | `%` / `double` | 电池剩余电量占额定可用容量的百分比；SOC 限制单一策略源在 `domain/iems_ess/include/iems_soc_policy.h` |
| **防逆流控制** | Anti-Reverse Flow / Zero Export | `iems_coordinator_strategies.c` | `targets/iems/app/iems_coordinator_strategies.c` | 防止储能或光伏向上一级电网反向倒送电的控制闭环（观察/写闸控制） |
| **削峰填谷** | Peak Shaving & Valley Filling | `iems_tou_demand.c` | `domain/iems_ess/src/iems_tou_demand.c` | 低电价/低负荷时充电，高电价/高负荷时放电的经济调度 |
| **模型预测控制** | Model Predictive Control (MPC) | `iems_multi_pcs_dispatcher_t` | `domain/iems_ess/include/iems_multi_pcs_dispatcher.h` | PCS 功率分派与爬坡限制（MPC/分派能力以当前实现为准） |

---

## 4. 应用程序装配与生命周期编排 (App Assembler & Lifecycle)

对齐 Clean Architecture 与 Composition Root 纯粹性要求，`targets/iems/app/main.c` 是产品入口，系统装配全流程收敛于 `targets/iems/app/assembly.c` 与 `targets/iems/app/iems_app.c`：

| 装配阶段 | 核心组件 | 职责描述 |
|---|---|---|
| **Phase 1: 聚合根装配** | `iems_node_t` | 实例化产品聚合根，组装 BMS、PCS、Coordinator、FireSafety、PCSDispatcher 子聚合 |
| **Phase 2: 数据底座与可靠性** | `datahub_t`、`point_store` | 进程内事件环、最新值表、WAL 持久化、快照恢复与周期性内存压实 |
| **Phase 3: 调度总线与驱动** | `bus_orchestrator_t`、`driver_manager_t` | 注入 ModbusRTU/IEC104 等驱动适配，按通道清单配置 Master/Slave 物理总线与 I/O 内存池 |
| **Phase 4: 本地持久化与流计算** | `sqlite_svc_t`、`stream_engine_t` | 加载本地 SQLite 存储，装配 StreamEngine 计算管道与自律控制回调 |
| **Phase 5: 应用平台与北向互联** | 应用宿主/应用管理、`northbound_mgr_t` | 装配应用宿主与授权，构建 MQTT/IEC104/Modbus/698 等北向与 UDS 管理面 |
| **Phase 6: 伴随通道与定时驱动** | libuv pipe/timer | 开放 UI 伴随 Socket，启动总线重连、任务加载、影子寄存器心跳巡检定时器 |

---

## 5. 控制写路径白名单与聚合根守卫 (Control Write Whitelist)

根据 ADR-0010 与防逆流/微网安全要求，**任何改变物理设备状态或目标功率的写操作，严禁直接旁路下发**。

### 5.1 控制写入口白名单
| 目标语义 | 合法入口 API (聚合根领域方法) | 保护的不变量 |
|---|---|---|
| **PCS 充放电功率调度** | `iems_node_dispatch_power`、`iems_node_apply_pcs_command` | 消防联动闭锁、BMS 分级热失控跳闸/降额、SOC 边界截断、多机分摊、写闸与看门狗门控 |
| **微网/储能紧急跳闸** | `iems_node_emergency_trip` | 置位消防阶段三释放/急停锁存、关闭写闸、PCS 模式置 FAULT 并停机归零 |
| **BMS 状态遥测更新** | `iems_node_update_bms_rack` | 多簇单体极差均衡校验、系统平均 SOC 刷新、簇间热失控安全不变量重估 |

### 5.2 物理下发与 CI 门禁规则
- 业务/流计算下发控制时经 `iems_control_loop_apply` / `iems_node_apply_pcs_command`，必须最终进入 `iems_node_dispatch_power` 安全梯；
- 只有经过领域裁决允许的功率（`actual_kw`），才允许通过执行端口写入南向寄存器；
- CI 门禁（`ci/scripts/check_aggregate_boundary.py` 等）严格扫描源码：
  1. 禁止在 `targets/` 任何业务代码中绕过聚合根直接对 `IEMS_TAG_PCS_CONTROL` 触发 `datahub_publish`；
  2. 禁止在 `targets/` 非授权适配器中直接调用 `edge_api_write_tag`；
  3. 禁止解引用 `iems_node_t` 内部私有子聚合结构体。

---

## 6. 控制环路延迟预算与看门狗规范 (Control Loop Latency Budget & Watchdog - AEP-407)

工商业储能与微电网涉及高压电气与消防安全，控制闭环必须有明确的截止时间（Deadline）与超限降级行为。

### 6.1 控制环路延迟预算表

下表是 AEP-407 设计目标预算；当前运行时代码统一用节点看门狗预算（默认 `watchdog_budget_us=10000`，即 10ms，见 `targets/iems/app/iems_node.c`）判定单步超时。

| 控制环路场景 | 触发源 | 决策与执行链条 | 截止时间预算 (P99) | 超时/卡顿降级行为 (Fail-Safe) |
|---|---|---|---|---|
| **紧急跳闸 / 消防联动** | 气体释放 / 烟雾传感器 / 硬件急停 | 传感器中断 → `iems_node_emergency_trip` → PCS 停机 & 高压脱扣 | **≤ 5 ms** (5000 μs) | 硬件硬线直跳；软件状态标记 FAULT 并报警 |
| **防逆流安全闭环** | PCC 关口表功率倒送 | 采样 → `iems_node_dispatch_power` → PCS PQ 控功率 | **≤ 10 ms** (10000 μs) | 触发看门狗降级，强制 PCS 功率归零并闭锁 |
| **BMS 热失控保护** | 电芯温度 > 55°C / 压差 > 500mV | 遥测帧到达 → `iems_node_update_bms_rack` → 聚合根评估 → 裁决阻断 | **≤ 10 ms** (10000 μs) | 强制拒绝下发充放电，PCS 停机 |
| **变压器需量削峰** | 变压器负荷越限 | 遥测计算 → 需量控制器 → 储能顶峰放电下发 | **≤ 100 ms** (100000 μs) | 保持前次安全值；若超 500ms 则进入保护降额 |
| **峰谷价差套利调度** | 阶梯电价时钟 / 运筹计划 | 计划触发 → MPC 求解分摊 → 各 PCS 单元分配 | **≤ 500 ms** (500000 μs) | 放弃本轮优化，维持当前基线模式 |

### 6.2 看门狗监测与降级防护机制
1. **高精度耗时追踪**:
   - 每次调用 `iems_node_dispatch_power` 或 `iems_node_emergency_trip` 时记录单步耗时（`last_cycle_us` / `max_cycle_us`，定义在 `targets/iems/app/iems_node.h`）；
   - 超预算时累计 `watchdog_trips` 并置位 `watchdog_degraded = true`。
2. **看门狗安全降级 (Watchdog Degradation)**:
   - 默认看门狗安全预算为 **10000 μs (10 ms)**；
   - 处于降级状态期间，后续写调度被拒绝（`iems_node_dispatch_power` 返回 `-4`）并将输出功率置零（0.0 kW），确保电气设备处于零功耗安全态；
   - 需由外部健康监控调用 `iems_node_reset_watchdog_degrade` 后方可恢复正常调度。
