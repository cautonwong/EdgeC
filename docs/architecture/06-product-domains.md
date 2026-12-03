# 06 产品域

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。产品设计声明与代码不一致的地方明确标出。

## 1. 产品与边界

三个产品各有独立可执行文件与组合根，共享 foundation、DataHub、IO、北向与流组件。它们不是一个二进制加配置，而是三个根（`CMakeLists.txt:271-273`）。

| 产品 | 代码落点 | 运行形态 |
|---|---|---|
| DCU | `cmd/dcu` | 单进程，698 从站，轮询采集 |
| IEMS | `cmd/iems` | 单进程，应用宿主，多协议北向 |
| SmartBox | `cmd/smart_box` | 单进程，标签 IO 加 MQTT，WASM 演示 |

产品差异目前落在代码里，不落在配置里。三个 `prj.conf` 只有注释不同，构建默认还固定使用 IEMS 配置（`CMakeLists.txt:54-56`，D-01）。仓库没有客户分叉分支，部署差异靠现场 manifest 与环境变量。

## 2. DCU

### 装配

入口 `cmd/dcu/main.c:79`。节点是调用方存储结构（`cmd/dcu/dcu_node.c:31-65`），创建在 `dcu_node_create_in`（`:324`）。`main` 负责节点、总线、驱动、仲裁器、`edge_api`、北向、流引擎与心跳（`cmd/dcu/main.c:122-211`）。

### 核心域

| 域 | 代码 | 运行时状态 |
|---|---|---|
| 698 对象模型 | `cmd/dcu/dcu_698_object_model.c`、`dcu_698_axdr.c`、`dcu_698_class_*.c` | 已接线 |
| 从站 ACL | `cmd/dcu/dcu_698_appconn.c` | 已接线 |
| 四遥与遥控 | `cmd/dcu/dcu_698_class_control.c`、`dcu_node.c:694-760` | OI 8000 遥控 fail-closed，只有演示模式写硬件；4300、组与 F001 ACTION 已接线，标准一致性见 AUDIT-02..04 |
| 停电与 SOE | `cmd/dcu/dcu_outage_detector.c`、`dcu_soe_event_engine.c`、`dcu_698_outage_bridge.c` | 已接线 |
| 台区线损与拓扑 | `cmd/dcu/dcu_topology_lineloss.c` | 仅测试 |
| 负荷控制 | `cmd/dcu/dcu_load_control.c` | 仅自身与测试 |
| 电能质量 | `cmd/dcu/dcu_power_quality.c` | 仅经 `dcu_698_harmonic.c`，其更新函数无调用者 |
| 数据融合、纵向与横向任务、698 管理引擎、应用守护 | `dcu_data_fusion_engine.c`、`dcu_vertical_tasks.c`、`dcu_horizontal_tasks.c`、`dcu_dlt698_mgmt_engine.c`、`dcu_app_daemon.c` | 未接线 |

### 698 对象模型

对象表 `g_objects[]` 在 `cmd/dcu/dcu_698_object_model.c:144`，计数宏在 `:672`，公开计数在 `:754`。当前 155 行，测试断言在 `tests/test_dcu_698_object_model.c:110`。

会话 ACL 表 `k_objects[]` 在 `cmd/dcu/dcu_698_appconn.c:122`，计数在 `:232-236`，当前 150 项，测试断言在 `tests/test_dcu_698_appconn.c:41`。Class 8 参数白名单 11 个 OI（`cmd/dcu/dcu_698_param.h:24-30`）。

D-43 已收口：三张表仍手写，但由 `tests/fixtures/dcu_698_table_counts.h` 的声明头与
`ci/scripts/check_dcu_698_table_counts.py` 校验为同一真相；证据见 `docs/evidence/DCU-D-43/`。

### 遥测点

电表档案在 SQLite（`cmd/dcu/dcu_inventory.h:104-179`）。云端 metric 名在 `cmd/dcu/dcu_698_var.c:36`。继电器 OAD 到表地址与 DO 通道的映射在 `cmd/dcu/dcu_relay_map.h:22`、`:33`，默认空，只能通过 API 或测试填充（`cmd/dcu/dcu_node.c:505`、`:505`）。

### 不变量

| 不变量 | 执行位置 | 状态 |
|---|---|---|
| 遥控必须先在线、再查 OI 白名单、再交帧 | `cmd/dcu/dcu_node.c:698-750` | 演示路径成立 |
| OI 8000 遥控 ACTION 不得静默成功 | `cmd/dcu/dcu_698_class_control.c:33-62` | 成立，OI 8000 全部拒绝；其他 ACTION 已接线 |
| SOE 顺序与快照一致 | `cmd/dcu/dcu_soe_event_engine.c:15-50` | 环形缓冲成立；活动计数未按 OAD 或地址建键 |
| 线损 = 供入减供出 | `cmd/dcu/dcu_topology_lineloss.c:88-104` | 算法成立，产品不运行 |

### 地址表

- 645 地址表 `s_meter_addr_bcd` 是档案的投影，由 `dcu_driver_adapter_set_meters` 从 `meters[0..count)` 重建（`cmd/dcu/dcu_driver_adapter.c:48-71`）：启动加载后由组合根登记一次（`cmd/dcu/main.c:142`），运行期每次 6000 档案方法返回前重建（`cmd/dcu/dcu_698_class_acq.c:427-439`，含批量/落库失败的回滚路径）。总线源仍按档案数组下标提交（`cmd/dcu/dcu_bus_source.c:161-166`），表条数与档案下标因此保持同步；D-62 已修复。

## 3. IEMS

### 装配

入口 `cmd/iems/main.c:27`，125 行。装配在 `iems_app_assemble`（`cmd/iems/iems_app.c:394`）。节点 `iems_node_t` 是聚合根载体（`cmd/iems/iems_node.c:17-42`），持有 BMS 簇、PCS 控制、协调器、消防、PCS 分派器与看门狗。

### 聚合与策略

| 聚合或策略 | 代码 | 运行时状态 |
|---|---|---|
| 节点执行门 | `cmd/iems/iems_node.c:446-512` | 已接线 |
| 看门狗降级 | `cmd/iems/iems_node.c:211-221`、`:350` | 已接线 |
| 消防二级以上拒绝 | `cmd/iems/iems_node.c:365` | 已接线 |
| 消防 v3 立即 trip | `cmd/iems/iems_fire_safety_interlock.c:81-102`；`cmd/iems/iems_app_lifecycle.c:46-72` | 2026-12-01 已接产品 tick；任一有效险情同拍置 `is_pcs_emergency_stop`；trip 仅标志位、无执行器；B1 未到，功能闭环待 B1 |
| SOC 截止（coordinator bounds） | `cmd/iems/iems_node.c:402-414` | 已接线 |
| 策略组固定顺序仲裁 | `cmd/iems/iems_strategy_group.c:22` | 已接线，只观察 |
| TOU 与需量 | `cmd/iems/iems_tou_demand.c:83`、`:151` | 已接线，只观察 |
| 防逆流 | `cmd/iems/iems_coordinator_strategies.c:116-165` | 已接线，只观察 |
| SOC 保持 | `cmd/iems/iems_soc_keep.c:97` | 已接线 |
| PF 策略 | `cmd/iems/iems_pf_strategy.c:98` | 已接线 |
| EV hub | `cmd/iems/iems_ev_hub_step.c:45` | 已接线 |
| BESS 聚合 | `cmd/iems/iems_bess_aggregate.c:109`、`:727`、`:748`、`:834` | 编译但未接入节点 |
| BESS 循环与扩容 | `cmd/iems/iems_bess_cycle.c`、`iems_bess_expansion_*.c` | 未接入节点 |
| 优先级解析器 | `cmd/iems/iems_strategy_priority.c:48-55` | 仅测试 |
| 告警状态、调试工具、用户配置 | `iems_alarm_state.c`、`iems_alarm_registry.c`、`iems_commissioning_tool.c`、`iems_lc_user_cfg.c` | 未接线 |

### 控制链路是观察态

策略宿主在 `cmd/iems/iems_app.c:317-348` 装配，在 `cmd/iems/iems_app_lifecycle.c:46-72` 周期运行。输出只写日志（`:68`）。策略侧没有调用 `iems_node_apply_pcs_command`。

写总开关 `write_enable` 默认 false（`cmd/iems/iems_node.c:35`），setter 在 `:605`，产品代码没有调用者。只有 SAFETY 类命令可以写（`:454`、`:534-548`）。

这意味着当前 IEMS 的策略、BESS、PV、EV 代码不会真正指挥 PCS。代码与测试都在，产品运行路径没有闭合。这是 D-44。

### 安全与实时性缺口

除控制链路外，外部复核在当前树复核出四条：

1. 消防已按 v3 语义接线（`cmd/iems/iems_fire_safety_interlock.c:81-102`、`cmd/iems/iems_app_lifecycle.c:46-72`，D-51）：产品 100ms timer 调 `iems_fire_interlock_tick`，任一有效险情同拍置 `is_pcs_emergency_stop`，无险情同拍复位；trip 仅标志位、无执行器，evaluate 仍只被测试调用（`tests/test_iems_advanced_delivery.c:70`、`:79`、`:88`）。B1 消防点表未到，输入恒不可用，功能闭环待 B1。
2. MQTT 下行 `{p,v}` 只解析名称与值，无应用层身份字段、无命令 ID 防重放（`cmd/iems/iems_north_adapter.c:169-238`，D-52）。下行经 `submit_control` 到 `iems_node_write_tag`，聚合根路径完整；缺的是应用层鉴权与幂等，不是旁路。是否依赖 Broker 认证取决于部署。
3. 三个阻塞或延迟点：北向 accept 路径 `poll(20ms)`；destroy 路径 `usleep(10ms)` 循环；每次 IPC 鉴权同步查 SQLite（`cmd/iems/iems_north_listener.c:30-41`、`cmd/iems/iems_app_runtime.c:621-659`、`cmd/iems/iems_app_host_ports.c:28-35`，D-60）。前两项不在主循环同一路径；鉴权是否在主循环待测。
4. 告警注册表已接线（D-61 已修复）：类型只剩控制块（sizeof 361,528 B），字符串由调用方静态 arena 承载，启动按站点语言加载 `alarminfo/<lang>/alarm_def.json`，失败拒启（`cmd/iems/iems_alarm_catalog.c`、`cmd/iems/iems_app.c:320`）。

### SOC 不变量碎片化

SOC 限制出现在四个地方：

1. coordinator 的全局 SOC bounds，节点执行夹按它工作（`cmd/iems/iems_node.c:402-414`）；node 不再持有 98/5 字面量。
2. BESS 聚合的可配置四点窗口（`cmd/iems/iems_bess_aggregate.c:109-195`）。
3. 流参数 95/10（`cmd/iems/iems_app.c:174-175`、`modules/edge_stream/src/pipeline_loader.c:99-100`）。
4. SOC 保持策略的激活与停用（`cmd/iems/iems_strategy_host.c:87-93`）。

一个不变量有四个真相源，调整一个就会与其余冲突。D2 已把节点执行夹收到 coordinator bounds；四点 SOC 与流参数的收敛属 D-44 的后续部分。

### 点表与北向

点表 29 个名字（16 个密集点、5 个 EMS 系统点、8 个未映射的 v3 点），在 `cmd/iems/points/iems_point_model.c:8-51`，步长 16（`iems_point_model.h:35`）。云端 tag 21 个（`cmd/iems/iems_driver_adapter.c:550`）。Modbus 映射在 `:111`，IEC104 静态 4 IOA 表在 `iems_driver_adapter.h:153`、`:183`，槽位映射在 `:425`。

北向有 MQTT、Modbus 从站、IEC104、UDS 与 REST。细节见 05 与 07。

## 4. SmartBox

入口 `cmd/smart_box/main.c:18`。它直接调用通用组合根（`cmd/smart_box/main.c:44`），挂北向、硬件 IO、WASM、外围 Modbus、NFC 与 BLE（`:50-66`）。

`smartbox_node_t` 从未被 `main` 创建。唯二引用是自身文件与 `tests/test_smartbox_node.c:38-149`。运行时只有标签 IO、MQTT 与 WASM。

域代码：

- 热模型与断路器在 `cmd/smart_box/smartbox_node.c:117`、`:132`、`:143`。
- IEEE C57.91 热点与老化在 `smartbox_thermal_aging.c:21-62`。
- 五防联锁在 `smartbox_five_safety_interlock.c:18-77`。

这些都在测试里成立，产品运行时不执行。`cmd/smart_box/CONTEXT.md` 声明的 `SmartPanel`、32 路断路器、环境传感器、REST 管理桥与 `api_envelope_t` 在代码里不存在或未接线（D-38、D-42）。

运行时还有两类问题：

1. BLE 适配器用 `rand()` 造假体征数据，JSON 超过 245 字节直接截断；UDS 发送与 GPIO 读写都在主循环里同步执行；NFC 写 SPI 后不读回就宣告登录成功，Modbus 外骨骼只写不读（`cmd/smart_box/smartbox_ble_adapter.c:54-65`、`:90-99`、`cmd/smart_box/smartbox_uds_ipc.c:12-48`、`cmd/smart_box/smartbox_hw_io_adapter.c:30-42`、`smartbox_peripheral_adapter.c:16-56`，D-53）。
2. 康复盒子专用 WASM 代码放在公共层 `modules/edge_stream/src/wasm_runtime/`（`rehab_companion.c`、`game_feedback.c`、`ota_verifier.c`、`radar_tinyml_operator.c`，D-59）。这破坏平台与产品的依赖方向。

## 5. 共享与复制

| 能力 | 共享组件 | 产品实现 |
|---|---|---|
| DataHub | `modules/edge_core` | 三产品都用 |
| 流计算 | `modules/edge_stream` | DCU 与 IEMS；SmartBox 不用 |
| IO 与北向 | `modules/edge_io`、`modules/edge_north` | 三产品都用 |
| 应用管理 | `modules/edge_mgmt` | 只有 IEMS |
| 会话 | `modules/edge_session` | 只被 `edge_io` 链接，产品不直接用 |
| 访问策略 | `modules/edge_security_policy` | 生产无消费者 |
| 电力与电池算法 | `modules/edge_power`、`modules/edge_battery` | 三产品都链接，零产品符号引用 |

真正共享的是 DataHub、流、IO、北向与 foundation。按产品复制的是测点与槽位映射、事件与 SOE、断路器与消防联锁、SOC 限制、点表元数据。这是"共享内核没有点模型端口"的结果。

## 6. 产品差异

当前差异靠三套代码：

| 差异 | DCU | IEMS | SmartBox |
|---|---|---|---|
| 测点映射 | OAD 哈希，步长 32（`cmd/dcu/dcu_router.c:14-37`） | 密集映射，步长 16（`iems_driver_adapter.c:425-432`） | 表映射，步长 32（`smartbox_driver_adapter.c:82-90`） |
| 北向 | 698 从站加 MQTT | Modbus、104、MQTT、REST、UDS | 仅 MQTT |
| 应用宿主 | 无 | 有 | 进程内 WASM |
| 控制 | OI 8000 遥控 fail-closed，其他 ACTION 已接线但标准一致性见 AUDIT-02..04 | 观察态，写总开关关闭 | 联锁仅测试 |

## 7. 问题清单

| 编号 | 问题 | 证据 |
|---|---|---|
| D-43 | 已修复（2026-12-01）：698 三张表仍手写，由声明头与守卫校验为同一真相 | `dcu_698_object_model.c:144`；`dcu_698_appconn.c:122`；`dcu_698_param.h:24`；`tests/test_dcu_698_object_model.c:110`；`tests/test_dcu_698_appconn.c:41`；`ci/scripts/check_dcu_698_table_counts.py`；`docs/evidence/DCU-D-43/` |
| D-44 | 产品域部分未接线或演示态；不变量有多个真相源 | DCU 线损、负荷控制与电能质量仅测试，4300、组与 F001 ACTION 已接线但标准一致性见 AUDIT-02..04；IEMS 策略只观察、BESS 未接入、SOC 四处，observe-only 与 `write_enable=false` 是刻意 staging，缺陷是路径未闭合；SmartBox 节点未创建 |
| D-08 | 三套测点映射与 `idx = tag_id` 回退 | `cmd/dcu/dcu_router.c:14-37`；`iems_driver_adapter.c:425-432`；`smartbox_driver_adapter.c:82-90`；`datahub_shm.c:284-289` |
| D-41 | SnF 只有 IEMS | `cmd/iems/iems_app.c:255-257`；`dcu_north_adapter.c:175`；`smartbox_north_adapter.c:98` |
| D-45 | 三个组合根与过重 `main` | `cmd/dcu/main.c:122-211`；`cmd/iems/iems_app.c:394-593`；`cmd/smart_box/main.c:44-68` |
| D-51 | 【部分修复 2026-12-01：tick 已接、v3 立即 trip、B1 未到、功能闭环待 B1】任一有效险情同拍置 `is_pcs_emergency_stop`；trip 仅标志位、无执行器 | `cmd/iems/iems_fire_safety_interlock.c:81-102`；`cmd/iems/iems_app_lifecycle.c:46-72`；`tests/test_iems_advanced_delivery.c:70`；`tests/test_iems_fire_interlock_tick.c` |
| D-52 | IEMS MQTT 下行无鉴权、无幂等 | `cmd/iems/iems_north_adapter.c:169-238` |
| D-53 | SmartBox 造假数据、截断 JSON、主循环阻塞 | `cmd/smart_box/smartbox_ble_adapter.c:54-65`、`:90-99`；`smartbox_uds_ipc.c:12-48`；`smartbox_hw_io_adapter.c:29-41` |
| D-59 | 产品专用 WASM 代码放在 `edge_stream` 公共层 | `modules/edge_stream/src/wasm_runtime/rehab_companion.c`、`game_feedback.c`、`ota_verifier.c`、`radar_tinyml_operator.c` |
| D-60 | IEMS 三个阻塞或延迟点：accept poll、destroy usleep、IPC 鉴权同步 SQLite | `cmd/iems/iems_north_listener.c:30-41`；`cmd/iems/iems_app_runtime.c:621-659`；`cmd/iems/iems_app_host_ports.c:28-35` |
| D-61 | 告警注册表已接线：控制块 + 调用方 arena，启动按语言加载 | `cmd/iems/iems_alarm_registry.h:83-85`；`cmd/iems/iems_alarm_catalog.c` |
| D-62 | DCU 645 地址表只在启动填充，档案变更后不刷新 | `cmd/dcu/dcu_driver_adapter.c:43-71`；`cmd/dcu/main.c:142`；`cmd/dcu/dcu_bus_source.c:161-166` |

## 8. 验证命令

```bash
ctest --test-dir build -R 'dcu_|iems_|smartbox' --output-on-failure
python3 ci/scripts/check_iems_strategy_classification.py --root .
python3 ci/scripts/check_iems_control_slave.py --root .
```

## 9. 相关文档

- 领域上下文：`docs/design/DOMAIN_CONTEXT_MAP.md`
- 产品上下文：`cmd/dcu/CONTEXT.md`、`cmd/iems/CONTEXT.md`、`cmd/smart_box/CONTEXT.md`（后两者有未实现声明，见 D-42）
- 698 对象模型：`docs/design/DCU_698_OBJECT_MODEL.md`
- 策略分类：`docs/design/strategy-classification.tsv`（部分名字无代码，见 D-38）
