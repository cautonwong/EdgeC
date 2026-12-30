# 04 南向

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。

## 1. 范围

南向负责三件事：

1. 把现场协议帧变成采样值。
2. 把控制命令变成协议帧并下发。
3. 在一条总线、一台设备、一个请求的粒度上隔离失败。

南向分两个平面。主站平面由产品主动发起请求。从站平面由外部主站发帧触发，读影子值或把写请求交给领域层（`docs/design/slave_plane_architecture.md`）。

## 2. 驱动模型

所有具体驱动是静态库，注册为 `const edge_driver_t` 模板（`infra/drivers/io_drivers/CMakeLists.txt:6-24`）。没有每驱动线程。驱动调用都跑在单一 libuv 循环上，由总线引擎调度。传输层是 `io_executor`，基于 libuv poll；ADC 是例外，用阻塞 pthread。

| 驱动 | 入口 | 能力 |
|---|---|---|
| ModbusRTU 与 HiCRC | `infra/drivers/io_drivers/src/modbus_rtu_driver.c:335`、`:348` | 请求编解码、从站应答；每总线一个在途请求 |
| ModbusTCP | `infra/drivers/io_drivers/src/modbus_tcp_driver.c:324` | 请求编解码；驱动内校验 MBAP/TID |
| DLT645 | `infra/drivers/io_drivers/src/driver_dlt645.c:437` | 请求编解码 |
| DLT698 | `infra/drivers/io_drivers/src/driver_dlt698.c:966` | 请求编解码、从站应答、`req_tick`、会话 |
| IEC104 | `infra/drivers/io_drivers/src/driver_iec104.c:673` | 请求编解码、APCI 会话、`req_tick` |
| CAN | `infra/drivers/io_drivers/src/driver_can.c:101` | 请求编解码、无状态 |
| YDT1363 | `infra/drivers/io_drivers/src/driver_ydt1363.c:209` | 请求编解码 |
| MQTT JSON 与 SparkplugB | `driver_mqtt_json.c:150`、`driver_sparkplug_b.c:194` | 仅 `req_tick`，北向生产者 |

以下驱动只出现在测试里，不进入产品驱动注册表：IEC101（`driver_iec101.c:334`）、DLMS（`driver_dlms.c:366`）、CiA402（`driver_cia402.c:148`）。HL7 FHIR 与 CCSDS 驱动已随 W0-02 删除。

非驱动实现：雷达 FMCW 直接解析并发布（`driver_radar_fmcw.c:22`、`:27`，测试用）；ADC 用阻塞 `recvmsg` 加 `SCM_RIGHTS`（`adc_driver.c:31`，IEMS 内部总线使用，`targets/iems/app/iems_internal_bus_adapter.c:24`）。

## 3. 注册与生命周期

1. `edge_driver_runtime_init` 创建驱动管理器（`targets/common/assembly/src/edge_driver_runtime.c:5`）。
2. 产品注册驱动表：DCU `targets/dcu/app/dcu_driver_adapter.c:28-40`，IEMS `targets/iems/app/iems_driver_adapter.c:33-41`。
3. 驱动管理器拒绝 legacy 与 native 混用（`infra/drivers/io_drivers/src/driver_manager.c:115-152`），提供别名查找（`:174-180`），实例上下文上限 4096 字节（`:187`）。
4. 会话生命周期在 `components/edge_session/src/session_manager.c:66`、`:92`、`:104`。

进程内热插拔死桩（无调用者的空壳）已按 ADR-0020 删除；第三方南向驱动改由进程外 Extension App（`execution_profile: "wasm"|"native"`）承载，不进入核心地址空间。发现流程为空壳：`targets/dcu/app/dcu_discovery.c` 只有一个状态结构。`edge_poll_policy_t.max_retries` 有声明（`infra/drivers/io_drivers/include/driver_manager.h:30`），没有读取。唯一的设备级重试是 DCU 备用 DI（`targets/dcu/app/dcu_bus_source.c:110-120`）与每表 30 秒熔断（`targets/dcu/app/dcu_poller.h:30`、`targets/dcu/app/dcu_poller.c:340-379`）。

## 4. 请求调度

`bus_orchestrator` 提交命令到仲裁器（`components/edge_io/src/bus_orchestrator.c:147`）。仲裁器用优先级老化与 EDF（`components/edge_core/src/arbiter.c:281-304`），队列上限 128（`include/arbiter_types.h:21-22`）。同一总线只有一个所有者（`arbiter.c:170-205`），队列满返回 `QUEUE_FULL` 或 `RATE_LIMITED`（`:241-277`）。

主站引擎负责发送：

1. 清空或丢弃残留 RX（`components/edge_io/src/engines/master_engine.c:215-220`）。
2. 初始化请求（`:232`），分配 TX 缓冲（`:238`），编码（`:245`）。
3. 设置超时（`:249`），异步写（`:256`）。
4. 收到 RX 后累积（`:170-186`），调用请求解码（`:184`）。
5. 结算（`:101-125`）。`current_cmd != msg` 与 `arbiter_owns_cmd` 防止重复结算（`:31-58`、`arbiter.c:105`）。

默认超时 1500 ms（`arbiter_types.h:21`），`edge_api` 读请求硬编码 2000 ms（`components/edge_api/src/edge_api.c:95`）。超时后仲裁器有一个恢复窗口，防止迟到响应被分配给下一个请求，代价是总线多占用一个超时周期（`arbiter.c:181-190`）。

## 5. 采集路径

以 DCU 698 读为例：

1. 节点定时器触发轮询（`targets/dcu/app/dcu_node.c:519-520`、`:173`）。
2. `dcu_poller_step` 推进通道链（`targets/dcu/app/dcu_poller.c:678`、`:610`），每通道一个在途请求（`:620`）。
3. `dcu_bus_source` 把 OAD 映射为协议 ID（`targets/dcu/app/dcu_bus_source.c:153`、`targets/dcu/app/dcu_driver_adapter.c:83`）。
4. `edge_api_read_tag` 创建请求并提交（`components/edge_api/src/edge_api.c:60`、`:77`、`:95`、`:99`）。
5. 仲裁器选路，主站引擎编码发送（`components/edge_io/src/engines/master_engine.c:199-256`）。
6. 驱动 `req_prepare`、`req_encode`、`req_decode` 完成帧组装与解析（`components/edge_io/src/requests/req_driver_legacy.c:48`、`:115`、`:149`）。
7. 完成回调把采样写存储并发布到 DataHub（`targets/dcu/app/dcu_poller.c:571-586`、`targets/dcu/app/dcu_node.c:193-199`、`:308-313`）。

北向读不触发南向读。从站引擎直接读影子（`components/edge_io/src/engines/slave_engine.c:45`、`:66`，`targets/dcu/app/dcu_north_adapter.c:36`、`:42`）。

## 6. 控制写路径

以 DCU 私有/演示遥控入口为例。OI 8000 标准方法 129-131 仍 fail-closed：继电器映射未命中回
DAR 2，映射命中但真实 DO 未接线回 DAR 5。

1. 698 ACTION 或演示心跳进入控制方法（`targets/dcu/mappings/dcu_698_object_model.c:920`、`targets/dcu/app/dcu_698_class_control.c:10`）。
2. 聚合根 `dcu_node_execute_control` 做在线与 OI 白名单检查，发 `REMOTE_TRIP` 尝试审计事件，
   然后只构造 `dlt645_ctrl_desc_t` 语义描述（`targets/dcu/app/dcu_node.c:704`）。
3. `edge_api_control` 以 `CMD_ACTION_CONTROL`、HIGH 优先级、2000 ms 超时提交；请求层只接受
   实现 `req_prepare_control` 的驱动，不降级成读/写/raw（`components/edge_api/src/edge_api.c:150`、
   `components/edge_io/src/requests/req_driver_legacy.c:48`）。
4. DLT645 驱动组 1CH 帧并校验应答：地址、9C/DC 控制码、CS、L、0x16 结束符；DC 错误码减 0x33
   后记录（`infra/drivers/io_drivers/src/driver_dlt645.c:310`、`:336`）。
5. 成功只由完成回调 `status=0` 报告，提交返回 0 只表示已受理；`raw_io` 不在控制路径上。

控制成功不再等于提交成功。D-18 的修复把帧构造移回驱动，并把响应校验放在成功判定之前。

## 7. 编解码器与协议边界

线缆编解码器在 `components/*_codec/`（698/645/Modbus/DLMS）与 `foundation/`（IEC104/CAN 等）：`components/modbus_codec/src/modbus_codec.c`、`components/dlt698_codec/src/dlt698_codec.c`、`components/dlms_cosem_codec/`、`foundation/src/protocol/`。驱动只是薄适配器，包含这些头文件（`modbus_rtu_driver.c:20`、`driver_dlt645.c:29`、`driver_dlt698.c:19-20`、`driver_iec104.c:36-37`）。

协议 ID、点表与业务语义在 `targets/`：

- `targets/dcu/app/dcu_698_rules.c:12-26` 维护 OAD 到 DI、寄存器与缩放的映射。
- `targets/dcu/mappings/dcu_698_object_model.c`、`dcu_698_axdr.c`、`dcu_698_class_*.c` 是对象模型。
- `targets/dcu/app/dcu_driver_adapter.c:83-111` 把 OAD 映射为协议 ID。

`check_protocol_id_isolation.py` 只检查名字前缀与声明（`ci/scripts/check_protocol_id_isolation.py:22-44`、`:56-71`）。裸数字 ID、`DLT645_CTRL_*`（`foundation/include/dlt645_codec.h:14-19`）和 698 A-XDR 类型码（`infra/drivers/io_drivers/src/driver_dlt698.h:12-17`）在 targets 之外也能通过。隔离是语法级的，不是语义级的。这是 D-06。

## 8. NetBuf 与内存

`net_buf` 是固定池，带原子引用（`foundation/include/net_buf.h:39-80`）。池初始化一次 `calloc` 出 `count * node`（`foundation/src/net_buf.c:42`、`:56-57`），分配在 `:106`，引用在 `:153`，释放在 `:158`。

所有权契约在 `io_executor` 是真实的：RX 载荷在回调返回前借用，`write_async` 自己持有引用（`components/edge_io/include/io_executor.h:12-20`、`:44-60`）。

超时不是真的。`net_buf_alloc` 对任意正超时只做一次 `pthread_cond_wait`，然后无条件退出循环，没有计算截止时间（`foundation/src/net_buf.c:123-130`）。调用失败在事件循环里表现为立即 NULL，不是有界等待。这是 D-19。

所有者审计也是空的。`last_owner` 只写 `"unknown"`（`net_buf.c:139`），审计只打日志，`reclaimed` 恒为 0（`:238-267`），唯一调用者是一个空定时器（`components/edge_io/src/bus_orchestrator.c:198`）。

内存池按平面划分：

- DCU 总线编排池同时是 DataHub IO 池，8192 个 4096 字节缓冲，约 32 MiB，启动即分配（`targets/dcu/app/main.c:172-173`、`net_buf.c:56`）。
- 从站响应另用 32 个 `AXDR + 256` 的池（`bus_orchestrator.c:117-122`）。
- 北向生产者私有 32 个 1024 字节缓冲（`north_driver_adapter.c:55`）。

跨平面靠复制。IO RX 复制到引擎累积器（`master_engine.c:170-186`），`raw_io` 把 TX 字节复制到引擎池帧（`req_raw_io.c:16-21`）。只有借用的 RX 不复制。

## 9. 错误与不变量

| 机制 | 当前行为 |
|---|---|
| CRC/FCS | 645 校验和（`foundation/src/protocol/dlt645_codec.c:120-121`）、Modbus CRC 滑动重同步（`modbus_codec.c:280-286`、`modbus_rtu_driver.c:126-129`）、698 HCS/FCS（`dlt698_codec.c:82-87`）；校验失败不重试，直接 `PROTO_ERROR` |
| 超时 | 引擎定时器与仲裁器扫描；恢复窗口防止迟到响应错配 |
| 设备隔离 | 每表熔断、每通道独立链、每通道一个在途请求 |
| 请求结算 | 每个请求恰好一次 `on_finish`，由 legacy 标志保证（`req_driver_legacy.c:32-34`、`:207-208`） |
| 驱动视角 | 驱动看不到 tag_id（`req_driver_legacy.c:152-155`） |
| 从站写 ACL | 引擎为纯传输，不持有写 ACL（D-20 已修复）；逐点授权在 698 Class 20 ACL 或产品 accept 口 |

D-20 修复后：引擎不再持有写 ACL，逐点授权在 698 Class 20 ACL 或产品 accept 口（组应答前拒绝）；legacy `handle_rx` 驱动失去引擎兜底，授权需驱动/产品自担。

## 10. 问题清单

| 编号 | 问题 | 证据 |
|---|---|---|
| D-18 | DCU 控制帧绕过驱动与响应校验（已修复 2026-12-01，DCU-D-18） | `CMD_ACTION_CONTROL` + `req_prepare_control`；9C/DC 校验在 `infra/drivers/io_drivers/src/driver_dlt645.c:310`、`:336`；`raw_io` 退出控制路径；守卫 `ci/mutation_guards.tsv` 的 `DCU-D18-control-response-verified` |
| D-19 | `net_buf_alloc` 超时是假的；所有者审计未实现 | `foundation/src/net_buf.c:123-130`、`:139`、`:238-267` |
| D-20 | 从站写 ACL 恒真（已修复 2026-11-30，DCU-D-20） | 引擎纯传输；守卫 `ci/scripts/check_slave_engine_no_write_acl.py` |
| D-06 | 协议 ID 门禁只检查名字，裸数字与类型码可穿透 | `ci/scripts/check_protocol_id_isolation.py:22-44`、`:56-71` |
| D-21 | CRC16 有四处实现；Modbus RTU 与 TCP 解码重复；产品驱动表重复 | `modbus_codec.c:6`、`foundation/include/edge_common_types.h:28`、`components/edge_mgmt/src/api/sniffer_ws.c:13`、`driver_radar_fmcw.c:7` |
| D-22 | 重试与退避没有模型；`max_retries` 未使用；超时恢复窗口加倍占用总线 | `driver_manager.h:30`；`arbiter.c:181-190` |
| D-23 | 进程内热插拔死桩与测试已删除（已修复 2026-12-21，EAP-1，ADR-0020）；`protocol_bridge` 提交 `req == NULL` 仍必被拒绝 | 残余 `protocol_bridge.c:57-66`、`:94`；`master_engine.c:199-214` |
| D-24 | 环境与阈值硬编码：`/tmp/rs485_%d.sock`、`/tmp/dcu_north_slave.sock`、GPIO sysfs、220.0/3300 | `targets/dcu/app/dcu_bus_adapter.c:28`；`dcu_north_adapter.c:106`；`dcu_node.c:299` |
| D-25 | 进程级单例把一进程限制为一套总线表 | `bus_orchestrator.c:26`；`master_engine.c:18` |
| D-55 | `io_executor_linux.c` 在启动路径同步 `getaddrinfo` 并 `poll(...,1000)`；若由事件循环回调触发会阻塞整个 libuv 循环；文件 1062 行，混装 UART、TCP、UDP、HTTP、MQTT | `infra/platform/src/io_executor_linux.c:687-719`、`:790` |
| D-56 | `components/edge_io/src` 下五个一行墓碑文件已删除（已修复 2026-12-01，DCU-D-56；源码树中已不存在） | 守卫 `ci/scripts/check_no_edge_io_tombstones.py` 禁止回归；`docs/evidence/DCU-D-56/summary.md` |
| D-57 | 9 个 DataHub 桥接适配器；4 处全局状态分布在 bridges、edge_ports 与 io_drivers | `infra/datahub_bridges/src`；`north_source_datahub_adapter.c:16`；`infra/edge_ports/src/edge_port_adapters.c:85`；`infra/drivers/io_drivers/src/driver_manager.c:53`；`infra/drivers/io_drivers/src/modbus_tcp_driver.c:50` |
| D-62 | DCU 645 地址表只在启动填充，6000 档案增删后不刷新 | `targets/dcu/app/dcu_driver_adapter.c:43-71`；`targets/dcu/app/main.c:142`；`targets/dcu/app/dcu_bus_source.c:161-166` |

## 11. 验证命令

```bash
ctest --test-dir build -R 'modbus|dlt645|dlt698|iec104|arbiter|bus_' --output-on-failure
cd ci/scripts && python3 check_protocol_id_isolation.py --root ../..
python3 ci/scripts/check_net_buf_alloc_timeout.py --root .
```

## 12. 相关文档

- 从站平面设计：`docs/design/slave_plane_architecture.md`
- 698 端口 ADR：`docs/adr/0013-698-slave-axdr-port.md` 到 `0017-698-slave-report-port.md`
- 驱动接口：`include/edge_driver.h`、`edge_driver_registry_port.h`、`edge_driver_session_port.h`
- 仲裁器：`include/arbiter_types.h`、`components/edge_core/src/arbiter.c`
