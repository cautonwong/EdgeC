# 公共结构体审计

状态：2026-12-06。扫描范围：六层布局中四层可复用层的公共契约头
（`foundation/include/**/*.h`、`components/**/include/**/*.h`、
`domain/**/include/**/*.h`、`infra/**/include/**/*.h`）里的具名
`struct X { ... }` 定义。当前共 11 个（与 `ci/baseline/public_structs.txt` 一致）。
扫描范围与 `ci/scripts/c_source_scan.py` 的共享布局常量
（`PUBLIC_HEADER_GLOBS`）同源；扫描面为空时门禁失败，不允许空转通过。

分类：

- **value**：纯值/配置，按值或只读指针传递，公开字段就是契约。
- **interface**：虚表或驱动容器，公开函数指针字段是设计本身。
- **handle**：调用方持有或零分配节点，公开布局用于 `sizeof` 或内联存储。
- **legacy**：当前不进构建或没有实现，不新增消费者。

| 结构体 | 文件 | 分类 | 结论 |
|---|---|---|---|
| `net_buf_simple` | `foundation/include/net_buf.h` | value | 线性缓冲视图，公开字段即契约，保留 |
| `net_buf` | `foundation/include/net_buf.h` | value | 分片缓冲节点，公开字段即契约，保留 |
| `edge_queue` | `foundation/include/queue.h` | value | 侵入式链表节点，`edge_queue_data` 依赖公开布局，保留 |
| `storage_driver_s` | `infra/storage/edge_infra_storage/include/storage_ops.h` | interface | ops 虚表 + `priv_ctx` + 名称 + `owns_priv`，驱动容器，保留 |
| `edge_req_s` | `components/edge_core/include/edge_request.h` | handle | 调用方持有的请求节点，`ops`/`priv_data` 是注入契约，保留 |
| `pipeline_stage_s` | `components/data_plane/stream_ring/include/stream_engine.h` | handle | 零分配 stage 节点，`storage_cfg`/`storage_state` 是内联存储，公开布局是设计的一部分，保留 |
| `pipeline_loader_ctx_s` | `components/data_plane/stream_ring/include/stream_engine.h` | value | 加载器依赖注入配置，保留 |
| `bus_engine_s` | `components/edge_io/include/bus_engine.h` | interface | 总线引擎虚表 + `user_data`，保留 |
| `mcp_transport_s` | `components/edge_mcp/include/edgeos/mcp_transport.h` | interface | 传输虚表，保留 |
| `edge_driver_s` | `components/edge_session/include/edge_driver.h` | interface | 协议驱动虚表 + `ctx_size`，保留 |
| `edge_north_source_ops_s` | `components/edge_session/include/edge_north_plane.h` | interface | 北向取数端口虚表，保留 |

## 结论

- 没有发现需要立即改不透明指针的领域聚合泄漏。两个 handle 的私有字段暴露是有意的
  调用方存储设计，代价是布局变化会破坏 ABI；项目当前 `abi_stability=source-only`，可接受。
- 六层化（`W2-01b`）删除了旧的 `modules/`、`include/` 根目录；旧的扫描 glob 因此
  空转近一个月。本次把扫描面改为六层共享布局常量，并把当时存在的 11 个具名结构体
  全部登记；空扫描面现在会失败而不是静默通过。
- `pipeline_stage_s` 的公开布局和零分配绑定，改动它要同时改加载器、池和测试，不划算。
- 产品侧对象模型与存储结构体保留在 `targets/<product>/` 内部，不属于公共契约头。

## 门禁

`ci/scripts/check_public_structs.py` 使用 `c_source_scan.py` 的
`PUBLIC_HEADER_GLOBS` 扫描同一组头文件，并与 `ci/baseline/public_structs.txt` 比对：

- 新增公共 struct 没有登记，检查失败。
- 删除 struct 允许，基线可以在同一次改动里收缩；基线指向不存在的文件立即失败（`STALE_BASELINE`）。
- 登记格式 `path|name|class`，分类与本文一致。

新增公共 struct 时，先在这里写结论，再更新基线。
