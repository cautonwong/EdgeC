# 03 数据面

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。

## 1. 范围

数据面回答四个问题：

1. 一个采样值用什么标识。
2. 它被写到哪里，谁拥有这块内存。
3. 哪些消费者能看到它，看到的是哪个版本。
4. 它如何落盘，掉电会丢什么。

## 2. 测点与寻址

ADR-0010 已废除全局数字 TagID 与契约编译器。`contracts/` 只剩说明、只读白名单和 IDL（`contracts/README.md:1-10`）。当前测点由产品自己定义。

以 IEMS 为例，一个测点从宏走到影子槽位：

1. 宏定义 `IEMS_TAG_VOLTAGE_PHASE_A 1001`（`cmd/iems/iems_driver_adapter.h:29`）。
2. 点表项带 `tag_id` 与缩放系数（`cmd/iems/iems_driver_adapter.c:112`）。
3. 元数据带单位和上下限（`cmd/iems/iems_driver_adapter.c:550-551`）。
4. 产品覆盖弱符号 `contract_tag_get_meta`（`cmd/iems/iems_driver_adapter.c:593`），线性查找（`:584-590`）。
5. 槽位由 `iems_tag_map_fn` 计算（`cmd/iems/iems_driver_adapter.c:425-432`）。
6. 唯一性表在 `cmd/iems/points/iems_point_model.c:54-90`，每个设备 16 点、最多 64 设备。当前只有测试断言唯一性（`cmd/iems/points/iems_point_model.h:20-22`）。
7. DataHub 在 `cmd/iems/iems_node.c:88` 注入 mapper。DCU 在 `cmd/dcu/dcu_node.c:362` 注入 `dcu_tag_map_fn`（`cmd/dcu/dcu_router.c:14-34`）。

单位与缩放有三个来源：`edge_tag_meta_t` 的 unit/min/max（`foundation/include/contract_data_types.h:22-34`）、协议点表的 `.scaler`（同文件 `:128-261`）、旧 Go 侧 `go/pkg/tags/tags.go:180-194`。驱动只输出原始值（`adapters/io_drivers/src/driver_can.c:9-11`），调用方负责缩放（`cmd/iems/iems_driver_adapter.c:294-316`）。

唯一性检查目前是装饰性的。`tools/check_contract_collisions.py:31` 依赖不存在的 `contracts/schema/domains/*.yaml`；`scripts/check_tag_consistency.sh:22-83` 依赖不再生成的 `build/products/*/generated/contracts.c`。两者都空跑通过，`build.sh:59` 仍调用后者。这是 D-05 的一部分。

应用测点走另一条分配路径。app-manager 在 SQLite 中分配块状槽位（`adapters/sqlite_adapters/src/app_points_sqlite.c:42`，释放 `:363`），产品进程计算 `app_tag = app_base + slot`（ADR-0012）。DataHub 的 `map_fn` 返回小于 0 时回退为 `idx = tag_id`（`modules/edge_core/src/datahub_shm.c:284-289`）。回退让映射错误静默变成槽位冲突，见 D-05。

## 3. DataHub 结构

### 消息

`pipe_msg_t` 是 64 字节 POD，编译期断言在 `foundation/include/pipe_msg.h:36-78`。它带时间戳、tag、值、类型与负载。BATCH 负载是 `void *` 加 `count`（`pipe_msg.h:65-68`），只在进程内有效，规则见 `docs/design/BATCH_OWNERSHIP.md`。

### 环形缓冲

`shm_ring_t` 用 memfd 创建，头结构在 `modules/edge_core/include/shmring.h:29-49`。创建代码在 `modules/edge_core/src/shmring.c:43-120`，同时创建命名 FIFO `/tmp/edgeos_ev_<name>` 用于唤醒 Go 消费端（`:102-120`）。写入先原子预占下标，再复制，最后 release 递增序号（`:190-211`）。读端用自己的游标，落后时跳读并计 drop（`:213-232`）。

### 影子表

影子表是命名 POSIX 共享内存 `/edgeos_shadow_<name>`，头文件 `modules/edge_core/include/datahub_shm.h:8-29`。当前头是 ABI v2，40 字节，后面跟 `capacity * 64` 字节记录。创建和校验在 `modules/edge_core/src/datahub_shm.c:44-197`，附加在 `:199-271`。

本地写用 `uv_mutex` 加 `flock`，再加奇偶 seqlock（`modules/edge_core/src/datahub.c:112-166`）。本地读重试 8 次（`:264-289`）。

### 发布与通知

`datahub_publish` 先复制到环形槽，再复制到影子槽（`datahub_shm.c:273-292`）。细粒度订阅者在写线程内同步调用，受 `sub_lock` 保护，可按 tag、掩码、域、设备与死区过滤（`datahub.c:168-216`）。旧回调用合并的 `uv_async_send` 唤醒（`:218-225`）。流引擎在自己的 `uv_async` 上排空环形缓冲并回写结果（`modules/edge_stream/src/stream_engine.c:111-137`）。

### 后端

后端虚表在 `modules/edge_core/include/datahub_ops.h:78-143`，注册表在 `datahub.c:20-36`。路由器按 SHM、DDS、MQTT 顺序扇出，默认 `BEST_EFFORT`，至少一个后端成功就返回 0（`modules/edge_core/src/datahub_router.c:106-127`、`:162-173`）。

| 后端 | 当前行为 |
|---|---|
| SHM | 满时覆盖，写端不阻塞；drop 只在慢读者追上时计数 |
| DDS | YC best-effort、YX reliable、YK reliable；`dds_write` 返回值被忽略（`datahub_dds.c:132-145`） |
| MQTT | QoS1、`PERSISTENCE_NONE`、硬编码 `tcp://127.0.0.1:1883`、从不调用 connect、未连接也返回 0（`modules/edge_infra/bus_mqtt/datahub_mqtt.c:19-63`） |

## 4. 写入与通知路径

以 DCU 一次采集为例：

1. 轮询器提交 698 读（`cmd/dcu/dcu_poller.c:641-644`）。
2. 完成回调 `_on_read_done`（`cmd/dcu/dcu_poller.c:564-586`）。
3. 存储 sink `_node_record_telemetry`（`cmd/dcu/dcu_node.c:313-318`）写入 `dcu_storage` 缓存（`cmd/dcu/dcu_storage.c:97-124`）。
4. 同一采样发布到总线 `_node_publish_device`（`cmd/dcu/dcu_node.c:185-191`）。
5. `datahub_shm_publish` 复制消息（`datahub_shm.c:278`），环形槽复制（`shmring.c:198`），`dcu_tag_map_fn` 计算槽位（`cmd/dcu/dcu_router.c:14-34`），最后在锁与 seqlock 下写影子（`datahub.c:129-142`）。
6. 订阅者同步分发（`datahub.c:168-216`），环形监听者由 `uv_async` 唤醒（`:221-225`）。
7. 流引擎从自己的序号读环，运行管道，再把结果发回总线（`stream_engine.c:111-137`）。
8. 北向经 latest-value 端口读取（`cmd/dcu/dcu_north_source.c:23-27`），适配器当前实现是 DataHub shadow（`adapters/datahub_bridges/src/latest_value_bridge.c`），`northbound_mgr` 排空并编码（`modules/edge_north/src/northbound_mgr.c:442-467`）。
9. REST 经 latest-value 端口读取，并用 `msg.tag_id == tag_id` 过滤空槽（`adapters/rest_api/src/rest_latest_value.c:12-28`）。

一次发布产生三次复制：调用方消息到栈副本、环形槽、影子槽。DDS 再加一次 SDK 样本转换（`datahub_dds.c:76-82`）。MQTT 把调用方栈上的指针交给异步 Paho（`datahub_mqtt.c:49-56`），生命周期依赖 Paho 行为。

## 5. 存储路径

### 基础设施 SQLite

`modules/edge_infra/storage/sqlite_service.c` 提供 LITE、SERIES、SHARDING 三种策略。写入先进双缓冲，溢出触发异步 flush，再溢出就丢弃（`:916-956`）。flush 线程用自己的连接（`:594-612`），一批一个 `BEGIN IMMEDIATE` 到 `COMMIT`（`:614-687`），失败重试（`:714-725`）。主连接设置 WAL、`synchronous=NORMAL`、`wal_autocheckpoint`（`:764-770`），两个连接都有 5000 ms busy timeout（`:608`、`:764`）。

GC 每 60 秒运行。SHARDING 策略按表名字典序删除最旧的 `telemetry_YYYYMM`；其他策略按时间删最旧 10%。之后执行 `PRAGMA incremental_vacuum`。所有执行结果都被忽略（`:60-95`）。

### 存储转发

SnF 适配器读取 `telemetry WHERE synced=0`，送达后标记（`adapters/sqlite_adapters/src/snf_sqlite_adapter.c:61-138`）。只有 IEMS 接线（`cmd/iems/iems_app.c:255-257`）。DCU 与 SmartBox 传 NULL，没有 SnF（`cmd/dcu/dcu_north_adapter.c:177`、`cmd/smart_box/smartbox_north_adapter.c:100`）。

### 流写入

`sqlite_sink` 把 SQL 交给一个 uv worker，`sqlite_svc_exec` 再把 SQL 交给另一个 worker，最终在主连接上执行（`modules/edge_stream/src/standard_stages.c:209-235`、`adapters/sqlite_adapters/src/stream_sqlite_adapter.c:5-7`、`sqlite_service.c:1133-1136`、`:1146-1162`）。管道在第一跳后就恢复，不等待 SQL 完成或顺序。

### DCU 存储

DCU 有独立 SQLite 栈：直接 `sqlite3_open`，自己的 schema，WAL 加 `synchronous=NORMAL`（`cmd/dcu/dcu_storage.c:30-92`）。128 条 RAM 缓存（`:97-124`），在满 128 条、10 秒定时、心跳或关闭时刷盘（`:180-223`、`cmd/dcu/main.c:47-64`、`cmd/dcu/dcu_heartbeat.c:26`、`:54`）。没有保留期与 GC。

## 6. 不变量

| 不变量 | 执行位置 | 当前状态 |
|---|---|---|
| `PipeMsg` 恰好 64 字节 | `foundation/include/pipe_msg.h:36-78` | 成立 |
| 影子头 ABI 与布局一致 | `datahub_shm.h:11-29`，`datahub_shm.c:150-164` | C 侧成立；Go 侧不成立，见 D-10 |
| 槽位映射单射且小于容量 | `datahub.c:113-124` | 越界会拒绝；冲突静默 |
| BATCH 不跨进程或异步边界 | `stream_bus_port.h:30-38`，`stream_engine.c:77-82` | 流层成立；DataHub 不设防 |
| 影子写有 seqlock 保护 | `datahub.c:112-166` | 成立 |
| 订阅回调不得慢，不得重入订阅 API | `datahub.c:169-216`，`:304-316` | 无强制，自死锁可能 |
| SQLite 单写连接 | `docs/design/SQLITE_SINGLE_CONNECTION.md:67-71` | 部分不成立，见 D-11 |

## 7. 已证实的问题

| 编号 | 问题 | 证据 |
|---|---|---|
| D-10 | Go 读端硬编码 ABI 1、头 32 字节，C 写端是 ABI 2、头 40 字节。C 段大小是 `40 + 64*n`，不是 64 的倍数，Go 的 legacy 回退也拒绝。`edge-api-core` 无法附加 C 影子 | `go/pkg/shm/shm.go:12-17`、`:63-100`、`:134-181`；`datahub_shm.h:8-17`；`datahub_shm.c:74-75`、`:105-117` |
| D-11 | 流写入走主连接执行 SQL，可能加入主线程事务或在事件循环上忙等 5 秒 | `sqlite_service.c:1133-1136`、`:1146-1162`；`standard_stages.c:209-235`；`app_points_sqlite.c:145` |
| D-12 | MQTT 后端从未连接，硬编码 broker，发送失败返回成功，后端类型绑定为 HYBRID | `datahub_mqtt.c:19-63` |
| D-13 | 路由器默认 best-effort，DDS 与 MQTT 失败被隐藏；没有配置路径切到 ALL_REQUIRED | `datahub_router.c:123-126`、`:172` |
| D-14 | DataHub 接受 BATCH 指针进入跨进程共享内存，违反 BATCH 规则 4 | `pipe_msg.h:65-68`；`datahub_shm.c:278-291`；`docs/design/BATCH_OWNERSHIP.md:18` |
| D-15 | 数据库 GC 可能删掉唯一的 `telemetry_YYYYMM` 表；`incremental_vacuum` 未配 `auto_vacuum`；结果被忽略；只统计主库不统计 WAL | `sqlite_service.c:63-94`、`:764-770` |
| D-16 | 可观测性指标不成立：12001 是写位置取模，不是占用率；12003 注册后从不输出 | `datahub.c:773-788`；`datahub_shm.c:187` |
| D-17 | 契约残留与 ADR-0010 冲突：`contract_registry`、弱符号查找、`datahub_init_from_contract`、只读白名单里的过期路径 | `foundation/src/contract_registry.c:9-95`；`modules/edge_core/src/datahub.c:723-731`；`contracts/schema/core_readonly_whitelist.txt:19-24` |
| D-54 | 流算子时间单位分裂。AHRS、Fusion、Radar 把纳秒时间戳除以 1000，EKF 与能量积分除以 `1e9`；`pipe_msg.h:43` 写明 ts 是纳秒。RUL 算子没有 EKF 预测与更新，只读初始状态并输出近似恒 100% | `stage_ahrs_quaternion.c:37`；`stage_sensor_fusion.c:31`；`stage_radar_tracker.c:37`；`stage_ekf_soc.c:53`；`energy_integrator.c:36`；`stage_rul_prediction.c:31-40` |
| D-59 | 产品专用 WASM 代码放在公共流层 | `modules/edge_stream/src/wasm_runtime/rehab_companion.c`、`game_feedback.c`、`ota_verifier.c`、`radar_tinyml_operator.c` |

这些问题里 D-10 到 D-13 是功能缺陷，不是风格问题。修复按缺陷流程走，单独 ticket 与回归守卫；重构方案只负责消除产生它们的结构。D-54 来自外部复核，已在当前树复核，详见 [10-external-review-adoption.md](10-external-review-adoption.md)。

## 8. 验证命令

```bash
# 跑数据面相关单测
ctest --test-dir build -R 'datahub|shm|sqlite|stream' --output-on-failure

# 交叉语言 ABI
cd go && go test ./pkg/shm/...
```

## 9. 相关文档

- 数据宪法与共享内存：`foundation/include/pipe_msg.h`、`modules/edge_core/include/datahub_shm.h`
- BATCH 所有权：`docs/design/BATCH_OWNERSHIP.md`
- 单连接存储：`docs/design/SQLITE_SINGLE_CONNECTION.md`
- ADR-0010：`docs/adr/0010-eliminate-global-contracts-and-tagid.md`
- ADR-0011 DataHub 归属：`docs/adr/0011-datahub-ownership.md`
- ADR-0012 应用点位：`docs/adr/0012-app-platform-host-model.md`
