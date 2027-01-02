# 12 执行模型：数据流管道与应用运行时

状态：决定记录（2026-11-15）。本文件只固定运行时边界，不新增功能。

## 1. 结论

EdgeC 有两个执行面，职责不重叠。

| 执行面 | 实现 | 负责 | 不负责 |
|---|---|---|---|
| 数据流管道 | `components/data_plane/stream_ring` | 产品点位上的过滤、变换、聚合、落库、导出 | 应用安装、授权、生命周期 |
| 应用运行时 | `targets/app-host` + `components/edge_app_host`（IEMS/DCU 共享 runtime 与 Host ABI 端口） | 每应用一个 app-host 进程的加载、Host ABI 转发、隔离与配额 | 产品数据流编排、直接访问 DataHub/SQLite |

不新增第三个执行面。应用运行时内部只按清单 `execution_profile` 选择 `"wasm"`（`app-host` + WAMR）、`"native"`（`edgeos-launcher` 隔离进程）或 `"script"`（`app-host` + QuickJS，见下段），共用同一 `fd 3` 线协议与 Host ABI（ADR-0020），不构成第三个执行面。具体来说，不实现独立的 EdgeX 风格 App Functions SDK，也不引入 `pipe_fn(ctx, in, out)` 这套并行插件 ABI，也不引入进程内 `.so` 插件。（未实现）

`execution_profile: "script"`（TS 打包期剥离后的单文件 JS）是上述应用运行时内的第三种清单档位，由 `components/data_plane/script_eapp_host`（QuickJS）承载并链接进 `targets/app-host`（iems 产品闭包与全量构建），不构成新的执行面，也不进入产品主进程二进制。它复用同一签名包准入链：`edgeos-pack --payload` 与 `edge_eapp_build`/`edge_eapp_validate` 强制 `entry_sha256 == SHA-256(payload)` 且载荷为有界合法 UTF-8 JS 文本；`edgeos-launcher` 验签并解析 `script` 清单，从签名清单派生 grants/limits，丢弃客户端 args/env，把校验后的 JS 物化为 sealed memfd 传给沙箱内 `app-host`；安装/升级/回滚沿用既有 `.eapp` 准入与注册表/OTA 状态机（JS 载荷不置可执行位，空载荷拒绝）。脚本顶层语句在启动时求值一次（one-shot；`tick_ms` 事件由 ABI 帧循环应答而不重算）；无 launcher 的直接启动路径对 `script` 失败闭环，未在真机验证（详见 `sdk/README.md`）。

## 2. 数据流管道

现有能力已经覆盖管道式数据处理：

- `components/data_plane/stream_ring/src/pipeline_loader.c` 按 JSON 声明装配 stage。
- `standard_stages.c` 的 `g_standard_stages[]` 当前注册 38 个 stage，覆盖 filter、filter_range、transform、ema、clamp、peak_shave、accumulate、compactor、rbe、moving_average、sqlite_sink 等。
- `stream_engine_register_stage_factory` 允许产品在组合根注册自定义 stage；`stage_wasm` 和 `js_stage` 已经提供受限的自定义代码入口。
- 管道的输入是产品点位 tag，输出通过 `stream_bus_port_t` 或北向驱动离开进程。

管道的所有权属于产品配置，不属于应用包。应用不能直接改产品管道。

## 3. 应用运行时

`app-host` 是唯一的第三方应用运行时：

- **每应用一个独立进程**（DEC-13）：`execution_profile: "wasm"` 由 `app-host` 只加载该应用的一个 WASM 实例；`execution_profile: "native"` 由 `edgeos-launcher` 在受限沙箱中启动已验签 `.eapp` 的原生入口。两种执行档都通过继承的 `fd 3` socketpair 与产品通信；进程崩溃/OOM 只杀死该应用的 PID，兄弟应用继续服务。
- 统一 WIT 契约：冻结 `edgeos:app@1.0.0`（`sdk/wit/app.v1.wit`）定义基础 Host ABI（`point-resolve`、`point-read`、`point-subscribe`、`point-publish`、`log`、`now`）与 `app-init`/`app-on-event`/`app-stop` 导出；增量 `edgeos:app@2.0.0`（`sdk/wit/app.v2.wit`，ADR-0020）增加 `point-publish-batch`、`health-report`、`command-ack`、`command-submit`、`stream-pull`、`stream-ack`、`secret-get`、`alarm-raise`、`alarm-clear`、`point-history-query`、`action-ack`。
- 敏感能力默认拒绝，必须在 `app.yaml` 声明并在注册表事务中 `app_grant` 授权；控制写必须经核心安全管线门控。宿主 KV、私有 `data_dir`（`MS_NOEXEC|MS_NOSUID|MS_NODEV` 绑定挂载 + 配额）与只读 `.eapp` 包构成三层存储，升级保留 `data_dir`/`app_kv`。
- 不链接 DataHub 和 SQLite；所有数据访问经 `app_host_ports_t` 由组合根注入。
- `point_subscribe` 与 `app_on_event` 的投递链路已实现：订阅、每应用事件队列、ack、keepalive、授权复查与平台事件（`grant_changed`、`settings_changed`、`app_will_stop`、`tick`）都在宿主完成；v2 事件（`command_write`、`schedule_fire`、`action_invoke`）按 EAP 阶段接入。

## 4. 为什么不做 App Functions SDK

1. **重复已有引擎。** 38 个注册 stage、JSON 装配、自定义工厂和北向驱动已经在仓库里。另起一套 SDK 会复制同一批职责。
2. **第三套生命周期。** 现在已有产品管道配置和 WASM 应用生命周期。EdgeX 风格 SDK 会引入第三套打包、权限、插件 ABI 和错误模型。
3. **没有真实消费者。** 仓库里没有 EdgeX 应用迁移清单，也没有客户要求运行 EdgeX app functions。先造 SDK 再找应用，不符合最小改动。
4. **权限模型会分叉。** 应用点位的授权走 WIT Host ABI 和注册表；管道如果自带触发器与导出，会绕开这套逐次校验。

## 5. 如果应用需要管道

未来如果出现“应用自带管道”的真实需求，路径是把应用清单里的 `contributes.pipelines` 映射到现有 `pipeline_loader`，而不是新增 SDK：

- 管道仍由 `edge_stream` 执行，stage 仍来自 `g_standard_stages[]` 或组合根注册的工厂。
- 应用只能引用已授权点位，不能新增触发器类型或导出协议。
- 新增的只是清单字段、校验和装载逻辑，不新增运行时。

这条路径当前没有实现。在第一个真实应用出现前，不为它加字段或抽象。

### 5.1 自定义 stage 的扩展方式

产品在组合根调用 `stream_engine_register_stage_factory("type", factory)`，管道 JSON 用 `{"type":"type","config":{...}}` 引用。工厂拿到 `cJSON` 配置，返回一个 `pipeline_stage_t`；不需要改 `pipeline_loader.c` 或核心引擎。

`tests/test_stage_factory_extension.c` 用一个 `test_scale` 工厂加一个 `test_capture` 工厂验证了这条路径：JSON 装载、stage 串联、数据变换都通过公共接口完成。

## 6. 边界规则

- `components/data_plane/stream_ring` 不得包含应用安装、授权、进程管理相关头文件。
- `components/edge_app_host` 和 `targets/app-host` 不得包含 `datahub.h`、SQLite 头文件或 `stream_engine_priv.h`。
- `sdk/` 只做线协议编解码和导出分发，不实现业务逻辑，不直接访问 DataHub。
- **A7 / DEC-14**：`point_subscribe` 对跨应用点位返回 `denied_scope`；跨应用只读走 `point_read`。
- IEMS 与 DCU 共用 `components/edge_app_host` 的 runtime 与 Host ABI 端口，产品只注入 DataHub/点位/设置/KV 后端，禁止在 `targets/` 复制一份 app-manager 或 app-host 监督逻辑。
- 新增执行面必须先改本文件，再写代码；第三方代码不得以进程内 `.so` / `dlopen` 形式进入核心进程。

## 7. 未决

- 平台事件已实现 `grant_changed`、`settings_changed`、`app_will_stop` 与 `tick`；`edgeos:app@2.0.0` 的 v2 Host ABI/事件（`command_write`、`schedule_fire`、`action_invoke` 等）按 ADR-0020 在 `EAP-2`..`EAP-6` 增量落地并验收；`upstream.*`、`registry.generation` 与完整信封 v2 仍未实现。
- 应用清单的 `contributes.pipelines` 只是未来路径，没有字段、schema 或验收。
- 管道的自定义 stage 是否能由应用包提供，取决于沙箱和授权模型，当前不允许。
