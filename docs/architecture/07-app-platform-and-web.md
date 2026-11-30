# 07 应用平台与 Web

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。应用平台文档自述为设计基线，未实现部分按行标记。

## 1. 应用平台模型

设计文档在 `docs/design/app-platform/`。它定义：

- 产品进程是监督者，app-manager 在产品进程内，app-host 是独立进程（`docs/design/app-platform/README.md:26-31`）。
- 进程拓扑是两个常驻进程加一个 CLI（`11-process-topology.md:14`）。
- 应用点位是注册表名字加 DataHub 槽位（`README.md` 与 ADR-0012）。
- 授权按调用逐次判定，宿主暴露的 ABI 只含 point、log、now 等能力（`02-authorization.md:26`）。
- ABI 与 SDK 版本独立演进，主版本不兼容（`03-abi-compatibility.md:17`、`:77`）。

`docs/design/app-platform/README.md:3` 明确写着这是设计基线，不是已实现状态。

## 2. app-host 与 launcher

app-host 是 WAMR 客户进程。每个应用一个实例，通过继承的 socketpair 与产品进程通信（`cmd/app-host/main.c:205`、`:272-275`）。它带 no-exec seccomp（`:297-305`），默认堆与栈各 64 KB（`:310-312`），导出 `app_on_event`（`:241`）。

launcher 是真正的隔离边界：

1. 从状态 fd 读取启动描述并校验（`cmd/edgeos-launcher/main.c:433-450`）。
2. 解析 `/var/edgeos/apps/<app_id>/app-host`，要求 root 所有、无 suid（`:80-119`、`:458`）。
3. 设置 `PDEATHSIG`、检查调用者是 root、配置 cgroup 内存与进程数、只读挂载、降权（`:464-486`）。
4. 可选 seccomp、清理 fd、构建最小环境、`fexecve`（`:491-527`）。

产品侧由 `edge_launcher_spawn` 创建 socketpair、fork 并交接状态 fd（`adapters/linux_platform/src/edge_launcher_client.c:87`、`:124`、`:131`、`:147`、`:158`）。只有 IEMS 使用这条链路（`cmd/iems/iems_app_runtime.c:416-466`）。DCU 与 SmartBox 没有 app-manager 或 app-host。

## 3. 注册表、授权与包

app-manager 在 `modules/edge_mgmt/src/edge_app_mgr.c`：

- 安装先写 `.new` 与 pending 标记，再保存一条记录（`:298`、`:364`）。
- 启动只改状态（`:388`），真正执行由 IEMS 运行时完成。
- 升级带授权快照（`:650`），支持崩溃注入（`:806`），卸载写墓碑（`:1010`）。

设计文档要求单写者用 `BEGIN IMMEDIATE` 事务（`docs/design/app-platform/01-registry-transaction.md:13`）。实现里 `app_repo_sqlite.c:50`、`:90`、`:107` 是单条语句，没有 `BEGIN` 或 `COMMIT`。一致性靠补偿标记与恢复，不是原子事务。

包格式 `.eapp` 用 Ed25519 签名 manifest 与 wasm，校验边界、签名与 import 白名单（`modules/edge_mgmt/src/edge_eapp.c:51`、`:105`、`:122`）。

授权实现：`cmd/iems/iems_app_host_ports.c:27` 有 `authz_check`，`:111` 有读范围，`:134` 有读，`:188` 在 v1 拒绝应用点订阅，`:244` 有发布，`:264` 检查 `points.publish`。授权存储是 SQLite。声明、审批、撤销的完整工作流与审计分级在当前代码里没有证据。

应用点位由 SQLite 块分配（`adapters/sqlite_adapters/src/app_points_sqlite.c:42`，释放 `:363`）。存储配额 `storage_kb` 未实现（`cmd/iems/iems_app_manager_adapter.c:548-554`）。

ABI 只有一个常量 `EDGE_APP_ABI_VERSION "1.0.0"`（`sdk/c/edge_app_sdk.h:18`），没有协商或兼容矩阵。

## 4. HTTP API

设备侧 HTTP 是手写 libuv HTTP/1.1（`adapters/rest_api/src/rest_server.c:1127`、`:1187`）。只接受 GET、POST、HEAD 与 Content-Length 请求体，不支持 chunked（`:1127-1172`）。路由是前缀表 `rest_dispatch_ex`（`:879-957`），覆盖 `/api/v1/apps/*`、`system/time`、`actor/set`、`io/raw`、`contracts`、`devices`、`stream`、`data/latest`。

响应是临时对象：成功 `{"status":"ok"}`，失败 `{"error":"not_found"}`（`:145`、`:198`、`:357`）。没有认证、会话、CSRF、TLS、请求 ID 或幂等键。

`rest_uds_server.c` 复用同一分派器，只做 uid 白名单（`:56`、`:139`、`:183`）。`web_server.c` 只服务静态文件（`:131`、`:142`）。

OpenAPI 在 `web/openapi/core.yaml`，有 50 个路径与 57 个操作，声明 `sessionCookie` 与 `x-auth-level`。设备侧只实现少数真实路由，例如 `system/time`、`actor/set`、`io/raw`（`rest_server.c:891-893`）；多数路径由 Node mock-server 实现（`web/mock-server/server.mjs`）。前端 E2E 验证 mock，不验证设备。

至少有三套响应 envelope：

| 面 | envelope |
|---|---|
| C 设备 REST | `{"status"}` 或 `{"error"}`（`rest_server.c:145`） |
| Go edge-api-core | `{code,message,data,meta}`（`go/pkg/api/envelope.go:16-39`） |
| Web SDK | `{code,message,details,requestId}`（`web/core/src/sdk/http.ts:74-81`） |

## 5. MCP 与 AI

`modules/edge_mcp` 是 JSON-RPC 2.0 分发器，支持 `initialize`、`tools/list`、`tools/call`、`ping`（`modules/edge_mcp/src/edge_mcp_dispatcher.c:402`、`:420`、`:426`、`:482`）。内置四个 DataHub 工具：`read_tags`、`write_tag`、`get_tag_meta`、`scan_abnormal`（`:28`、`:73`、`:130`、`:163`）。总线支持动态注册与审计（`edge_mcp_bus.c:81`、`:128`、`:224`、`:356`）。传输是手写 libuv 的 stdio、UDS 与 WebSocket（`modules/edge_mcp/src/transport/mcp_ws.c:19-115`）。

`adapters/mcp_industry` 注册四个本地计算工具：`dcu_analyze_power_quality`、`smartbox_eval_transformer_life`、`iems_optimize_tou_schedule`、`security_simulate_interlock`（`mcp_tools_registration.c:11-32`）。

独立 `cmd/edge_mcp_server` 自己创建 DataHub 共享内存 `/edgeos_mcp`，容量 512，没有生产者（`cmd/edge_mcp_server/main.c:86-88`），并暴露 WS 与 HTTP :8089（`:155`）。没有产品拉起它。IEMS 改为在 CLI 内嵌分发器（`cmd/iems/iems_cli.c:57-121`）。

Web copilot 硬编码 Ollama `http://localhost:11434` 与 MCP `ws://...:8089`（`web/core/src/services/AIProviderService.ts:73-80`、`:184`），并且总在共享壳里挂载（`web/core/src/ui/AppShell.vue:190`）。

`modules/edge_ai` 是九个独立 C 内核，没有模型格式或推理运行时。`edge_runtime` 的 ONNX guard 只做 int8 缩放与调用计数（`modules/edge_runtime/src/onnx_host_guard.c:40-49`）。这些是算法原型，不是可用推理引擎。

## 6. Web

### 壳与产品

`createProductApp` 用构建期注册表组合 Pinia、路由与页面（`web/core/src/app/createProductApp.ts:20`、`:34-71`）。路由只来自注册表，守卫只做用户体验，不做授权（`web/core/src/app/router.ts:20-44`、`:46-77`）。可见性是纯函数，文件自述不是授权（`web/core/src/sdk/visibility.ts:1-10`）。

DCU 使用 `web/products/dcu/product.yaml`，IEMS 使用 `web/products/iems/product.yaml`，两者都加生成的注册表，Vite 别名直接指向 core 源码，`/api` 代理到 mock（`web/products/dcu/vite.config.ts:16-40`、`web/products/dcu/product.yaml:22-30`）。SmartBox 绕过平台，直接 `createApp(App)`（`web/products/smart_box/src/main.ts:1-6`），没有产品清单或注册表，却有自己的 Playwright 工程。

### 状态与 SDK

- 会话：启动先 `/system/info` 再 `/auth/me`（`web/core/src/app/stores/session.ts:38-59`）。
- 配置事务：`/api/v1/config/transactions*`（`web/core/src/app/stores/configTransaction.ts:59-166`）。
- HTTP：加 CSRF、`X-Request-Id`、`Idempotency-Key`，并归一化错误（`web/core/src/sdk/http.ts:48-85`）。
- 实时：WebSocket `/api/v1/ws`（`web/core/src/sdk/live.ts:37`）。
- 事务视图是纯函数，带截止时间（`web/core/src/sdk/transaction.ts:45-90`）。
- schema 校验是手写的四类型校验器（`web/core/src/sdk/schema.ts`）。

### 构建与测试

`web/package.json` 声明 workspace 为 `core` 加 `products/*`（`:5-8`）。`tooling/cli.mjs` 从 core manifest、产品清单与 OpenAPI 生成注册表，并检查权限、发布范围、边界与体积（`cli.mjs:48-60`、`tooling/lib/registry.mjs:35-210`）。入口预算 300 KB，分块预算 100 KB。

Playwright 有四个工程：iems、ai、dcu、smartbox，启动 mock-server 与三个 Vite 服务（`web/playwright.config.ts:13-24`、`:33-54`）。mock-server 有 2231 行、60 个操作，带真实会话、CSRF、RBAC 与配置事务状态机（`server.mjs:610-620`、`:695`、`:1135-1240`、`:1444`），另有独立 watchdog 做超时回滚（`watchdog.mjs:20-60`）。

依赖声明与安装版本不一致：core 声明 `vue-router ^5.5.1`、`pinia ^4.1.0`、`js-yaml ^5.5.0`、`axios ^1.21.1`、TypeScript `^7.0.2`（`web/core/package.json:12-16`），实际安装是 vue-router 4.6.4、pinia 2.3.1、TypeScript 5.9.3。axios 1.21 是旧版本线。core 只有 `tsc` 脚本，没有 `tsconfig.json`（不存在），`npm run build` 很可能失败。

## 7. Go 服务

| 服务 | 作用 | 状态 |
|---|---|---|
| `go/cmd/edge-api-core` | 读 C DataHub 共享内存，暴露 tag 读、批读、备份、指标 | 因 ABI 漂移读不到数据（D-10） |
| `go/cmd/smart-box-gateway` | SmartBox 专用 API，登录加 RBAC | 产品专用 |
| `go/cmd/edge-gateway` | 开发态反向代理与服务注册 | 注册无认证（`go/cmd/edge-gateway/main.go:44-53`、`:128`、`:320`） |
| `go/cmd/edge-ops` | 设备列表与详情 | 控制面原型 |
| `go/cmd/ui-backend` | 演示 SPA 与内存 UI 配置 | 仅 `scripts/start_mesh.sh` 使用 |
| `go/internal/p2p`、`twin`、`webrtc`、`logger` | 无命令行导入者 | 未使用 |

## 8. 问题清单

| 编号 | 问题 | 证据 |
|---|---|---|
| D-31 | 设备 REST 无身份；OpenAPI 多数路径只有 mock 实现，设备侧只有少数真实路由 | `rest_server.c:879-957`、`:891-893`；`web/openapi/core.yaml`；`web/mock-server/server.mjs` |
| D-32 | 三套响应 envelope 与六个 API 面 | `rest_server.c:145`；`go/pkg/api/envelope.go:16-39`；`web/core/src/sdk/http.ts:74-81` |
| D-33 | 应用平台半成品；目标产品已定为 DCU 与 IEMS（2026-11-30），代码只在 IEMS；事务与 ABI 声明未实现 | `docs/design/app-platform/README.md:3`、`:26`；`cmd/iems/iems_app_manager_adapter.c:61`；`app_repo_sqlite.c:50-107`；`sdk/c/edge_app_sdk.h:18` |
| D-34 | 两套 WASM 栈；`edge_stream` 里还有产品专用 WASM 代码；独立 MCP 守护进程的 DataHub 无生产者 | `modules/edge_stream/src/wasm_runtime/wasm_mgr.c:170-342`；`rehab_companion.c`、`game_feedback.c`、`ota_verifier.c`、`radar_tinyml_operator.c`；`cmd/app-host/main.c`；`cmd/edge_mcp_server/main.c:86-88` |
| D-35 | Go 网关无认证或未使用 | `go/cmd/edge-gateway/main.go:44-53`；`go/internal/p2p` 等无导入者 |
| D-36 | Web 依赖声明与安装不一致，core 缺 tsconfig，SmartBox 绕过注册表 | `web/core/package.json:12-16`；`web/products/smart_box/src/main.ts:1-6` |
| D-27 | 前端 E2E 只证明 mock | `web/playwright.config.ts:13-24`；`web/mock-server/server.mjs` |
| D-53 | SmartBox 运行时造假数据、截断 JSON、主循环阻塞 | `cmd/smart_box/smartbox_ble_adapter.c:53-64`、`:90-99`；`smartbox_uds_ipc.c:12-48`；`smartbox_hw_io_adapter.c:29-41` |
| D-52 | IEMS MQTT 下行无应用层身份与命令幂等 | `cmd/iems/iems_north_adapter.c:169-238` |
| D-59 | 产品专用 WASM 代码放在公共流层 | `modules/edge_stream/src/wasm_runtime/rehab_companion.c`、`game_feedback.c`、`ota_verifier.c`、`radar_tinyml_operator.c` |

## 9. 验证命令

```bash
# C 设备 API 与 app host
ctest --test-dir build -R 'rest_|app_host|app_mgr|eapp' --output-on-failure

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
