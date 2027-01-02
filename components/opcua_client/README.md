# opcua-client

OPC UA Binary 子集客户端 CBB：纯 C11、零堆分配、调用方分配存储、fd 由调用方
授出。对外是 opaque handle（`opcua_client_t`），不依赖任何第三方 OPC UA 库，
不创建 socket，不启线程，不含可写全局/静态变量。

## 安全边界（必须知道）

- **只实现 SecurityPolicy None / MessageSecurityMode None**：链路为明文、
  无证书、无签名、无加密、只支持 Anonymous 用户令牌。**只适用于可信内网/
  测试台架，禁止用于不可信网络。**
- `config.security_mode != NONE` 或 `config.security_extension != NULL` 会以
  `OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED` 拒绝（`create_in` 返回 NULL；
  `opcua_client_config_validate` 给出具体错误码）。`security_extension` 是
  文档化的扩展点，尚未实现，不会假装支持 Sign/SignAndEncrypt。
- 线路上收到非 None 的 SecurityPolicyUri、非空证书字段或未知响应 TypeId
  一律 fail-closed。
- **非 OPC Foundation 认证实现**。服务子集：OpenSecureChannel（Issue/Renew）、
  CreateSession、ActivateSession、CloseSession、Browse、Read、Write、
  CreateSubscription、CreateMonitoredItems、Publish、CloseSecureChannel；
  通知解码 DataChange（TypeId 811）与 StatusChange（规范 TypeId 820；兼容
  旧号 818），其他通知 TypeId 按 opaque 计数透传。**不做**：服务发现、
  MethodCall、History、事件订阅详情、非 Anonymous 身份、证书/加密。

## 传输与调度模型

- `opcua_client_attach_fd(client, fd)` 接收一个**已连接**的 TCP fd；组件只
  调用 `recv`/`send`（`MSG_DONTWAIT`/`MSG_NOSIGNAL`），阻塞/非阻塞 fd 均可。
- 默认 `cfg.owns_fd = false`：调用方拥有 fd，失败或关闭时组件只停止使用它；
  若 `owns_fd = true`，组件在 detach 时 `close(fd)`。
- `opcua_client_start(client, now_ms)` / `opcua_client_poll(client, now_ms)`：
  调用方传入单调时钟毫秒；组件不读时钟。握手、去抖/重连、超时、通道续期
  （75% lifetime）全部由 `poll` 推进。
- 单在途请求（Publish 也算在途；调用方自行再次 `start_publish` 以持续获取
  通知）。`ACTIVE` 之外的业务操作返回 `OPCUA_CLIENT_ERR_STATE`；有在途请求
  返回 `OPCUA_CLIENT_ERR_BUSY`。
- 失败（超时/传输/协议/未知类型/NaN/安全不支持）→ `on_error` → `BACKOFF`，
  指数退避 `base * 2^n` 封顶（`next_retry_ms` 暴露重试时刻，确定性无抖
  动）。组件**不会**自己重连：调用方等重试时刻到达后 `attach_fd` 新 fd 再
  `start`。到达 `ACTIVE` 后退避计数清零。
- 关闭流程：`start_close_session` → 收到 CloseSessionResponse 后 best-effort
  发送 CLO CloseSecureChannel（无响应）→ `CLOSED` 并 detach fd。
- 回调中的字符串/字节串/Variant 数组/浏览引用/通知 DataValue 都是接收缓冲
  区视图，**仅在回调期间有效**；回调内不得重入 `start_*`/`poll`。

## 编解码与 fail-closed

- 公开纯函数 codec：NodeId（two-byte/four-byte/numeric/string/guid/byte
  string）、ExpandedNodeId（namespaceUri 0x80 / serverIndex 0x40）、
  QualifiedName、LocalizedText、ExtensionObject（opaque，不解释未知 TypeId）、
  DiagnosticInfo（嵌套深度受限）、Variant（内建类型 1..25，标量/数组/维度；
  类型 26+ 拒绝）、DataValue（六个 mask 位，线序 sourcePicoseconds 在
  serverTimestamp 之前）。
- 有符号长度：`-1` 仅按规范表示 null；`< -1` 拒绝；长度大于剩余字节或配置
  上限时在读取前拒绝。数组维度乘积必须等于长度。未知 TypeId/错误 NodeId
  encoding/保留 mask 位均拒绝。
- NaN：Float/Double 在编码与解码（标量、数组、嵌套、DataValue、Write 路径）
  一律拒绝，返回 `OPCUA_CLIENT_ERR_NAN`。Infinity 按规范允许并保留。
- Boolean：解码按 Part 6 任意非零字节为 true；编码写 0/1。
- 嵌套深度：Variant/DataValue/ExtensionObject 上限
  `OPCUA_CLIENT_MAX_NESTING_DEPTH`（16），DiagnosticInfo 递归上限
  `OPCUA_CLIENT_MAX_DIAG_DEPTH`（8）。
- 分块：入站 `C` 累积、`F` 完成、`A` 丢弃并报 `ERR_ABORTED`（`ACTIVE` 下
  通道保持可用）；出站按协商 SendBufferSize 切 `C..F`。协商缓冲下限
  `8192`（Part 6 §6.7.1）；超限 chunk/message/chunkCount 均 fail-closed。
  序列号逐 chunk 严格递增（允许 u32 回绕）；响应 RequestId 必须匹配在途
  请求。

## 存储与容量

`opcua_client_storage_size()` 返回调用方需提供的大小（约 220 KiB，包含收发
缓冲与固定结果数组）。`opcua_client_create_in(storage, size, cfg)` 要求
8 字节对齐、大小足够，否则返回 NULL。所有上限常量在
`include/opcua_client.h`；`opcua_client_config_t` 只能降低上限（超上限返回
`ERR_TOO_LARGE`），不能提高。

## 文件

- `include/opcua_client.h`：公开 API、回调、客户端状态/配置（单入口，包含 types 子头）
- `include/opcua_client_types.h`：公开上限、状态码、值视图与 codec/variant API
- `src/opcua_codec.c`：基础读写、NodeId/ExpandedNodeId 文本解析/格式化
- `src/opcua_variant.c`：ExtensionObject/DiagnosticInfo/Variant/DataValue
- `src/opcua_services.c`：请求编码与响应解码（Part 4 服务结构）
- `src/opcua_client.c`、`src/opcua_session.c`、`src/opcua_ops.c`：状态机、
  分块/组帧、握手/续期/关闭、业务操作
- CMake 目标：`edge_opcua_client`（静态库；`CONFIG_EDGEC_PROTO_OPCUA_CLIENT=n`
  时退化为 INTERFACE），`component.meta` 声明 `heap=none`。

## 设备 Profile（零 C 代码）

`profiles/` 下提供两个异构图设备 profile，均为 `kind: edge_point_mapping`、
`protocol: opcua`、`schema_version: 1`，点位带
`handle/name/value_type/access/unit/min/max` 与
`address: { node_id: "ns=..;s=.." 或 "ns=..;i=..", attribute_id: 13, data_type: Double }`：

- `profiles/plc_profile.yaml`：通用 PLC
- `profiles/robot_controller_profile.yaml`：通用机器人控制器
- `profiles/edge_point_mapping.yaml`：按部署选择 profile 并把语义点位 handle
  映射到 profile 点位的索引文件

所有地址均为 **UNCHECKED 占位** 示例，没有真机证据；上现场前按设备手册替换。
`tests/test_opcua_client.c` 的 dual-profile 用例直接解析这两个 YAML，用同一
条客户端 Read 路径按各自 NodeId 发请求，证明新增设备只需 YAML，0 行 C。

## 测试

- `tests/test_opcua_client.c`：codec 黄金向量/全类型往返、配置与存储边界、
  完整握手与全部服务、分块/重装/abort/超限、超时退避/重连/续期、负例、
  dual-profile YAML
- `tests/test_opcua_client_interop.c`：与仓内 OPC UA 服务端引擎经真实
  loopback TCP 互通（读/写/浏览/关闭）
- `tests/test_fuzz_opcua_client.c` + `fuzz/fuzz_opcua_client.c`：固定种子
  确定性变异，内嵌合法 ACK / MSG ReadResponse 种子，`fuzz/corpus/opcua_client/*.hex`
