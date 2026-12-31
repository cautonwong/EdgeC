# 07 应用平台与 Web

状态：2026-12-07，基线 `main@d4405c7a`。本文描述当前实现。应用平台设计文档自述为设计基线，其中过时段落以本文为准。

## 1. 应用平台模型

当前实现：

- 产品进程内的 app-manager 持有注册表与授权。wasm 应用对应一个独立 `app-host` 进程，进程内链接 WAMR；sidecar 应用对应一个独立原生进程。
- 启动由产品向 `edgeos-launcher` 发 `launch_spec_t`；launcher 校验 `.eapp`、设置沙箱并 `fexecve` 执行 app-host（wasm）或签名 payload（sidecar）。
- `app-host` / sidecar 通过继承的 socketpair 与产品通信。应用数据与控制全部经产品中转，应用不直连 `edge-webd`。
- 应用点位是注册表名字加产品槽位；授权按调用逐次判定，带 `grant_generation`。
- ABI v1 冻结在 `sdk/wit/app.v1.wit`；ABI v2 以 `sdk/wit/app.v2.wit` 作为增量超集，`sdk/abi/functions.v2.json` 中未落地的 host-v2 函数标记 `not_supported`。manifest 的 `abi` 接受 1 或 2：`execution_profile: "native"` 仅允许 ABI 2，ABI 1 只接受 `wasm`/`sidecar`/`shared`（`components/edge_mgmt/src/app_manifest.c`）。

`docs/design/app-platform/` 描述设计基线。其中“两个常驻进程加一个 CLI”、`SOCK_SEQPACKET` 与实例令牌等段落与 `main@d4405c7a` 的代码不一致，以本文与 01 为准。

### 执行档位状态

| 档位 | 状态 | 证据 |
| --- | --- | --- |
| A `wasm` | 已实现 | `targets/app-host/main.c` 链接 WAMR；产品经 launcher 拉起 |
| B `sidecar` | 已实现 | `.eapp` payload 为单文件入口；app-manager 保存 `execution_profile`；`app_host_runtime_start_ex` 按档位启动；launcher 校验签名包、解出 root 属主 payload 并校验哈希后 fexecve；`tests/test_sidecar_guardrail.c` 覆盖 Go/Python/QuickJS 与 launcher |
| C `shared` | 未实现 | 设计见 `docs/design/app-platform/04-isolation-and-faults.md` |

细节、运行命令与“证明了什么、没证明什么”见 [12-sidecar-profiles.md](12-sidecar-profiles.md)。

## 2. app-host 与 launcher

app-host 是 WAMR 客户进程。每个应用一个实例，通过继承的 socketpair 与产品进程通信（`targets/app-host/main.c:219`、`:286-289`）。它带 no-exec seccomp（`:311-314`），默认堆与栈各 64 KB（`:319-321`），导出 `app_on_event`（`:255`）。

launcher 是真正的隔离边界：

1. 从状态 fd 读取启动描述并校验（`targets/edgeos-launcher/main.c:434-451`）。
2. 校验 `<apps_root>/<app_id>/package.eapp` 的 Ed25519 签名，并从签名 manifest 读取 `execution_profile`；wasm 档解析固定的 `app-host`，sidecar 档把签名 payload 解到 root 属主的 `app.payload`、校验 SHA-256 后执行该 payload（`targets/edgeos-launcher/eapp_verify.c`）。
3. 要求执行对象 root 所有、无 suid、路径经 `realpath` 包含在 apps root 内（`targets/edgeos-launcher/sandbox.c:63-98`）。
4. 设置 `PDEATHSIG`，按 `SO_PEERCRED` UID 白名单校验调用者，配置 cgroup 内存与进程数、只读挂载、降权（`targets/edgeos-launcher/main.c:465-487`）。
5. 可选 seccomp、清理 fd、构建最小环境、`fexecve`（`targets/edgeos-launcher/sandbox.c:296-362`）。

产品侧由 `edge_launcher_spawn` 创建 socketpair、fork 并交接状态 fd（`infra/platform/src/edge_launcher_client.c:87`、`:124`、`:131`、`:147`、`:158`）。IEMS 与 DCU 都装配这条链路；DCU 的 unit 与打包缺口见 01。

产品与 `app-host` 之间是 `socketpair(AF_UNIX, SOCK_STREAM)`，`app-host` 继承 fd 3。帧为 4 字节大端长度加 UTF-8 JSON，单帧上限 1 MiB（`components/edge_app_host/src/app_host_runtime.c:556`、`sdk/c/edge_app_sdk.c:66-82`）。没有共享内存或 eventfd。每个产品最多 8 个 `app-host`（`components/edge_app_host/include/app_host_runtime.h:22`）。WAMR 是链接进 `app-host` 的库，不是独立进程。

## 3. 注册表、授权与包

app-manager 在 `components/edge_mgmt/src/edge_app_mgr.c`：

- 安装先写 `.new` 与 pending 标记，再保存一条记录（`:298`、`:364`）。
- 启动只改状态（`:388`），真正执行由产品运行时完成（IEMS 与 DCU）。
- 升级带授权快照（`:650`），支持崩溃注入（`:806`），卸载写墓碑（`:1010`）。

设计文档要求单写者用 `BEGIN IMMEDIATE` 事务（`docs/design/app-platform/01-registry-transaction.md:13`）。实现里 `app_repo_sqlite.c:50`、`:90`、`:107` 是单条语句，没有 `BEGIN` 或 `COMMIT`。一致性靠补偿标记与恢复，不是原子事务。

包格式 `.eapp` v1 用 Ed25519 签名 manifest 与 payload，校验边界与签名（`components/edge_mgmt/src/edge_eapp.c:51`、`:105`、`:122`）。payload 的语义由 manifest `execution_profile` 决定：`wasm` 走 wasm import 白名单；`sidecar` 跳过该白名单，要求 payload 非空且是可执行单文件入口（ELF magic 或 `#!`）。签名始终覆盖 manifest 与 payload；`shared` 档在安装与启动处拒绝。

授权实现：`targets/iems/app/iems_app_host_ports.c:28` 有 `authz_check`，`:111` 有读范围，`:134` 有读，`:188` 在 v1 拒绝应用点订阅，`:244` 有发布，`:264` 检查 `points.publish`。授权存储是 SQLite。审批与撤销已有实现：`go/cmd/edge-webd/server.go:378-383` 暴露 `PUT/DELETE /api/v1/apps/<id>/grants`，产品经 control port 的 `approve_grant`/`revoke_grant` 写入 SQLite 并刷新 `app_grant_cache`（`targets/iems/app/iems_app_manager_adapter.c:809-870`）。过期未实现：grant 查询不读 `expires_at`，`denied_expired` 不会产生。

应用点位由 SQLite 块分配（`infra/storage/sqlite_adapters/src/app_points_sqlite.c:42`，释放 `:363`）。存储配额 `storage_kb` 未实现（`targets/iems/app/iems_app_manager_adapter.c:548-554`）。

ABI 只有一个常量 `EDGE_APP_ABI_VERSION "1.0.0"`（`sdk/c/edge_app_sdk.h:18`），没有协商或兼容矩阵。

## 4. 管理面 API

C 产品不绑定网络 HTTP 端口。`infra/uds_rpc/src/rest_uds_server.c` 在 `AF_UNIX`/`SOCK_STREAM` 上提供 HTTP/1.1：`EDGE_UDS_SOCK`（缺省 `/run/edgec/<product>.sock`）在 `umask(0177)` 下 bind，inode 恒为 `0600`；每个连接先做 `SO_PEERCRED`，只放行 `geteuid()` 与 `EDGE_ALLOWED_PEER_UIDS`，在任何请求字节被读取前拒绝未授权 uid。路由由 `rest_dispatch_product` 分派，覆盖 `system/info`、`health`、`points/latest`（进程内 point_store 批读）、`devices`（真实 inventory）、`apps` 生命周期/授权/secret，以及 `control`（经 `edge_api_control` 标记 `CMD_ACTION_CONTROL`，不回退到 `io/raw`）。

所有路由使用同一 canonical envelope：

| 面 | envelope |
|---|---|
| C UDS RPC | 成功 `{data, request_id}`；错误 `{code, message, details, request_id}`（`rest_uds_server.c`） |
| Go `edge-webd` | 同一 envelope，经 UDS 代理读写（`go/cmd/edge-webd/server.go`） |
| Web SDK | 解包成功后只把 `data` 交给页面；错误保留 `code/message/details/request_id`（`web/core/src/sdk/http.ts`） |

OpenAPI 在 `web/openapi/core.yaml`，只登记 `edge-webd` 真实实现的 21 个操作（`x-anonymous-allowlist` 仅 login/system-info/health），不把 mock-server 路径宣称为设备能力。前端 E2E 由 `acceptance/run_webui.sh` 拉起真实 `iems`/`dcu` 与真实 `edge-webd`，不再使用 mock-server。

## 5. MCP 与 AI

`components/edge_mcp` 是 JSON-RPC 2.0 分发器，支持 `initialize`、`tools/list`、`tools/call`、`ping`（`components/edge_mcp/src/edge_mcp_dispatcher.c:402`、`:420`、`:426`、`:482`）。内置四个 DataHub 工具：`read_tags`、`write_tag`、`get_tag_meta`、`scan_abnormal`（`:28`、`:73`、`:130`、`:163`）。总线支持动态注册与审计（`edge_mcp_bus.c:81`、`:128`、`:224`、`:356`）。L2 五防遥测与 L3 复核凭证经消费者定义的 `mcp_bus_security_port_t` 注入，端口缺失、读取失败或校验失败一律 fail-closed。传输是手写 libuv 的 stdio 与 UDS（`components/edge_mcp/src/transport/mcp_stdio.c`、`mcp_uds.c`）。

`infra/mcp_industry` 注册四个本地计算工具：`dcu_analyze_power_quality`、`smartbox_eval_transformer_life`、`iems_optimize_tou_schedule`、`security_simulate_interlock`（`mcp_tools_registration.c:11-32`）。

IEMS 在 CLI 内嵌分发器（`targets/iems/app/iems_cli.c:58-122`）；独立 `edge_mcp_server` 守护进程已随 W0-02 删除。

Web copilot 的 Ollama `http://localhost:11434` 与 MCP `ws://...:8089` 默认端点只在运行时 feature flag 打开时建立连接（`aiCopilotEnabled()`：`__EDGEOS_FEATURES__.aiCopilot` 或 `VITE_ENABLE_AI_COPILOT=1`）；共享壳默认不挂载 AI 抽屉（`web/core/src/services/AIProviderService.ts`、`web/core/src/app/layouts/AppShell.vue`）。

`components/edge_ai`（W2-05）与 `edge_runtime` 的 ONNX/联邦/算子融合/CEP WASM-NN 原型（W2-06，无产品消费者）已删除；`edge_runtime` 现在只保留 `peak_shaving` 与 `algorithm_sum` 两个被数据面消费的纯算法。仓库不再宣称内置推理运行时。

## 6. Web

### 壳与产品

`createProductApp` 用构建期注册表组合 Pinia、路由与页面（`web/core/src/app/createProductApp.ts:20`、`:34-71`）。路由只来自注册表，守卫只做用户体验，不做授权（`web/core/src/app/router.ts:20-44`、`:46-77`）。可见性是纯函数，文件自述不是授权（`web/core/src/sdk/visibility.ts:1-10`）。

DCU 使用 `web/products/dcu/product.yaml`，IEMS 使用 `web/products/iems/product.yaml`，两者都加生成的注册表，Vite 别名直接指向 core 源码，`/api` 代理到 mock（`web/products/dcu/vite.config.ts:16-40`、`web/products/dcu/product.yaml:22-30`）。

### 状态与 SDK

- 会话：启动先 `/system/info` 再 `/auth/me`（`web/core/src/app/stores/session.ts:38-59`）。
- 配置事务：`/api/v1/config/transactions*`（`web/core/src/app/stores/configTransaction.ts:59-166`）。
- HTTP：加 CSRF、`X-Request-Id`、`Idempotency-Key`，并归一化错误（`web/core/src/sdk/http.ts:48-85`）。
- 实时：WebSocket `/api/v1/ws`（`web/core/src/sdk/live.ts:37`）。
- 事务视图是纯函数，带截止时间（`web/core/src/sdk/transaction.ts:45-90`）。
- schema 校验是手写的四类型校验器（`web/core/src/sdk/schema.ts`）。

### 构建与测试

`web/package.json` 声明 workspace 为 `core` 加 `products/*`（`:5-8`）。`tooling/cli.mjs` 从 core manifest、产品清单与 OpenAPI 生成注册表，并检查权限、发布范围、边界与体积（`cli.mjs:48-60`、`tooling/lib/registry.mjs:35-210`）。入口预算 300 KB，分块预算 100 KB。

Playwright 有四个工程：`real-iems`（真实栈验收）、iems、ai、dcu（开发态 mock）。真实栈工程不启动 mock-server：`acceptance/run_webui.sh` 先起产品进程与 `edge-webd`，再以 `EDGE_WEBUI_REAL=1` 运行 `real_stack.spec.ts`（`web/playwright.config.ts`、`web/tests/e2e/real_stack.spec.ts`）。

`web/core/package.json` 的依赖范围已对齐 lockfile（vue-router、pinia、axios、js-yaml、typescript），补齐 `web/core/tsconfig.json`；`npm ci && npm run build` 通过并生成两份产品 `dist`。AI Copilot 的 Ollama/MCP 直连改为运行时 feature flag（`__EDGEOS_FEATURES__.aiCopilot` / `VITE_ENABLE_AI_COPILOT`），默认不挂载。

## 7. Go 服务

| 服务 | 作用 | 状态 |
|---|---|---|
| `go/cmd/edge-webd` | 唯一 Go 二进制：TLS/AuthN/RBAC/CSRF/静态 WebUI/WS，经 UDS 代理 C 产品 | 已启用；零 `go/pkg/shm`、零 `/dev/shm` |

`go/cmd/` 下不再有其他命令；`edge-api-core`、`edge-gateway`、`edge-ops`、`ui-backend`、`demo-algo`、`demo_shm` 与 `go/internal/{p2p,twin,webrtc,logger}`、`go/pkg/shm` 已删除。

## 8. 问题清单

| 编号 | 问题 | 证据 |
|---|---|---|
| D-31 | 【已修复 2026-12-04，W1-03】C 产品 UDS-only；网络管理面统一到 `edge-webd`；OpenAPI 只登记真实路由 | `infra/uds_rpc/src/rest_uds_server.c`；`go/cmd/edge-webd`；`web/openapi/core.yaml` |
| D-32 | 【已修复 2026-12-04，W1-03】单一 canonical envelope | `rest_uds_server.c`；`go/cmd/edge-webd/server.go`；`web/core/src/sdk/http.ts` |
| D-33 | 应用平台在 IEMS 与 DCU 均装配。剩余缺口：DCU 的 unit 与打包、IEMS 的 root 属主前置、grant 过期未实现，见 01 与本节 | `targets/iems/app/iems_app_manager_adapter.c:61`；`targets/dcu/app/dcu_app_platform.c`；`sdk/c/edge_app_sdk.h:18` |
| D-34 | 【已修复 2026-12-03，W0-02】仓库只有 `targets/app-host` 一套 WASM 运行时 | `targets/app-host/main.c` |
| D-35 | 【已修复 2026-12-04，W1-03】遗留 Go 命令与包已删除，`go/cmd/` 只有 `edge-webd` | `go/cmd/edge-webd`；`ci/scripts/check_management_plane.py` |
| D-36 | 【已修复 2026-12-04，W1-03】依赖对齐 lockfile；补齐 core tsconfig；`npm ci && npm run build` 通过 | `web/core/package.json`；`web/core/tsconfig.json` |
| D-27 | 【已修复 2026-12-04，W1-03】验收 E2E 直连真实产品 + 真实 `edge-webd` | `acceptance/run_webui.sh`；`web/tests/e2e/real_stack.spec.ts` |
| D-52 | IEMS MQTT 下行无应用层身份与命令幂等 | `targets/iems/app/iems_north_adapter.c:169-238` |

## 9. 验证命令

```bash
# C 设备 API 与 app host
ctest --test-dir build -R 'rest_|app_host|app_mgr|eapp|sidecar_guardrail' --output-on-failure

# Web
cd web && npm run build && npm run test:e2e

# Go
cd go && go test ./...
```

## 10. 相关文档

- 应用平台设计：`docs/design/app-platform/`
- ADR-0012：`docs/adr/0012-app-platform-host-model.md`
- Web 设计：`web/docs/`
- OpenAPI：`web/openapi/core.yaml`
