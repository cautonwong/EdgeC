# ADR-0020: 统一扩展应用平台 `edgeos:app@2.0.0`

**状态**：已通过 (Accepted，2026-12-21，按 `SPEC-EXTENSION-APP-PLATFORM-V2-2026-12-21` 批准)

EdgeC 只保留两个执行面：产品进程内 `stream_ring` 数据流管道，以及进程外隔离的 App Runtime。本 ADR 锁定扩展应用（Extension App，`.eapp`）的统一模型，不新增第三个执行面。

## 背景

1. 既有 `edgeos:app@1.0.0`（`sdk/wit/app.v1.wit`）和 `app-host` 只覆盖计算类 WASM 应用；南向协议驱动、北向云连接器、告警/历史/计费、MCP 工具与声明式 UI 各自有分裂成独立 SDK 的提议（如 `device.v1`、`export.v1`），会复制打包、权限、生命周期和错误模型。
2. `infra/drivers/io_drivers/{include,src}/driver_hotplug.{h,c}` 是无生产调用者的进程内 `.so` 热插拔空壳（债务 `D-23`），若被误用会让第三方代码进入核心 `iems`/`dcu` 地址空间。
3. 现场长尾协议与客户定制需要无需重编核心、无需重启核心的运行时部署，同时标准协议与安全关键路径必须继续留在核心内做确定性执行与形式化验证。

## 决策

1. **单一 Extension App 模型，零 SDK 分裂。**
   - 保留冻结的 `edgeos:app@1.0.0`（`sdk/wit/app.v1.wit`）与既有 WASM 应用、`sdk/conformance/vectors.json` 100% 兼容。
   - 新增向后兼容增量超集 `edgeos:app@2.0.0`（`sdk/wit/app.v2.wit`）。计算、南向设备驱动、北向云连接、告警诊断、计费历史、AI Copilot/MCP 工具、声明式 UI 与边缘推理应用共享同一 SDK、同一条 `app-on-event` 循环、同一 `app.yaml` 清单、同一 `edgeos-launcher` 沙箱、同一 `app_grant_cache` 零 SQL 授权引擎与同一应用商店。
   - 不创建独立 `device.v1` / `export.v1` SDK；最小权限由清单 `capabilities` + 注册表 `app_grant` 强制，而非拆分 SDK。
2. **删除进程内热插拔死桩。**
   - 删除 `driver_hotplug.{h,c}`、`test_driver_hotplug.c` 及全部构建/测试引用，关闭 `D-23` 的该死路径。禁止进程内 `.so` / `dlopen` 插件；第三方代码永不在核心 `iems`/`dcu` 地址空间运行。
3. **内置核心与扩展应用边界。**
   - DL/T 698.45、DL/T 645、IEC 104、Modbus RTU/TCP、CAN、OPC UA server、Sparkplug B MQTT 与 IEMS 消防/SOC/rating 联锁等标准协议和安全关键路径保持进程内编译与形式化验证。
   - 长尾协议、专有云、定制分析/计费/诊断技能与站点 UI 以已签名 `.eapp` 在运行时部署，零核心重编、零核心重启。
4. **语言无关线协议与两种执行档。**
   - 每个扩展应用通过继承的 `fd 3`（`socketpair`）使用 4 字节大端长度前缀 UTF-8 JSON 帧通信；协议由 `sdk/abi/functions.json`（增量 `functions.v2.json`）与 `tools/gen_sdk.py` 生成，并由共享 `sdk/conformance/vectors.json` 的 v1/v2 向量校验。
   - `execution_profile` 接受 `"wasm"`（默认，`targets/app-host` + WAMR）与 `"native"`（`edgeos-launcher` 隔离进程），两者共用同一线协议与 Host ABI。
   - SDK 覆盖 C、C++（薄头文件）、Go、Rust（纯 `std`、零外部 crate、`--offline` 可测）、Python 与 JS。
5. **最小权限与能力门控。**
   - 清单 `abi` 接受 `1` 或 `2`。敏感能力 `device_io`、`command.handle`、`command.submit`、`stream.read`、`egress`、`secrets.read`、`alarms.emit`、`history.read`、`schedule.cron`、`ui.pages`、`mcp.tools`、`actions` 默认拒绝，必须清单声明且在注册表事务中授权。
   - 未签名 `.eapp`、原生入口二进制 SHA-256 不匹配、未知能力、未放行 `device_io` 通道或 `egress` 目标必须在 spawn 前 fail-closed（`EDGEC_LAUNCH_ERR_SIGNATURE` / `denied_policy` / `invalid_manifest`）。
   - 所有控制写（`command_write` / `command_submit`）必须先通过核心安全管线（`iems` 消防/SOC/rating/影子门控、`dcu` ACL、`edge_mcp_bus` L0..L3），直接绕过核心安全门控的写路径不可能存在。
6. **v2 Host ABI 能力边界。**
   - 批量遥测与健康：`point_publish_batch`（1..64，热路径零 SQL + 逐样本配额扣减）、`health_report`（`CLOCK_MONOTONIC` 心跳过期即标 `QUALITY_BAD`/stale）。
   - 双向核心门控命令：`command_ack`、`command_submit`，以及宿主向驱动应用投递的 `command_write`。
   - 持久北向流：`stream_pull`（`limit <= 64`）/`stream_ack`，基于核心 SQLite SnF/历史游标，至少一次重投。
   - 应用隔离密钥：`secret_get`（按 `(app_id, key)` 读取 AES-256-GCM `app_secret`，明文不落日志、不进 U0 UI）。
   - 告警/历史/MCP/UI 动作：`alarm_raise`/`alarm_clear`（`source="app.<id>"`，仅可清除自身告警）、`point_history_query`（`max_rows <= 500` + 句柄 ACL）、`schedule.cron`（`schedule_fire` 事件）、`action_ack` 与 `contributes.mcp.tools`/`contributes.ui`。
7. **三层隔离存储与配额。**
   - 宿主 KV（`app_kv`，配额受 `limits.storage_kb` 约束）；私有 `data_dir`（`/var/edgeos/data/apps/<app-id>/`，`MS_NOEXEC|MS_NOSUID|MS_NODEV` 绑定挂载，root 与 `.eapp` 只读，按应用 UID `20000..29999` 隔离并核算磁盘配额）；只读 `.eapp` 包。升级只替换只读包并保留 `data_dir`/`app_kv`，卸载支持 `purge=false|true`。
8. **不变量。**
   - 进程与故障隔离：任一应用崩溃、OOM、挂起或配额超限不得崩溃或阻塞核心 `iems`/`dcu` 的 `libuv` 循环或兄弟应用。
   - 遥测热路径零 SQL：`point_read`、`point_publish`、`point_publish_batch`、`health_report`、`command_*` 授权只读内存 `app_grant_cache`。
   - 零新增可写全局与后门：`global_state_allowlist.tsv` 保持 3，`foundation_backdoors.txt` 保持 0。
   - 有界队列/帧：帧 `<= 1 MiB`，批量 `<= 64`，历史 `<= 500` 行，在途命令/动作每应用 `<= 16`，继承 FD `<= 16`。

## 后果

- `ENDSTATE.md` §3.3 与 `docs/design/app-platform/12-execution-model.md` 按本 ADR 同步：仍是两个执行面；应用运行时按清单支持 `wasm` 与 `native` 两种执行档。
- 新增 `sdk/wit/app.v2.wit`、增量 ABI 描述与六语言 SDK；冻结的 v1 契约、v1 绑定与 `check_app_abi_surface.py` 不改语义。
- 核心新增的 v2 处理器只能通过组合根注入的端口访问产品状态，保持 `edge_app_host` 不链接 DataHub/SQLite 的边界。
- 后续交付按 `EAP-2`..`EAP-6` 分阶段验证 `AC-1`..`AC-10`（含 ASan+LSan、Debug `MALLOC_PERTURB_=170`、Release 与全套守卫）。

## 被否决的方案

1. **拆分 `device.v1` 与 `export.v1` 两套 SDK**：复制打包、权限、生命周期与错误模型，违背单一扩展应用模型。
2. **保留进程内 `.so` 热插拔**：第三方代码进入核心地址空间，无法满足故障隔离与安全边界。
3. **为长尾协议重编核心或复制 app-manager**：违背零核心重启与 IEMS/DCU 共用 runtime 的既有约束（ADR-0012）。
4. **修改/破坏 `app.v1.wit`**：会破坏既有 WASM 应用与 v1 一致性向量，故 v2 只做增量超集。

## 参考

- `SPEC-EXTENSION-APP-PLATFORM-V2-2026-12-21.md`
- `ENDSTATE.md` §3.3
- `docs/design/app-platform/12-execution-model.md`
- `docs/adr/0012-app-platform-host-model.md`、`docs/adr/0019-datahub-ownership.md`
