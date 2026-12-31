# EdgeC 战略限界上下文地图 (Context Map)

> **版本**: 2.0（2026-12-30 复核，对齐 ADR-0010 / ADR-0019 与当前实现）
> **状态**: Accepted / Active
> **架构基准**: DDD、六层依赖方向（`ENDSTATE.md` §2）、消费者定义端口

---

## 1. 全局架构战略全景 (Strategic Overview)

EdgeC 是面向工业边缘设备的用户态运行时。当前产品为 DCU、IEMS、FTU、DTU
（FTU/DTU 共享 `domain/dist_terminal` 薄剖面），共享 `foundation/`、`components/`、
`domain/` 与 `infra/`。全局契约编译器、数字 TagID、跨进程影子表与多后端路由器已按
ADR-0010 / ADR-0019 废除（旧稿）；数据面使用进程内 `point_store` 最新值与 memfd
事件环，不通过 `/dev/shm` 与 Go/UI 共享影子内存。

```mermaid
graph TD
    subgraph "Shared Runtime / Components"
        DataHub["DataHub Context<br/>(进程内 memfd 事件环 + point_store)"]
        EdgeIO["EdgeIO & Driver Context<br/>(南向协议栈 / 驱动管理器 / NetBuf)"]
    end

    subgraph "Smart Distribution Context (DCU)"
        DCU["DCU Context<br/>(配网智能融合终端 / 四遥 / 停电与 SOE / DL/T 698.45)"]
    end

    subgraph "Industrial ESS / Microgrid Context (IEMS)"
        IEMS["IEMS Context<br/>(工商业储能 / PCS / BMS / 防逆流 / 峰谷套利)"]
    end

    subgraph "Northbound Management"
        Cloud["Northbound Cloud / SCADA<br/>(主站 / MQTT / IEC104 / DL/T 698 从站)"]
    end

    DCU -->|Shared Runtime / 进程内 API + 端口| DataHub
    IEMS -->|Shared Runtime / 进程内 API + 端口| DataHub

    EdgeIO -->|Upstream / ACL| DCU
    EdgeIO -->|Upstream / ACL| IEMS

    DCU -->|Customer-Supplier| Cloud
    IEMS -->|Customer-Supplier| Cloud
```

---

## 2. 限界上下文定义 (Bounded Contexts)

### 2.1 共享运行时 (Shared Runtime: DataHub & Core Infrastructure)
- **定位**: 跨产品复用的进程内数据面组件与基础库，不是跨进程共享内存服务。
- **职责**:
  - `components/edge_core` 的 DataHub 维护进程私有 memfd 事件环（POD-only
    `stream_event_t`，`components/edge_core/include/datahub.h`）与进程内订阅引擎；
  - 最新值由每产品实例化的调用方分配 `point_store`
    （`components/data_plane/point_store/include/point_store.h`）承载，不存于 DataHub，
    也不存在跨进程影子表；
  - 后端通过 `datahub_ops_t` 虚表注入（`components/edge_core/include/datahub_ops.h`）：
    DDS 后端在编译可用时由组合根注入，缺失或非 SHM 后端回退 SHM 并记录告警；
    MQTT 属于北向传输，不再作为 DataHub 后端；
  - 不再承载全局契约运行时、TagID 哈希寻址或 Hot-Schema；对象语义字典在
    `catalog/semantic-dict/`，产品点表在 `targets/<p>/mappings/`。
- **上下游关系**: 所有产品域（DCU / IEMS）对 DataHub 均为 **Shared Runtime** 关系；
  组件只通过消费者定义端口访问，不直接依赖产品内部结构。

### 2.2 配电智能融合终端上下文 (DCU Context)
- **业务定位**: 国家电网 / 南方电网低压配电网台区智能化核心节点（能源控制器 / TTU）。
- **核心聚合**:
  - **四遥测控与继电器控制**: 698 OI 8000 继电器控制经
    `domain/dcu_grid/include/dcu_relay_control.h` 归一为跳闸/合闸，未映射/无 DO 通道按
    fail-closed 处理；`targets/dcu/app/dcu_698_class_control.c` 接线；
  - **停电主动上报与 SOE 事件聚合**: `domain/dcu_grid/src/dcu_outage_detector.c`、
    `targets/dcu/app/dcu_soe_event_engine.c`、`targets/dcu/app/dcu_698_outage_bridge.c`；
  - **规约管理与对象模型聚合 (DL/T 698.45 & Class 20 ACL)**:
    `targets/dcu/mappings/dcu_698_registry.yaml` 单一来源生成
    `targets/dcu/generated/dcu_698_counts_gen.h`（**514** 行对象表、**150** 个 Class 20
    ACL 广告对象、11 个 Class 8 参数 OI）；从站支持 GET-Normal/List/Record、SET、
    ACTION、CONNECT/RELEASE、REPORT.notification；`F100`（ESAM）无硬件/安全会话来源，
    698 面按类定义如实回 DAR 5（软件模拟仅保留 C API）；
  - **F001 文件传输**: `targets/dcu/mappings/dcu_698_object_model.c` 与
    `targets/dcu/app/dcu_698_file.c` 已实现 M7 启动 / M8 写块 / M9 读块（内存分块会话）；
    仅 M4/M10、持久化/激活/回滚按当前约定回 DAR 5 或方法不广告；
    `docs/design/DCU_698_DEVIATIONS.md` 记录逐项偏差；
  - **形式化证明**: `formal/manifest/dcu.tsv` 覆盖 698 解码/记录/上报/请求/响应编码等
    CBMC 工件与负例（以 manifest 实值为准）。
- **详见**: [targets/dcu/CONTEXT.md](targets/dcu/CONTEXT.md)

### 2.3 工商业储能与微电网上下文 (IEMS Context)
- **业务定位**: 工商业光储充综合微电网、集装箱储能系统（BESS）与多源能量管理系统。
- **核心聚合**:
  - **储能系统与电池安全聚合**: `domain/iems_ess/include/iems_bms_cluster_engine.h`、
    `domain/iems_ess/include/iems_fire_safety_interlock.h`、`targets/iems/app/iems_node.c`；
  - **变流器协调与并离网聚合**: `domain/iems_ess/include/iems_pcs_controller.h`、
    `domain/iems_ess/include/iems_multi_pcs_dispatcher.h`；
  - **微电网能量调度聚合**: 防逆流、峰谷套利与需量策略在
    `targets/iems/app/iems_coordinator_strategies.c`、`targets/iems/app/iems_strategy_*.c`；
    BESS 聚合 `domain/iems_ess/src/iems_bess_aggregate.c` 已具备状态机与端口，节点接入状态
    见 `docs/architecture/06-product-domains.md`。
- **详见**: [targets/iems/CONTEXT.md](targets/iems/CONTEXT.md)

---

## 3. 上下文映射关系 (Context Relationships)

| 源上下文 | 目标上下文 | 关系模式 | 交互通道 | 契约与防腐机制 |
|---|---|---|---|---|
| **EdgeIO (南向驱动)** | **业务产品域 (DCU/IEMS)** | **Upstream-Downstream + ACL** | `NetBuf` / 回调 | 通过消费者端口与映射适配解耦，业务层不直接触碰协议栈原始私有指针 |
| **业务产品域** | **DataHub / point_store** | **Shared Runtime (进程内)** | 进程内 API / VTable / 端口 | 使用行业原生标识（698 OAD、645 DI、Modbus 地址）到产品内 `point_store` handle 的映射；不存在全局唯一 TagID 或契约查表库 |
| **业务产品域** | **Northbound Cloud** | **Customer-Supplier** | MQTT / IEC104 / DL/T 698 从站 / 645 / Modbus | 统一采用带时间戳的标准 Envelope 与规约帧 |

---

## 4. 统一语言与术语演化公约 (Ubiquitous Language Charter)

1. **测点标识**: 使用行业原生标识（DL/T 698.45 OAD、DL/T 645 DI、Modbus 寄存器、
   IEC 104 IOA）并在产品内映射为稠密 `point_store` handle；不存在全局数字
   `TagID` 或全局契约表（ADR-0010）。对象语义字典以 `catalog/semantic-dict/` 为唯一来源，
   产品映射在 `targets/<p>/mappings/`；旧稿中的 `contracts/schema/domains/*.yaml`
   不是当前真理源（该目录不存在）。
2. **物理真实性 (Physical Truth Only)**: 严禁使用 Mock 或写死常数，所有遥测必须溯源至
   物理寄存器、协议对象或产品 `point_store` 槽位。
3. **六层依赖方向与平面隔离**: 按 `ENDSTATE.md` §2 的 `targets -> components -> domain
   <- infra`、全层依赖 `foundation` 约束，业务不变量不反向依赖基础设施实现；跨层通过
   消费者定义端口交互。
