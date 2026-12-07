# 05 北向

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。

## 1. 两族模型

ADR-0011 把北向分成两族，编排不共用：

| 族 | 方向 | 触发 | 实现 |
|---|---|---|---|
| 服务型 | 外部主站来读或写 | 收到帧 | 从站引擎加 `edge_slave_source_ops_t` |
| 推送型 | 站点上报云 | 定时或事件 | `northbound_mgr` 加传输适配器 |

两族共用"取数由产品实现、组合根注入"的思路，但不共用发布模型。IEC104 从站是应答，不是发布；OPC UA 的地址是 NodeId，不是 topic（`docs/adr/0011-northbound-two-family-model.md`）。

## 2. 服务型北向

### 引擎与端口

从站引擎在 `components/edge_io/src/engines/slave_engine.c`。它把收到的帧交给驱动的 `req_slave_exchange`，驱动再通过 `edge_slave_source_ops_t` 取数或收值（`include/edge_slave_plane.h`）。

端口字段按用途分组：

| 字段 | 用途 | 使用协议 |
|---|---|---|
| `resolve`、`accept` | 标量取值与收值 | 645、Modbus、IEC104 |
| `enumerate` | 总召唤逐点遍历 | IEC101、IEC104 |
| `deadband` | 自发上报死区 | IEC104 |
| `accept_action` | 方法参数原始 A-XDR | 698 ACTION |
| `resolve_axdr`、`accept_axdr` | 完整 A-XDR 取值与收值 | 698 GET/SET |
| `report` | 主动上报队列 | 698 REPORT |

A-XDR 端口规则见 ADR-0013：缓冲由调用方提供、含类型标签、单条属性上限 2048 字节、回落只认 NULL、字段只能追加到结构末尾。

### DCU 698 从站

DCU 是 698.45 服务端。对象模型是表驱动：

- 对象表由 `targets/dcu/mappings/dcu_698_registry.yaml` 生成到 `targets/dcu/generated/dcu_698_objects_gen.h`，运行期行在 `targets/dcu/mappings/dcu_698_object_model.c`。当前 514 行（目录全覆盖），测试断言在 `tests/test_dcu_698_object_model.c:110`。
- Class 20 会话 ACL 表 `k_objects[]` 在 `targets/dcu/app/dcu_698_appconn.c:122`，计数在 `:232-236`，序列化在 `:274`，`0x44000200` 例外在 `:314`。当前 150 项，测试断言在 `tests/test_dcu_698_appconn.c:41`。
- Class 8 参数白名单 11 个 OI，在 `targets/dcu/app/dcu_698_param.h:24-30`。

驱动实现的服务：

| 服务 | 入口 |
|---|---|
| CONNECT | `infra/drivers/io_drivers/src/driver_dlt698.c:450` |
| RELEASE | `:510` |
| SET | `:524` |
| GET-Record | `:616` |
| GET-Normal 与 GET-List | `:683-753` |
| ACTION ACL | `:855` |
| REPORT-Response | `:833` |
| 周期 `req_tick` | `:924` |

ACL 是第一道门，在 `driver_dlt698.c:433-449`。对象模型分派后，类型化 A-XDR 路由在 `targets/dcu/app/dcu_698_axdr.c:583`、`:860`、`:1144`。

事件与上报：节点持有 3000、3005、3011 事件对象、SOE 与停电桥（`targets/dcu/app/dcu_node.c:45-51`）。停电桥产出 3011 与 3106（`targets/dcu/app/dcu_698_outage_bridge.c:21-34`）。上报队列在 `targets/dcu/app/dcu_698_report.c:77`。

OI 8000 遥控 ACTION 是 fail-closed。方法 129 到 131 在 `targets/dcu/app/dcu_698_class_control.c:33-62` 一定拒绝：前两个方法返回 `TEMPORARY`，其余即使继电器映射命中，也因为没有真实 DO 执行返回 `CLASS_MISMATCH`。其他类 ACTION（4300、组、F001）已接线：4300 M3/M6、组 M1/M3/M4/M5 与 F001 M7/M8/M9 在标准帧测试中断言 `DAR_SUCCESS`；4300 M1/M2/M4/M5（无事件存储）与无来源类回 DAR 5。标准一致性见 AUDIT-02..04。硬件写只存在于 `DCU_DEMO_MODE` 下的心跳演示路径（`targets/dcu/app/dcu_heartbeat.c:98-107`、`:131`、`:152`）。

### IEMS 从站

IEMS 同时提供 Modbus 从站与 IEC104 从站：

- Modbus 从站接线在 `targets/iems/app/iems_app.c:229-243` 与 `targets/iems/app/iems_north_adapter.c:171`。
- IEC104 在 `targets/iems/app/iems_north_transport.c:183`（`infra/iec104_transport` 接线），操作表在 `targets/iems/app/iems_north_adapter.c:332`。
- UDS 监听在 `targets/iems/app/iems_north_listener.c:88`。
- 下行接受在 `targets/iems/app/iems_north_adapter.c:233`、`:335`。

## 3. 推送型北向

`northbound_mgr` 在 `components/edge_north/src/northbound_mgr.c`。协议适配在 `components/edge_north/src/north_protocol.c:21-25`，支持 SparkplugB 与 MqttJson。MqttJson 与 SparkplugB 驱动只实现 `req_tick`（`infra/drivers/io_drivers/src/driver_mqtt_json.c:150`、`driver_sparkplug_b.c:194`）。

SnF 的送达判定是整批确认。适配器读取 `telemetry WHERE synced=0`，送达后标记（`infra/storage/sqlite_adapters/src/snf_sqlite_adapter.c:61-138`）。只有 IEMS 接线（`targets/iems/app/iems_app.c:251-253`）。DCU 把 SnF 传成 NULL（`targets/dcu/app/dcu_north_adapter.c:177`）。

## 4. 其他北向面

设备侧只有两个非协议北向面：

| 面 | 入口 | 身份 |
|---|---|---|
| 产品 UDS RPC | `infra/uds_rpc/src/rest_uds_server.c` | `SO_PEERCRED`：`geteuid()` + `EDGE_ALLOWED_PEER_UIDS`，读取请求体前拒绝 |
| `edge-webd` 网络面 | `go/cmd/edge-webd` | TLS + 会话 Cookie + RBAC + CSRF；经 UDS 代理到产品 |

C 产品不绑定任何网络 HTTP 端口（`ci/scripts/check_management_plane.py` 强制）。`edge-webd` 是唯一网络管理面；OpenAPI 只登记真实实现的 19 个操作（`web/openapi/core.yaml`），不再把 Node mock-server 的路径宣称为设备能力。

## 5. 不变量与缺口

| 不变量 | 状态 |
|---|---|
| 服务型北向只应答，不主动下发 | 成立 |
| 北向读影子，不触发南向读 | 成立，DCU 698 通过 `dcu_north_resolve_scalar`（`targets/dcu/app/dcu_north_adapter.c:36`）调用 `dcu_698_value_for_oad`（`:42`）读影子 |
| 下行控制必须过聚合根 | 部分成立；DCU 698 当前一律拒绝，IEMS 有接受路径，但写总开关默认关闭 |
| 从站写 ACL 逐点鉴权 | 成立：引擎纯传输（D-20 已修复），逐点授权在 698 Class 20 ACL 或产品 accept 口；legacy `handle_rx` 驱动无引擎兜底（残余） |
| SnF 不丢数据 | 只有 IEMS 成立（D-41） |
| 文档与实现一致 | 不成立，`app-platform` 与 `cmd/*/CONTEXT.md` 多处声明未实现能力（D-38、D-42） |

## 6. 验证命令

```bash
ctest --test-dir build -R 'dlt698|iec104|modbus|northbound|snf' --output-on-failure
FORMAL_OUT_DIR=/home/power/worktrees/logs/formal-dcu ./ci/scripts/check_formal.sh --strict --owner dcu
python3 ci/scripts/check_dcu_698_catalog.py --root .
```

## 7. 相关文档

- ADR-0011 北向两族：`docs/adr/0011-northbound-two-family-model.md`
- 698 端口：`docs/adr/0013-698-slave-axdr-port.md` 到 `0017-698-slave-report-port.md`
- 698 对象模型：`docs/design/DCU_698_OBJECT_MODEL.md`
- 从站平面：`docs/design/slave_plane_architecture.md`
- 北向深设计：`docs/design/NORTHBOUND_ARCHITECTURE.md`
