# 03 数据面

状态：2026-12-04，W1-02c 后。本文描述当前实现。

## 1. 范围

数据面回答四个问题：

1. 一个采样值用什么标识。
2. 它被写到哪里，谁拥有这块内存。
3. 哪些消费者能看到它，看到的是哪个版本。
4. 它如何落盘，掉电会丢什么。

## 2. 测点与寻址

ADR-0010 已废除全局数字 TagID 与契约编译器。`contracts/` 只剩说明、只读白名单和 IDL（`contracts/README.md:1-10`）。当前测点由产品自己定义。

以 IEMS 为例：

1. 宏定义 `IEMS_TAG_VOLTAGE_PHASE_A 1001`（`targets/iems/app/iems_driver_adapter.h`）。
2. 点表项带 `tag_id` 与缩放系数（`targets/iems/app/iems_driver_adapter.c`）。
3. 元数据带单位和上下限（`targets/iems/app/iems_driver_adapter.c`）。
4. 产品覆盖弱符号 `contract_tag_get_meta`（`targets/iems/app/iems_driver_adapter.c`），线性查找。
5. 产品 `iems_tag_map_fn` 把 `(tag_id, device_id)` 映射为稠密 handle：已知点 `device_id * 16 + dense_idx`；系统健康点 9001..9005 使用应用区之前的 8 个保留 handle；未映射返回 `<0`。
6. DCU 的 `dcu_tag_map_fn` 用 698 OAD 算术散列到 `device_id * 32 + slot`；应用区 tag 返回 `<0`。
7. 最新值由每产品实例化的进程内 `point_store` 承载（`components/data_plane/point_store/include/point_store.h`），产品 handle 区 `[0, 131072)`、应用区 `[131072, 135168)`。

应用测点走另一条分配路径。app-manager 在 SQLite 中分配块状槽位（`infra/storage/sqlite_adapters/src/app_points_sqlite.c`），共享 `acl_resolver` 把 `app.<id>.<point>` 解析为 `handle = app_base + slot`（`components/data_plane/point_store/src/acl_resolver.c`）。未解析或未映射的名字返回显式错误，绝不回退为 `idx = tag_id`；该回退路径在 W1-02c 后不存在。

## 3. 数据面结构

### 消息

`pipe_msg_t` 是 64 字节 POD 消息，编译期断言在 `components/edge_core/include/pipe_msg.h`。它带时间戳、tag、值、类型与负载。进程内 BATCH 负载用 `local_batch_t`（定义在 `components/data_plane/stream_ring/include/stream_engine.h`），只在 `edge_stream` 同步管线内有效；REF 负载的指针同样只在进程内有效。两者都不能进入跨进程环。

### 事件环

`shm_ring_t` 用 memfd 创建，头结构在 `components/edge_core/include/shmring.h`。环槽类型是 POD-only 的 `stream_event_t`（64 字节，无指针字段），`shm_ring_write`/`shm_ring_read` 只接受该类型，所以 REF/BATCH 裸指针在编译期就无法入环。创建代码在 `components/edge_core/src/shmring.c`，同时创建命名 FIFO `/tmp/edgeos_ev_<name>` 用于唤醒 Go 消费端。写入先原子预占下标，再复制，最后 release 递增序号；读端用自己的游标，落后时跳读并计 drop。

### 最新值表

`point_store` 是调用方分配、进程私有的 64 字节槽数组（`point_slot_t`，seqlock、dirty 位图、快照/WAL）。产品在组合根创建它，并通过 `edge_latest_value_port_t` 注入消费者（`infra/datahub_bridges/include/latest_value_bridge.h`）。端口只接受标量最新值；未映射的 tag 返回 `-ENOENT`，越界 handle 返回 `-ERANGE`。WAL 追加发生在端口写入成功后；快照/压实由产品定时器调用 `point_store_save_snapshot`。

### 发布与通知

`datahub_publish` 只负责事件环：把 `pipe_msg_t` 转成 `stream_event_t`（REF/BATCH 被拒绝），写环，同步分发细粒度订阅者，然后触发 legacy async 与 listener。最新值写入由产品在发布前调用 `edge_latest_value_port_t.write`（DCU/IEMS 的节点聚合根是唯一入口）。因此不存在 DataHub 影子表与 point_store 的双写。

## 4. 写入与通知路径

以 DCU 一次采集为例：

1. 轮询器提交 698 读（`targets/dcu/app/dcu_poller.c`）。
2. 完成回调进入 `dcu_node_record_reading`（`targets/dcu/app/dcu_node.c`）。
3. 存储 sink 写入 `dcu_storage` 缓存（`targets/dcu/app/dcu_storage.c`）。
4. `_node_publish_device` 先调用 `latest_value.write`（point_store），失败即显式返回；再 `datahub_publish` 发事件。
5. 订阅者同步分发；流引擎由 listener/`uv_async` 唤醒，从环读事件（`components/data_plane/stream_ring/src/stream_engine.c`）。
6. 流引擎结果经 `stream_bus_publish` 写 latest-value 端口并发布事件。
7. 北向经 latest-value 端口读取（`targets/dcu/app/dcu_north_source.c`），适配器实现是 point_store（`infra/datahub_bridges/src/datahub_read_bridge.c`）。
8. REST 经 latest-value 端口读取（`infra/uds_rpc/src/rest_latest_value.c`）。
9. MCP 工具经注入的 `edge_mcp_tool_port_t` 读取/写入同一 store（`components/edge_mcp/src/edge_mcp_dispatcher.c`）。

一次发布产生两次复制：调用方消息到环槽、point_store 槽。没有 POSIX 影子段，也没有 `datahub_shm_publish` / `datahub_shm_read_shadow`（W1-02c 后不存在）。

## 5. 存储路径

### 基础设施 SQLite

`infra/storage/edge_infra_storage/sqlite_service.c` 提供 LITE、SERIES、SHARDING 三种策略。写入先进双缓冲，溢出触发异步 flush，再溢出就丢弃。flush 线程用自己的连接，一批一个 `BEGIN IMMEDIATE` 到 `COMMIT`，失败重试。主连接设置 WAL、`synchronous=NORMAL`、`wal_autocheckpoint`，两个连接都有 5000 ms busy timeout。

GC 每 60 秒运行。SHARDING 策略按表名字典序删除最旧的 `telemetry_YYYYMM`；其他策略按时间删最旧 10%。之后执行 `PRAGMA incremental_vacuum`。所有执行结果都被忽略。

### 存储转发

SnF 适配器读取 `telemetry WHERE synced=0`，送达后标记（`infra/storage/sqlite_adapters/src/snf_sqlite_adapter.c`）。只有 IEMS 接线（`targets/iems/app/iems_app.c`）。DCU 传 NULL，没有 SnF（`targets/dcu/app/dcu_north_adapter.c`）。

### 流写入

`sqlite_sink` 把 SQL 交给一个 uv worker，`sqlite_svc_exec` 再把 SQL 交给另一个 worker，最终在主连接上执行（`components/data_plane/stream_ring/src/standard_stages.c`、`infra/storage/sqlite_adapters/src/stream_sqlite_adapter.c`、`sqlite_service.c`）。管道在第一跳后就恢复，不等待 SQL 完成或顺序。

### 产品持久化

DCU 有独立 SQLite 栈：直接 `sqlite3_open`，自己的 schema，WAL 加 `synchronous=NORMAL`（`targets/dcu/app/dcu_storage.c`）。128 条 RAM 缓存，在满 128 条、10 秒定时、心跳或关闭时刷盘。

IEMS 的最新值持久化绑定 `point_store`：启动时 `point_store_load_snapshot` + `point_store_wal_replay`，每次端口写入成功后 `point_store_wal_append`，定时器调用 `iems_app_persist_compact` 保存快照并截断 WAL（`targets/iems/app/iems_wal_start.c`）。

## 6. 不变量

| 不变量 | 执行位置 | 当前状态 |
|---|---|---|
| `PipeMsg` 恰好 64 字节 | `components/edge_core/include/pipe_msg.h` | 成立 |
| 环槽 `stream_event_t` 恰好 64 字节且无指针 | `components/edge_core/include/shmring.h` 静态断言 | 成立 |
| `point_slot_t` 恰好 64 字节、64 字节对齐、零指针 | `components/data_plane/point_store/include/point_store_types.h` | 成立 |
| 未映射 tag / 未解析名字不回退 | `infra/datahub_bridges/src/datahub_read_bridge.c`、`components/data_plane/point_store/src/acl_resolver.c` | 成立 |
| REF/BATCH 不进跨进程环 | `stream_event_t` 类型边界 + `datahub_publish` 返回 -1 | 成立 |
| point_store 写有 seqlock 保护 | `components/data_plane/point_store/src/point_store.c` | 成立 |
| 订阅回调不得慢，不得重入订阅 API | `components/edge_core/src/datahub.c` | 无强制，自死锁可能 |
| SQLite 单写连接 | `docs/design/SQLITE_SINGLE_CONNECTION.md` | 部分不成立，见 D-11 |

## 7. 已证实的问题

| 编号 | 问题 | 证据 |
|---|---|---|
| D-10 | （历史，W1-02c 后不存在）Go 读端硬编码 ABI 1、C 写端是 ABI 2，Go 侧无法附加 C 影子。影子表已删除，Go 跨语言映射在 W1-03 收口。 | `go/pkg/shm/shm.go` |
| D-11 | 流写入走主连接执行 SQL，可能加入主线程事务或在事件循环上忙等 5 秒 | `sqlite_service.c`；`standard_stages.c`；`app_points_sqlite.c` |
| D-12 | MQTT 后端从未连接，硬编码 broker，发送失败返回成功，后端类型绑定为 HYBRID | `datahub_mqtt.c`（W1-02a 后不存在） |
| D-13 | 路由器默认 best-effort，DDS 与 MQTT 失败被隐藏 | `datahub_router.c`（W1-02a 后不存在） |
| D-14 | （已修复 2026-12-04，W1-02c）DataHub 曾接受 BATCH 指针进入跨进程共享内存；环槽改为 `stream_event_t` 后编译期拒绝。 | `components/edge_core/include/shmring.h` |
| D-15 | 数据库 GC 可能删掉唯一的 `telemetry_YYYYMM` 表；`incremental_vacuum` 未配 `auto_vacuum`；结果被忽略；只统计主库不统计 WAL | `sqlite_service.c` |
| D-16 | 可观测性指标不成立：12001 是写位置取模，不是占用率；12003 注册后从不输出 | `datahub.c` |
| D-17 | 【已修复 2026-12-03，W1-02a】契约残留与 ADR-0010 冲突 | `contracts/schema/core_readonly_whitelist.txt` |
| D-54 | 流算子时间单位分裂。AHRS、Fusion、Radar 把纳秒时间戳除以 1000，EKF 与能量积分除以 `1e9`；RUL 算子没有 EKF 预测与更新 | `stage_ahrs_quaternion.c`；`stage_sensor_fusion.c`；`stage_radar_tracker.c`；`stage_ekf_soc.c`；`energy_integrator.c`；`stage_rul_prediction.c` |

这些问题里 D-10/D-11/D-12/D-13/D-15/D-16 是功能缺陷，不是风格问题。修复按缺陷流程走，单独 ticket 与回归守卫。

## 8. 验证命令

```bash
# 跑数据面相关单测
ctest --test-dir build -R 'datahub|shm|point_store|stream' --output-on-failure

# 交叉语言 ABI（W1-03 前仍保留的 Go 测试）
cd go && go test ./pkg/shm/...
```

## 9. 相关文档

- 数据宪法与共享内存：`components/edge_core/include/pipe_msg.h`、`components/edge_core/include/shmring.h`
- 最新值表：`components/data_plane/point_store/include/point_store.h`
- BATCH 所有权：`docs/design/BATCH_OWNERSHIP.md`
- 单连接存储：`docs/design/SQLITE_SINGLE_CONNECTION.md`
- ADR-0010：`docs/adr/0010-eliminate-global-contracts-and-tagid.md`
- ADR-0019 DataHub 归属：`docs/adr/0019-datahub-ownership.md`
- ADR-0012 应用点位：`docs/adr/0012-app-platform-host-model.md`
