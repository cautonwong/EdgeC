# 10 外部复核采纳记录

状态：2026-11-30。来源是 `/home/power/edge/review` 下四份外部 agent 报告。本文记录逐条复核的结果：采纳、修正、拒绝或待复核。外部报告按数据对待，不直接照抄；每条先在本仓库复核。

## 1. 结论

四份报告的总量约 440 KB，覆盖系统全景、子系统实现、重构方案与一份 docx 变体。基线不同：一份写 `main 7b92f7ae`，本仓库当前是 `ef387aa1`。报告质量不均，既有可复现的 P0，也有与当前代码不符的结论。

处理结果：

- 采纳并补入文档 14 条，登记为 D-49 到 D-62。
- 采纳时修正口径 2 条：下行“旁路聚合根”改为“无应用层鉴权、无幂等”；3 MiB 告警类型改为“未接线”。
- 拒绝整体方案 1 条，拒绝单条结论 4 条。
- 待复核 1 条，不写成事实。

没有整篇照搬。报告里的目录大改（`kernel/`、`runtime/`、`domains/`、`products/`、`incubator/`）不作为第一步采纳，理由见第 5 节。

## 2. 采纳清单

| 本库编号 | 外部来源 | 采纳结论 | 复核证据 | 吸收位置 |
|---|---|---|---|---|
| D-49 | 重构报告 D-01、docx 安全节 | 仓库提交了测试或开发用途的 PEM 私钥 | `keys/edgec_signing_private.pem:1` 首行是 `BEGIN PRIVATE KEY`；`build.sh:21-27` 生成该密钥对；`modules/edge_stream/src/wasm_runtime/wasm_mgr.c:20` 用公钥验签；`docs/design/app-platform/03-abi-compatibility.md:266` 称其为 test key；`git ls-files keys` 与历史提交 `cac62df7`，密钥已进远端历史 | 00、02、09 缺陷前置 |
| D-50 | 重构报告 D-01 | 明文密钥门禁漏掉 PEM 私钥 | `ci/scripts/check_plaintext_secrets.py:15-17` 自述不扫描非选定扩展；live 扫描 658 文件退出 0 | 00、08、09 |
| D-51 | 主报告 P0-6 | 【部分修复 2026-12-01：tick 已接、v3 立即 trip、B1 未到、功能闭环待 B1】任一有效险情同拍置 `is_pcs_emergency_stop`，无险情同拍复位，不置 gas/breaker/damper/fan；trip 仅标志位、无执行器；evaluate 仍只被测试调用 | `cmd/iems/iems_fire_safety_interlock.c:81-102`；`cmd/iems/iems_app_lifecycle.c:44-70`；`tests/test_iems_advanced_delivery.c:70`、`:79`、`:88`；`tests/test_iems_fire_interlock_tick.c` | 00、06、09 |
| D-52 | 主报告 P0-7 | IEMS MQTT 下行帧无应用层身份与命令幂等 | `cmd/iems/iems_north_adapter.c:169-238` 只解析 `{p,v}` 名称与值；无 token 或命令 ID | 00、06、07、09 |
| D-53 | 主报告 P0-8 | SmartBox BLE 用 `rand()` 造假数据，JSON 截断到 245 字节，UDS/GPIO 在主循环阻塞；NFC 写 SPI 即宣告登录成功，Modbus 外骨骼只写不读 | `cmd/smart_box/smartbox_ble_adapter.c:53-64`、`:90-99`；`smartbox_uds_ipc.c:12-48`；`smartbox_hw_io_adapter.c:29-41`；`smartbox_peripheral_adapter.c:16-56` | 00、06、07、09 |
| D-54 | 主报告 P0-9 | 流算子时间单位分裂；RUL 算子没有 EKF 更新，输出近似恒 100%。stage 在 `modules/edge_stream/src/`，不在 IEMS c10 observe 路径 | `modules/edge_stream/src/stage_ahrs_quaternion.c:37`、`stage_sensor_fusion.c:31`、`stage_radar_tracker.c:37` 用 `/1000.0`；`stage_ekf_soc.c:53`、`energy_integrator.c:36` 用 `/1e9`；`foundation/include/pipe_msg.h:43` 写明 ts 是纳秒；`stage_rul_prediction.c:31-40` 只有注释 | 00、03、09 |
| D-55 | 重构报告 D-03 | `io_executor_linux.c` 在启动路径同步 `getaddrinfo` 并 `poll(...,1000)`；若由事件循环回调触发会阻塞整个 libuv 循环；文件 1062 行 | `adapters/linux_platform/src/io_executor_linux.c:687-719`、`:743`、`:790`；`wc -l` 1062 | 00、04、09 |
| D-56 | 重构报告 D-04（修正） | `modules/edge_io/src` 的五个 DCU 文件是一行墓碑注释，不是模块；其中四个与 `cmd/dcu` 同名 | `wc -l` 均为 1；内容指向 `/workspaces/...`；`cmd/dcu` 侧没有 `dcu_dynamic_poller.c` | 00、04、09 |
| D-57 | 重构报告 D-05、D-07 | 9 个 DataHub 桥接适配器；另有 4 处隐藏全局状态，分布在 bridges、edge_ports 与 io_drivers | `adapters/datahub_bridges/src` 9 个 `.c`；`north_source_datahub_adapter.c:16`；`adapters/edge_ports/src/edge_port_adapters.c:84`；`adapters/io_drivers/src/driver_manager.c:53`；`adapters/io_drivers/src/modbus_tcp_driver.c:50` | 00、04、09 |
| D-58 | 重构报告 D-01、D-06 | `.local` 49 MB、1660 个受跟踪文件；`build.sh` 构建时写 `/data/apps`；顶层 11 个 `find_package(... REQUIRED)`，其中 10 个第三方库，另有 Python3 | `du -sh .local`；`git ls-files .local` 共 1660 个；`build.sh:35-37`；`CMakeLists.txt:29-38`、`:46` | 00、02、09 |
| D-59 | 重构报告 D-09、主报告 6.2 | `edge_core` 至少有 7 套未接主循环的调度器；`edge_stream/src/wasm_runtime` 放了产品专用 WASM 代码 | `edge_edf_scheduler.c`、`edge_rms_scheduler.c`、`edge_pcp_mutex.c`、`edge_mixed_criticality.c`、`edge_swarm_offload.c`、`edge_thermal_scheduler.c`、`edge_tmr_voter.c`；`rehab_companion.c`、`game_feedback.c`、`ota_verifier.c`、`radar_tinyml_operator.c` | 00、03、07、09 |
| D-60 | 主报告 P0-5 | IEMS 三个阻塞或延迟点：北向 accept 路径 `poll(20ms)`；destroy 路径 `usleep(10ms)` 循环；每次 IPC 鉴权同步查 SQLite。前两项不是同一线程路径 | `cmd/iems/iems_north_listener.c:30-41`；`cmd/iems/iems_app_runtime.c:621-659`；`cmd/iems/iems_app_host_ports.c:27-34` | 00、06、09 |
| D-61 | 主报告 6.2 | 告警注册表类型内嵌 3 MiB 字符串区，但产品没有实例化或加载它（已修复 2026-11-30，P5-04a-1） | `cmd/iems/iems_alarm_catalog.c`；`cmd/iems/iems_app.c:332` | 00、06、09 |
| D-62 | 主报告 P0-4（部分） | 645 地址表只在启动填充，6000 档案增删后不刷新 | `cmd/dcu/dcu_driver_adapter.c:43-71`；`cmd/dcu/main.c:142` 唯一调用者；`cmd/dcu/dcu_bus_source.c:161-166` | 00、04、06、09 |

## 3. 采纳时修正或拒绝的外部结论

| 外部结论 | 实际情况 | 处理 |
|---|---|---|
| IEMS 北向下行“旁路聚合根，除 PCS_CONTROL 外直接写总线” | 下行经 `submit_control` 进入 `iems_control_submit`，再调用 `iems_node_write_tag`（`cmd/iems/iems_north_adapter.c:242-251`、`cmd/iems/iems_node.c:415-428`）。聚合根路径是完整的。缺的是身份鉴权与命令幂等 | 只采纳无鉴权、无幂等，不采纳“旁路聚合根” |
| IEMS 点模型“仅映射 14 个短名” | 当前表有 29 个名字，16 个密集点、5 个 EMS 系统点、8 个未映射 v3 点（`cmd/iems/points/iems_point_model.c:8-51`） | 拒绝旧计数，保留本库 29/16/5/8 |
| `datahub_t`、`datahub_router_t`、`stream_engine_t` 仍公开结构体（#413） | 头文件使用前向声明与 `*_storage_t`，完整布局在 `*_priv.h`（`modules/edge_core/include/datahub_ops.h:27`、`modules/edge_core/include/datahub_router.h:30`、`modules/edge_stream/include/stream_engine.h:103`） | 拒绝为当前债务；如仍有字段访问，属另一条 finding |
| 告警注册表 3 MiB “常驻内存” | 类型内确实有 `char strings[3 MiB]`，但产品没有实例化或调用加载函数 | 采纳为“未接线的 3 MiB 类型”，不采纳“常驻 3 MiB” |
| DCU 心跳 “把异步 push 包进事务” | `stream_engine_push` 在调用线程同步执行 pipeline（`modules/edge_stream/src/stream_engine.c:537-553`）；`dcu_storage_write_freeze` 也内联执行（`cmd/dcu/dcu_storage.c:126-138`）；`begin_trans`/`commit` 覆盖这些写入（`cmd/dcu/dcu_storage.c:406-415`） | 拒绝“事务无效”；没有存储 sink worker |
| DCU 事件监控跨线程访问档案与存储 | `stream_engine_start` 只被 IEMS 调用（`cmd/iems/iems_app.c:504`）；DCU 只 `create_datahub`（`cmd/dcu/main.c:193-196`），`stream_engine_push` 内联执行（`modules/edge_stream/src/stream_engine.c:537-553`） | 拒绝；DCU 没有 StreamEngine 线程，跨线程前提不成立 |

## 4. 待复核，不写成事实

| 外部结论 | 已有证据 | 为什么暂不采纳 |
|---|---|---|
| DCU Class 20 对通信参数只读，SET 实现被 ACL 拒 | `cmd/dcu/dcu_698_appconn.c:74-76` 全部 `rights=1`；`cmd/dcu/dcu_698_comm.c:468` 有 `decode_set` | 机械上确实被 ACL 拒；产品注释称没有 APN/ICCID 来源，可能是 fail-closed 设计，需产品确认是否为缺陷 |

## 5. 拒绝的整体方案

重构报告提出把仓库改成 `kernel/`、`runtime/`、`domains/`、`products/`、`incubator/` 五层，并把 `cmd/dcu` 的 698 实现整体下沉到 `domains/grid_698`。本库不把它作为第一步。

理由：

1. 与 `AGENTS.md` 的变化分层冲突。当前规则是能改边缘不改中心，`modules/edge_core` 与受保护头文件只读。
2. 一次性目录重排会把迁移中的端口复制三份，破坏可回滚性。
3. DCU 698 的 CBMC 证明、偏差文档与对象表必须同一变更更新；整体下沉会把标准符合性变成所有产品的编译依赖，正是 ADR-0010 要避免的。
4. docx 报告自己也说“仓库拆分是目标的最后一步，不是第一步”。

采纳的是其中的具体缝隙：删除五个墓碑文件、9 个桥接收成 3 个端口、`edge_stream` 行业 stage 插件化、控制面先 UDS 后 Go 统一。它们分别进入 09 的阶段 1 到阶段 4。

## 6. 对现有文档的影响

- 00 新增 D-49 到 D-62，并把安全与消防放到最高风险。
- 02 补 `.local`、`build.sh` 副作用与 11 个强制依赖。
- 03 补流计算正确性与产品 WASM 代码混入。
- 04 补 `io_executor` 阻塞、墓碑文件与全局单例。
- 06 补消防倒计时、下行鉴权、主循环阻塞、告警注册表未接线与 645 地址表。
- 07 补应用层下行鉴权缺口、SmartBox 假数据与阻塞。
- 08 补私钥扫描缺口与符号级链接断言。
- 09 增加“缺陷前置”与相应阶段动作。
- 00 增加 DCU AUDIT-01..05 与 IEMS P5-03e WBS 的指针，不把任务池条目复制进债务表。

## 7. 来源

| 报告 | 规模 | 用途 |
|---|---|---|
| EdgeC 架构现状、子系统实现与重构方案.docx | 636 段 | 整体判断、P0 到 P4 路线 |
| EdgeC 边缘计算平台：系统与子系统架构说明书及深度重构.md | 135 KB | P0 缺陷表、子系统细节 |
| edgec_edgeos.md | 26 KB | As-Is 全景，交叉参考 |
| edgec_edgeos_refactor.md | 37 KB | 十大病灶、目录级重构方案 |
