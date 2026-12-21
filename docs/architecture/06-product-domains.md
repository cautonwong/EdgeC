# 06 产品域

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。产品设计声明与代码不一致的地方明确标出。

## 1. 产品与边界

两个产品各有独立可执行文件与组合根，共享 foundation、DataHub、IO、北向与流组件。它们不是一个二进制加配置，而是两个根（`CMakeLists.txt:293-294`）。

| 产品 | 代码落点 | 运行形态 |
|---|---|---|
| DCU | `targets/dcu/app` | 单进程，698 从站，轮询采集 |
| IEMS | `targets/iems/app` | 单进程，应用宿主，多协议北向 |

产品差异目前落在代码里，不落在配置里。两个 `prj.conf` 只有注释不同，构建默认还固定使用 IEMS 配置（`CMakeLists.txt:54-56`，D-01）。仓库没有客户分叉分支，部署差异靠现场 manifest 与环境变量。

## 2. DCU

### 装配

入口 `targets/dcu/app/main.c:79`。节点是调用方存储结构（`targets/dcu/app/dcu_node.c:31-65`），创建在 `dcu_node_create_in`（`:324`）。`main` 负责节点、总线、驱动、仲裁器、`edge_api`、北向、流引擎与心跳（`targets/dcu/app/main.c:122-211`）。

### 核心域

| 域 | 代码 | 运行时状态 |
|---|---|---|
| 698 对象模型 | `targets/dcu/mappings/dcu_698_object_model.c`、`dcu_698_axdr.c`、`dcu_698_class_*.c` | 已接线 |
| 从站 ACL | `targets/dcu/app/dcu_698_appconn.c` | 已接线 |
| 四遥与遥控 | `targets/dcu/app/dcu_698_class_control.c`、`dcu_node.c:694-760` | OI 8000 遥控 fail-closed，只有演示模式写硬件；4300、组与 F001 ACTION 已接线，标准一致性见 AUDIT-02..04 |
| 停电与 SOE | `domain/dcu_grid/src/dcu_outage_detector.c`、`dcu_soe_event_engine.c`、`dcu_698_outage_bridge.c` | 已接线 |
| 台区线损与拓扑 | `domain/dcu_grid/src/dcu_topology_lineloss.c` | 仅测试 |
| 负荷控制 | `domain/dcu_grid/src/dcu_load_control.c` | 仅自身与测试 |
| 电能质量 | `domain/dcu_grid/src/dcu_power_quality.c` | 仅经 `dcu_698_harmonic.c`，其更新函数无调用者 |
| 数据融合、纵向与横向任务、698 管理引擎、应用守护 | `dcu_data_fusion_engine.c`、`dcu_vertical_tasks.c`、`dcu_horizontal_tasks.c`、`dcu_dlt698_mgmt_engine.c`、`dcu_app_daemon.c` | 未接线 |

### 698 对象模型

对象表由 `targets/dcu/mappings/dcu_698_registry.yaml` 生成到 `targets/dcu/generated/dcu_698_objects_gen.h`，运行期行在 `targets/dcu/mappings/dcu_698_object_model.c`。当前 514 行，测试断言在 `tests/test_dcu_698_object_model.c:110`。

会话 ACL 表由 `targets/dcu/mappings/dcu_698_registry.yaml` 生成的 `k_dcu_698_acl_objects[]` 提供（150 项），测试断言在 `tests/test_dcu_698_appconn.c:41`。Class 8 参数白名单 11 个 OI 同样来自该 YAML。

D-43 已由 W2-02 收口：对象表/ACL/白名单不再手写，由 `hx schema` 从单一 YAML 生成，
`ci/scripts/check_dcu_698_registry.py` 拒绝任何生成物手改；证据见 `docs/evidence/DCU-D-43/` 与 `docs/evidence/DCU-P6/`。

### 遥测点

电表档案在 SQLite（`targets/dcu/app/dcu_inventory.h:104-179`）。云端 metric 名在 `targets/dcu/app/dcu_698_var.c:36`。继电器 OAD 到表地址与 DO 通道的映射在 `targets/dcu/app/dcu_relay_map.h:22`、`:33`，默认空，只能通过 API 或测试填充（`targets/dcu/app/dcu_node.c:505`、`:505`）。

### 不变量

| 不变量 | 执行位置 | 状态 |
|---|---|---|
| 遥控必须先在线、再查 OI 白名单、再交帧 | `targets/dcu/app/dcu_node.c:698-750` | 演示路径成立 |
| OI 8000 遥控 ACTION 不得静默成功 | `targets/dcu/app/dcu_698_class_control.c:33-62` | 成立，OI 8000 全部拒绝；其他 ACTION 已接线 |
| SOE 顺序与快照一致 | `targets/dcu/app/dcu_soe_event_engine.c:15-50` | 环形缓冲成立；活动计数未按 OAD 或地址建键 |
| 线损 = 供入减供出 | `domain/dcu_grid/src/dcu_topology_lineloss.c:88-104` | 算法成立，产品不运行 |

### 地址表

- 645 地址表 `s_meter_addr_bcd` 是档案的投影，由 `dcu_driver_adapter_set_meters` 从 `meters[0..count)` 重建（`targets/dcu/app/dcu_driver_adapter.c:48-71`）：启动加载后由组合根登记一次（`targets/dcu/app/main.c:142`），运行期每次 6000 档案方法返回前重建（`targets/dcu/app/dcu_698_class_acq.c:427-439`，含批量/落库失败的回滚路径）。总线源仍按档案数组下标提交（`targets/dcu/app/dcu_bus_source.c:161-166`），表条数与档案下标因此保持同步；D-62 已修复。

## 3. IEMS

### 装配

入口 `targets/iems/app/main.c:27`，125 行。装配在 `iems_app_assemble`（`targets/iems/app/iems_app.c:390`）。节点 `iems_node_t` 是聚合根载体（`targets/iems/app/iems_node.c:17-42`），持有 BMS 簇、PCS 控制、协调器、消防、PCS 分派器与看门狗。

### 聚合与策略

| 聚合或策略 | 代码 | 运行时状态 |
|---|---|---|
| 节点执行门 | `targets/iems/app/iems_node.c:446-512` | 已接线 |
| 看门狗降级 | `targets/iems/app/iems_node.c:211-221`、`:350` | 已接线 |
| 消防二级以上拒绝 | `targets/iems/app/iems_node.c:365` | 已接线 |
| 消防 v3 立即 trip | `domain/iems_ess/src/iems_fire_safety_interlock.c:81-102`；`targets/iems/app/iems_app_lifecycle.c:45-71` | 2026-12-01 已接产品 tick；任一有效险情同拍置 `is_pcs_emergency_stop`；trip 仅标志位、无执行器；B1 未到，功能闭环待 B1 |
| SOC 截止（coordinator bounds） | `targets/iems/app/iems_node.c:402-414` | 已接线 |
| 策略组固定顺序仲裁 | `targets/iems/app/iems_strategy_group.c:22` | 已接线，只观察 |
| TOU 与需量 | `domain/iems_ess/src/iems_tou_demand.c:83`、`:151` | 已接线，只观察 |
| 防逆流 | `targets/iems/app/iems_coordinator_strategies.c:116-165` | 已接线，只观察 |
| SOC 保持 | `domain/iems_ess/src/iems_soc_keep.c:97` | 已接线 |
| PF 策略 | `targets/iems/app/iems_pf_strategy.c:98` | 已接线 |
| EV hub | `targets/iems/app/iems_ev_hub_step.c:45` | 已接线 |
| BESS 聚合 | `domain/iems_ess/src/iems_bess_aggregate.c:109`、`:727`、`:748`、`:834` | 编译但未接入节点 |
| BESS 循环与扩容 | `targets/iems/app/iems_bess_cycle.c`、`iems_bess_expansion_*.c` | 未接入节点 |
| 优先级解析器 | `targets/iems/app/iems_strategy_priority.c:48-55` | 仅测试 |
| 告警状态、调试工具、用户配置 | `iems_alarm_state.c`、`iems_alarm_registry.c`、`iems_commissioning_tool.c`、`iems_lc_user_cfg.c` | 未接线 |

### 控制链路（W2-03 已闭合，默认写关闭）

策略宿主在 `targets/iems/app/iems_app.c` 装配，在 `targets/iems/app/iems_app_lifecycle.c` 周期运行；通过的 beat 经 `iems_control_loop_apply`（`targets/iems/app/iems_control_loop.c`）进入 `iems_bess_aggregate`，其 PCS 端口按 `poll_tasks/inventory` 解析的从站路由调用 `iems_node_apply_pcs_command`（8005 唯一 sink）。控制的成功只认执行端口完成回调的 verified 计数（`iems_pcs_command_stats_t.verified_ok`），提交 rc 只表示入队。

写总开关 `write_enable` 默认 false（`targets/iems/app/iems_node.c`）。组合根只在 schema 校验的 `system_cfg.json`（`targets/iems/app/iems_site_config.c`）`pcs_write_enable=true` 且看门狗/消防健康时打开；每个 observe beat 重新评估（`iems_control_loop_gate_open`）。SAFETY 类命令绕过开关，但仍走同一 sink 与解析后的安全路由。

消防有效 trip 立即调用 `iems_node_emergency_trip`：锁存进程级 trip、关闭写闸、经 SAFETY 源下发 verified 0 并写 `[IEMS-AUDIT]`；策略/北向 PCS 命令无条件被拒。

SOC 限制只有一个事实源 `domain/iems_ess/include/iems_soc_policy.h`；node 夹、BESS 窗口、stream 参数默认与 SOC-keep 阈值都从它派生。

### 安全与实时性缺口

除控制链路外，外部复核在当前树复核出四条：

1. 消防已收口（#2）：当 `system_cfg.json` 的 `pcs_write_enable=true` 时，`fire_input_tags` 必须列出 20 个有效 tag，缺配拒启（`targets/iems/app/iems_site_config.c`）；100ms timer 读取新鲜采样（>3s 或 ts=0 视为不可用），任一有效险情或连续超过 3 拍输入不完整都锁存 `is_pcs_emergency_stop`，经 `iems_node_emergency_trip` 关闭写闸并下发 SAFETY 0（`targets/iems/app/iems_app_lifecycle.c`、`domain/iems_ess/src/iems_fire_safety_interlock.c`）。系统健康点 9001..9005 每拍刷新时间戳，作为合法消防输入参与 fail-closed 判定（`targets/iems/app/iems_health_monitor.c`）。现场仍需按站点点表配置 `fire_input_tags`，缺配或采集断流按急停处理。
2. MQTT 下行 `{p,v}` 只解析名称与值，无应用层身份字段、无命令 ID 防重放（`targets/iems/app/iems_north_adapter.c:169-238`，D-52）。下行经 `submit_control` 到 `iems_node_write_tag`，聚合根路径完整；缺的是应用层鉴权与幂等，不是旁路。是否依赖 Broker 认证取决于部署。
3. 三个阻塞或延迟点：北向 accept 路径 `poll(20ms)`；destroy 路径 `usleep(10ms)` 循环；每次 IPC 鉴权同步查 SQLite（`targets/iems/app/iems_north_listener.c:30-41`、`targets/iems/app/iems_app_runtime.c:621-659`、`targets/iems/app/iems_app_host_ports.c:28-35`，D-60）。前两项不在主循环同一路径；鉴权是否在主循环待测。
4. 告警注册表已接线（D-61 已修复）：类型只剩控制块（sizeof 361,528 B），字符串由调用方静态 arena 承载，启动按站点语言加载 `alarminfo/<lang>/alarm_def.json`，失败拒启（`targets/iems/app/iems_alarm_catalog.c`、`targets/iems/app/iems_app.c:316`）。

### SOC 不变量碎片化

SOC 限制出现在四个地方：

1. coordinator 的全局 SOC bounds，节点执行夹按它工作（`targets/iems/app/iems_node.c:402-414`）；node 不再持有 98/5 字面量。
2. BESS 聚合的可配置四点窗口（`domain/iems_ess/src/iems_bess_aggregate.c:109-195`）。
3. 流参数 95/10（`targets/iems/app/iems_app.c:173-174`、`components/data_plane/stream_ring/src/pipeline_loader.c:99-100`）。
4. SOC 保持策略的激活与停用（`targets/iems/app/iems_strategy_host.c:87-93`）。

一个不变量有四个真相源，调整一个就会与其余冲突。D2 已把节点执行夹收到 coordinator bounds；四点 SOC 与流参数的收敛属 D-44 的后续部分。

### 点表与北向

点表 29 个名字（16 个密集点、5 个 EMS 系统点、8 个未映射的 v3 点），在 `targets/iems/app/points/iems_point_model.c:8-51`，步长 16（`iems_point_model.h:35`）。云端 tag 21 个（`targets/iems/app/iems_driver_adapter.c:550`）。Modbus 映射在 `:111`，IEC104 静态 4 IOA 表在 `iems_driver_adapter.h:153`、`:183`，槽位映射在 `:425`。

北向有 MQTT、Modbus 从站、IEC104、UDS 与 REST。细节见 05 与 07。

## 4. 共享与复制

| 能力 | 共享组件 | 产品实现 |
|---|---|---|
| DataHub | `components/edge_core` | 两产品都用 |
| 流计算 | `components/data_plane/stream_ring` | DCU 与 IEMS |
| IO 与北向 | `components/edge_io`、`components/edge_north` | 两产品都用 |
| 应用管理 | `components/edge_mgmt` | 只有 IEMS |
| 会话 | `components/edge_session` | 只被 `edge_io` 链接，产品不直接用 |
| 电力与电池算法 | `modules/edge_power`、`modules/edge_battery` | nm 确认零产品符号引用，W0-02 已解除产品链接 |

真正共享的是 DataHub、流、IO、北向与 foundation。按产品复制的是测点与槽位映射、事件与 SOE、断路器与消防联锁、SOC 限制、点表元数据。这是"共享内核没有点模型端口"的结果。

## 5. 产品差异

当前差异靠两套代码：

| 差异 | DCU | IEMS |
|---|---|---|
| 测点映射 | OAD 哈希，步长 32（`targets/dcu/app/dcu_router.c:14-37`） | 密集映射，步长 16（`iems_driver_adapter.c:425-432`） |
| 北向 | 698 从站加 MQTT | Modbus、104、MQTT、REST、UDS |
| 应用宿主 | 无 | 有 |
| 控制 | OI 8000 遥控 fail-closed，其他 ACTION 已接线但标准一致性见 AUDIT-02..04 | 观察态，写总开关关闭 |

## 6. 问题清单

| 编号 | 问题 | 证据 |
|---|---|---|
| D-43 | 已修复（2026-12-01）：698 三张表仍手写，由声明头与守卫校验为同一真相 | `dcu_698_object_model.c:144`；`dcu_698_appconn.c:122`；`dcu_698_param.h:24`；`tests/test_dcu_698_object_model.c:110`；`tests/test_dcu_698_appconn.c:41`；`ci/scripts/check_dcu_698_registry.py`（W2-02 起由声明式注册表取代计数头）；`docs/evidence/DCU-D-43/` |
| D-44 | IEMS 路径已由 W2-03 闭合（策略→BESS 聚合→8005 sink→解析路由→verified 回执；写闸由 schema 校验站点配置+健康门控；SOC 单一策略源）；DCU 线损、负荷控制与电能质量仍有仅测试项，4300、组与 F001 ACTION 已接线但标准一致性见 AUDIT-02..04 | `targets/iems/app/iems_control_loop.c`；`domain/iems_ess/include/iems_soc_policy.h`；`targets/iems/app/iems_site_config.c`；`docs/evidence/IEMS-R1/` |
| D-08 | 两套测点映射与 `idx = tag_id` 回退 | `targets/dcu/app/dcu_router.c:14-37`；`iems_driver_adapter.c:425-432`；`datahub_shm.c:284-289` |
| D-41 | SnF 只有 IEMS | `targets/iems/app/iems_app.c:251-253`；`dcu_north_adapter.c:175` |
| D-45 | 两个组合根与过重 `main` | `targets/dcu/app/main.c:122-211`；`targets/iems/app/iems_app.c:390-589` |
| D-51 | 【部分修复 2026-12-01：tick 已接、v3 立即 trip、B1 未到、功能闭环待 B1】任一有效险情同拍置 `is_pcs_emergency_stop`；trip 仅标志位、无执行器 | `domain/iems_ess/src/iems_fire_safety_interlock.c:81-102`；`targets/iems/app/iems_app_lifecycle.c:45-71`；`tests/test_iems_advanced_delivery.c:70`；`tests/test_iems_fire_interlock_tick.c` |
| D-52 | IEMS MQTT 下行无鉴权、无幂等 | `targets/iems/app/iems_north_adapter.c:169-238` |
| D-60 | IEMS 三个阻塞或延迟点：accept poll、destroy usleep、IPC 鉴权同步 SQLite | `targets/iems/app/iems_north_listener.c:30-41`；`targets/iems/app/iems_app_runtime.c:621-659`；`targets/iems/app/iems_app_host_ports.c:28-35` |
| D-61 | 告警注册表已接线：控制块 + 调用方 arena，启动按语言加载 | `targets/iems/app/iems_alarm_registry.h:83-85`；`targets/iems/app/iems_alarm_catalog.c` |
| D-62 | DCU 645 地址表只在启动填充，档案变更后不刷新 | `targets/dcu/app/dcu_driver_adapter.c:43-71`；`targets/dcu/app/main.c:142`；`targets/dcu/app/dcu_bus_source.c:161-166` |

## 7. 验证命令

```bash
ctest --test-dir build -R 'dcu_|iems_' --output-on-failure
python3 ci/scripts/check_iems_strategy_classification.py --root .
python3 ci/scripts/check_iems_control_slave.py --root .
```

## 8. 相关文档

- 领域上下文：`docs/design/DOMAIN_CONTEXT_MAP.md`
- 产品上下文：`targets/dcu/app/CONTEXT.md`、`targets/iems/app/CONTEXT.md`（IEMS 有未实现声明，见 D-42）
- 698 对象模型：`docs/design/DCU_698_OBJECT_MODEL.md`
- 策略分类：`docs/design/strategy-classification.tsv`（部分名字无代码，见 D-38）
