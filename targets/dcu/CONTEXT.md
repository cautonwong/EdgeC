# DCU 限界上下文规范 (Smart Distribution Controller Context)

> **所属域**: 配电智能融合终端 / 低压能源控制器 (TTU)  
> **设计模式**: Domain-Driven Design (DDD) & Clean Architecture  
> **代码物理路径**: `targets/dcu/`（`app/` 组合根与产品实现、`mappings/` 698 注册表与对象模型、`generated/` hx 生成物、`systemd/` 单元）

---

## 1. 领域模型全景 (Domain Model Overview)

DCU 领域负责国网/南网台区低压配电网的智能化监控、四遥测控、停电主动上报及 DL/T 698.45 / ESAM 规约交互。当前实现由以下真实类型承载：

- **运行态聚合根**: `dcu_node_t`（`targets/dcu/app/dcu_node.h`；结构体布局在私有实现内，外部通过 `dcu_node_create_in` 等入口操作），统一持有档案、轮询、事件监测、Storage 与 DataHub 端口。
- **停电检测与 last-gasp**: `dcu_outage_detector_t`（`domain/dcu_grid/include/dcu_outage_detector.h`）。
- **事件与 SOE**: `dcu_soe_event_engine_t` 与 `dcu_soe_event_record_t`（`targets/dcu/app/dcu_soe_event_engine.h`）。
- **继电器控制决策**: `domain/dcu_grid/include/dcu_relay_control.h` 中的 `dcu_relay_control_plan`（纯领域，输入方法号/继电器 OAD/表地址得到跳闸或合闸命令）。
- **698 对象模型与值**: `dcu_698_object_t`（`targets/dcu/mappings/dcu_698_object_model.h`）与 `dcu_value_t`（`targets/dcu/app/dcu_698_var.h`）。
- **ESAM 软件模拟**: `dcu_esam_t`（`targets/dcu/app/dcu_security.h`）；无硬件来源，698 面按类定义回 DAR 5。

> 历史说明（旧稿）：早期文档中的独立线损/拓扑、负荷控制、数据融合、纵向/横向任务、四遥外设管理等模块已于 2026-12-21 review #20 删除（无生产调用者）；电能质量引擎保留在 `domain/dcu_grid/src/dcu_power_quality.c`，当前仅经 `targets/dcu/app/dcu_698_harmonic.c` 接入且更新函数无调用者（见 `docs/architecture/06-product-domains.md`）。

---

## 2. 核心聚合根与实体 (Aggregates & Entities)

### 2.1 台区与采集运行态 (`dcu_node_t`)
- `dcu_node_t` 是 DCU 产品运行态聚合根；
- 由组合根注入档案、轮询源、存储与端口；`dcu_node_config_t` 中 `point_store` / `point_slots` 为调用方分配存储，所有权转移给节点（`targets/dcu/app/dcu_node.h`）。

### 2.2 四遥测控与继电器 (`dcu_relay_control`)
- 698 OI 8000 继电器控制（表 A.9 方法 129/130/131）由 `dcu_relay_control_plan` 归一为跳闸/合闸命令；127/128 返回 `DCU_RELAY_UNSUPPORTED`，无真实 DO 通道/未映射返回 `DCU_RELAY_HW_GATED`（fail-closed）。
- 产品接线在 `targets/dcu/app/dcu_698_class_control.c` 与 `targets/dcu/app/dcu_node.c`；OI 8000 遥控 fail-closed，其他 ACTION 已接线但标准一致性见 `docs/design/DCU_698_DEVIATIONS.md` 与 AUDIT-02..04。

### 2.3 停电与事件记录 (`dcu_outage_detector_t` / `dcu_soe_event_engine_t`)
- 停电侦测在 `domain/dcu_grid/src/dcu_outage_detector.c`，产品桥接在 `targets/dcu/app/dcu_698_outage_bridge.c`；
- SOE 引擎在 `targets/dcu/app/dcu_soe_event_engine.c`，环形缓冲与事件码（含 `0x3011` last-gasp）定义在 `targets/dcu/app/dcu_soe_event_engine.h`。

---

## 3. 统一语言对照表 (Ubiquitous Language Dictionary)

| 术语 (中文) | 英文术语 (Ubiquitous Term) | 代码符号 / 结构体 | 头文件 / 规约标识 | 业务定义与含义 |
|---|---|---|---|---|
| **台区节点** | DCU Node / Distribution Area | `dcu_node_t` | `targets/dcu/app/dcu_node.h` | DCU 产品运行态聚合根，统一持有档案、存储、轮询与 DataHub 端口 |
| **继电器控制** | Relay Control (4-Tele) | `dcu_relay_control_plan`、`edge_relay_command_t` | `domain/dcu_grid/include/dcu_relay_control.h`、`domain/dcu_grid/include/edge_relay_port.h` | OI 8000 遥控决策归一与 fail-closed 处理 |
| **停电主动上报** | Outage Proactive Report | `dcu_outage_detector_t` | `domain/dcu_grid/include/dcu_outage_detector.h` / DLT698 `0x3011` | 终端掉电瞬间利用超级电容侦测并生成停电事件 |
| **事件顺序记录** | Sequence of Events (SOE) | `dcu_soe_event_engine_t`、`dcu_soe_event_record_t` | `targets/dcu/app/dcu_soe_event_engine.h` | 带时标的开关变位、失压或过流告警历史记录 |
| **国密安全单元** | ESAM Security Module | `dcu_esam_t` | `targets/dcu/app/dcu_security.h` / DLT698 `0xF100` | 软件模拟保留 C API；698 面无硬件来源，按类定义如实回 DAR 5 |
| **698 对象与类型值** | 698 Object & Typed Value | `dcu_698_object_t`、`dcu_value_t` | `targets/dcu/mappings/dcu_698_object_model.h`、`targets/dcu/app/dcu_698_var.h` | DL/T 698.45 接口类对象行、掩码与带量纲/A-XDR 标签的值模型 |
| **文件传输会话** | 698 File Transfer (F001) | `dcu_698_file_start`、`dcu_698_file_write_block`、`dcu_698_file_read_block` | `targets/dcu/app/dcu_698_file.h` | 内存分块文件会话（M7/M8/M9）；无持久化/激活/回滚来源时回 DAR 5 或方法不广告 |

---

## 4. 当前实现与 698 覆盖状态

本节只写与当前代码一致的事实，细节见所列文件与设计文档。计划与排期不在本文件维护。

### 4.1 模块分组

对应 `targets/dcu/CMakeLists.txt` 与 `targets/dcu/app/`（入口 `targets/dcu/app/main.c`，组合根装配见 `targets/dcu/app/assembly.c`）：

| 分组 | 文件 | 职责 |
|---|---|---|
| 组合根与运行支撑 | `targets/dcu/app/main.c`、`targets/dcu/app/assembly.c`、`targets/dcu/app/config_load.c`、`targets/dcu/app/dcu_node.c`、`targets/dcu/app/dcu_pipeline_adapter.c`、`targets/dcu/app/dcu_clock_port.c`、`targets/dcu/app/dcu_runtime_self_exit.c` | 装配、生命周期、聚合根、流管道接入、系统时钟端口与自退出 |
| 采集与南向驱动 | `targets/dcu/app/dcu_inventory.c`、`targets/dcu/app/dcu_poller.c`、`targets/dcu/app/dcu_driver_adapter.c`、`targets/dcu/app/dcu_bus_adapter.c`、`targets/dcu/app/dcu_bus_source.c`、`targets/dcu/app/dcu_twin_source.c`、`targets/dcu/app/dcu_relay_map.c` | 档案加载、轮询、驱动注入、总线源、数字孪生合成源与继电器映射 |
| 存储与持久化 | `targets/dcu/app/dcu_storage.c`、`targets/dcu/app/dcu_task_store.c`、`targets/dcu/app/dcu_scheme_store.c`、`targets/dcu/app/dcu_report_scheme_store.c`、`targets/dcu/app/dcu_rule_store.c` | 最新值、冻结、事件、档案、任务/采集方案/上报方案/规则表（SQLite） |
| 698 对象模型与北向 | `targets/dcu/mappings/dcu_698_object_model.c`、`targets/dcu/app/dcu_north_adapter.c`、`targets/dcu/app/dcu_north_source.c`、`targets/dcu/app/dcu_router.c`、`targets/dcu/app/dcu_698_class_acq.c`、`targets/dcu/app/dcu_698_class_event.c`、`targets/dcu/app/dcu_698_class_control.c`、`targets/dcu/app/dcu_698_axdr.c`、`targets/dcu/app/dcu_698_scheme_axdr.c`、`targets/dcu/app/dcu_698_param.c`、`targets/dcu/app/dcu_698_appconn.c`、`targets/dcu/app/dcu_698_var.c`、`targets/dcu/app/dcu_698_record.c`、`targets/dcu/app/dcu_698_freeze.c`、`targets/dcu/app/dcu_698_freeze_cfg.c`、`targets/dcu/app/dcu_698_report.c`、`targets/dcu/app/dcu_698_rules.c`、`targets/dcu/app/dcu_comm_info.c` | 698 从站通道、对象表、类处理器、A-XDR 编解码、Class 8 参数、Class 20 ACL、记录分页、冻结、主动上报、规则缓存、云北向取数 |
| 业务与分析引擎 | `domain/dcu_grid/src/dcu_outage_detector.c`、`domain/dcu_grid/src/dcu_power_quality.c`、`domain/dcu_grid/src/dcu_relay_control.c`、`targets/dcu/app/dcu_soe_event_engine.c`、`targets/dcu/app/dcu_event_monitor.c`、`targets/dcu/app/dcu_698_outage_bridge.c` | 停电、电能质量、继电器、SOE、事件监测与停电桥接 |
| 运维与安全 | `targets/dcu/app/dcu_heartbeat.c`、`targets/dcu/app/dcu_app_daemon.c`、`targets/dcu/app/dcu_discovery.c`、`targets/dcu/app/dcu_security.c`、`targets/dcu/app/dcu_app_platform.c`、`targets/dcu/app/dcu_app_host_ports.c` | 心跳、应用守护、表计搜表发现、软件 ESAM 安全接口与应用平台（DCU 部署缺口见 `docs/architecture/01-system-context.md`） |

### 4.2 698 北向覆盖

从站在 `targets/dcu/app/dcu_north_adapter.c` 的 `dcu_north_slave_attach` 装配（`bus_orchestrator_setup_slave`），UDS 监听 `DCU_NORTH_SOCK`（缺省 `/tmp/dcu_north_slave.sock`）；云北向在同一文件的 `dcu_north_cloud_attach`。两者由组合根接线。

| 服务 | 状态 | 依据 |
|---|---|---|
| 帧校验（HCS 与 FCS） | 已实现（含 CBMC 证明） | `components/dlt698_codec/src/dlt698_codec.c`（`dlt698_decode_frame_ex`、`dlt698_calculate_fcs`） |
| GET-Request-Normal | 已实现（优先 `resolve_axdr`，标量回落 `resolve`） | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_handle_get_request`）、`targets/dcu/app/dcu_698_axdr.c`（`dcu_north_resolve_axdr`） |
| GET-Request-NormalList | 已实现，逐项 ACL 校验与结果/DAR 应答 | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_handle_get_request`、`DLT698_CHOICE_GET_NORMAL_LIST`） |
| GET-Request-Record（RSD / RCSD） | 已实现，支持记录分页流式应答 | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_handle_get_record`）、`targets/dcu/app/dcu_698_record.c`（`dcu_698_record_begin` / `dcu_698_record_row` / `dcu_698_record_end`） |
| SET-Request（Normal） | 已实现（Class 8 白名单参数与事件属性走 `accept_axdr`） | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_handle_set_request`）、`targets/dcu/app/dcu_698_axdr.c`（`dcu_north_accept_axdr`）、`targets/dcu/app/dcu_698_param.c` |
| ACTION-Request（Normal） | 已实现（档案/任务/方案/规则/冻结/控制按 OI 路由，未实现方法如实回 DAR 2/5） | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_req_slave_exchange` `DLT698_SVC_ACTION_REQ`）、`targets/dcu/app/dcu_north_adapter.c`（`dcu_north_accept_action`） |
| CONNECT-Request | 已实现（建立 Class 20 会话并加载对象列表 ACL） | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_handle_connect`） |
| RELEASE-Request | 已实现（释放会话并复位待确认上报状态） | `infra/drivers/io_drivers/src/driver_dlt698.c`（`_handle_release`） |
| REPORT.notification / REPORT-Response | 已实现（活动连接周期轮询、单帧待确认防堆叠与超时解锁） | `infra/drivers/io_drivers/src/driver_dlt698.c`（`dlt698_req_tick`、`DLT698_SVC_REPORT_RES`）、`targets/dcu/app/dcu_698_report.c`（`dcu_698_report_next`） |
| Class 20（`0x4400`）ACL | 已实现（`0x44000200` 对象列表为唯一权限源，未授权直接 DAR 3） | `targets/dcu/app/dcu_698_appconn.c`（`dcu_698_appconn_object_list`、`dcu_698_appconn_resolve`）、`infra/drivers/io_drivers/src/driver_dlt698.c`（`_acl_check`） |

对象表由 `targets/dcu/mappings/dcu_698_registry.yaml` 经 `hx schema gen` 生成（**514** 行，覆盖 514-OI 目录，含 11 个 Class 8 白名单参数 OI）；Class 20 ACL 由同一 YAML 生成并广告 **150** 个对象（上限 `EDGE_SLAVE_ACL_MAX_OBJECTS = 224`，`0x4400` 作为对象表外例外特判）。类型化读取在 `targets/dcu/app/dcu_698_var.c`，从站端口定义在 `components/edge_session/include/edge_slave_plane.h`（详见 `docs/adr/0013-698-slave-axdr-port.md`、`docs/adr/0014-698-slave-record-port.md`、`docs/adr/0015-appconn-session-acl.md`、`docs/adr/0016-variable-value-shapes.md`、`docs/adr/0017-698-slave-report-port.md`）。

F001 文件传输的当前实现：`dcu_698_file_start`（M7）/ `dcu_698_file_write_block`（M8）/ `dcu_698_file_read_block`（M9）使用内存分块会话（`targets/dcu/app/dcu_698_file.c`）；M4/M10、持久化/激活/回滚无来源时回 DAR 5 或方法不广告，详见 `docs/design/DCU_698_DEVIATIONS.md`。

### 4.3 CBMC 形式化证明

- 清单：`formal/manifest/dcu.tsv`（当前 23 行：8 proof / 8 cover / 7 function，覆盖 8 个 CBMC 工件；每行 property_count 与 sync 以 manifest 为准）
- 线束示例：`formal/cbmc/dlt698_decode.c`（CBMC 5.12，`--unwind 33`，`max_len 32`）
- 覆盖目标：`components/dlt698_codec/src/dlt698_codec.c` 的 `dlt698_decode_frame_ex` 与 `dlt698_calculate_fcs`
- 验证模式：`proof`（缓冲区越界与契约码，manifest 记录 2952 properties）、`cover`（合法帧解码路径可达，防空洞证明）、`function`（`fcs_reject` 入口验证合法帧接受且损坏 HCS/FCS 必拒绝）
- 负例变异：`formal/cbmc/negative/dlt698_guard_mutation.sh`（由 `ci/scripts/check_formal.sh` 与 `ci/scripts/check_formal_negative.sh` 校验）

### 4.4 设计文档

- 北向现状与缺口：`docs/design/NORTHBOUND_ARCHITECTURE.md`
- 对象模型与 A-XDR：`docs/design/DCU_698_OBJECT_MODEL.md`
- 标准—产品差异与偏差：`docs/design/DCU_698_DEVIATIONS.md`、`docs/design/DCU_698_CLASS_RECONCILIATION.md`
- OI 目录与 OAD 状态：`docs/design/DCU_698_OI_CATALOG.md`、`docs/design/DCU_698_OAD_STATUS.md`
- 覆盖核查：`docs/design/DCU_698_COVERAGE_AUDIT.md`
- 计划：`docs/plans/2026-11-21-dcu-698-production-plan.md`
