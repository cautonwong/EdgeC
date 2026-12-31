# EdgeC 终态宪章 (ENDSTATE v2.3)

- 版本: v2.3 (2026-12-03)，以静态架构宪章形式锁定终态范围、六层目录模型、七大承重墙、双运行时家族、已决架构裁决与可证伪完成判据。
- 文档地位: 本文件是终态范围、架构裁决与完成判据的唯一仓库级真理，与 [AGENTS.md](AGENTS.md) 同级必读。[AGENTS.md](AGENTS.md) 承载协作与验证规则，[docs/architecture/README.md](docs/architecture/README.md) 描述当前实现，执行计划与证据目录不得另立终态。
- 仓库自包含铁律: 本文件严禁引用仓外本地绝对路径，严禁手工填写易变快照数字；动态测试计数、覆盖率与债务余量由 CI 自动生成的 `status.json` 看板汇报（目标态）。

## 权威终态蓝图 (可编辑 SVG)

### 图 1: 静态六层架构、七大承重墙与零侵入扩展

![EdgeC 终态架构蓝图 v2.3](docs/architecture/diagrams/edgec_endstate_01_architecture_blueprint_editable.svg)

源文件: [edgec_endstate_01_architecture_blueprint_editable.svg](docs/architecture/diagrams/edgec_endstate_01_architecture_blueprint_editable.svg)

### 图 2A: 工业能源运行时全景 (Profile A)

![EdgeC 工业能源运行时全景 Profile A v2.3](docs/architecture/diagrams/edgec_endstate_02_runtime_data_security_editable.svg)

源文件: [edgec_endstate_02_runtime_data_security_editable.svg](docs/architecture/diagrams/edgec_endstate_02_runtime_data_security_editable.svg)

### 图 2B: 具身机器人运控与安全底座 (Profile B · 独立立项)

![EdgeC 具身机器人运控与安全底座 Profile B v2.3](docs/architecture/diagrams/edgec_endstate_02b_robotics_runtime_editable.svg)

源文件: [edgec_endstate_02b_robotics_runtime_editable.svg](docs/architecture/diagrams/edgec_endstate_02b_robotics_runtime_editable.svg)

### 图 3: 全自动可信交付流水线与单源治理体系

![EdgeC 全自动可信交付流水线与单源治理体系 v2.3](docs/architecture/diagrams/edgec_endstate_03_trusted_delivery_verification_editable.svg)

源文件: [edgec_endstate_03_trusted_delivery_verification_editable.svg](docs/architecture/diagrams/edgec_endstate_03_trusted_delivery_verification_editable.svg)

---

## 0. 执行摘要

EdgeC 的终态是一套纯净 C11 六层工程底座，按声明式 `product.yaml` 裁剪驱动两类严格隔离的独立运行时家族:

1. **Profile A · 工业能源监督型运行时 (10-100 ms 监督面 + 可选 RT 保护平面):**
   - **DCU (台区智能融合终端):** 声明式单源 DL/T 698.45 对象表与 ACL、采集/控制/事件/上报/SnF、真实 ESAM 安全、应用平台必选与 P6 证据。
   - **IEMS (工商业储能 / 微电网 / 车外超充换电站):** 分两阶段交付: `IEMS-R1` 按标准站点剖面与规格权威完成 v3 业务切换与回滚演练（与点位改造、应用平台解绑）；`IEMS-R2` 补齐完整应用平台与长尾模板。
   - **FTU / DTU (配电自动化终端):** 共享参数化 `domain/dist_terminal` 核心与薄产品剖面（目标态），不复制两套组合根；EdgeC 负责 104 多主站、61850 MMS、定值区、SnF 与集中型 FA；硬实时保护、高频录波、1 ms 硬件 SOE、就地 FA、重合闸与 IEC 61850 GOOSE (<=3 ms) 物理隔离在独立 RT 协处理器平面，经 `rt_terminal_port_t` 交互。FTU 明确豁免应用平台，DTU 可选。
2. **Profile B · 具身机器人运控与安全底座 (独立立项运行时，目标态):**
   - 复用图 1 七大承重墙、`foundation/` 纯库、图 3 可信验证流水线，以及升级后的 `memfd` / `DMA-BUF` / `CycloneDDS` 零拷贝机制 (`components/zc_bus`)。
   - 将硬实时运控核升格为一等公民: 10-20 kHz EtherCAT DC / CAN-FD 关节驱动 + 500 Hz-1 kHz `PREEMPT_RT`/RTOS 确定性运控核 (`domain/robotics_wbc`) + 独立硬件安全岛 MCU/STO (<5 ms，ISO 13849 PL d-e / SIL 2-3)。
   - 上层原生开放 ROS 2 / C++20 / Python 桥接 VLA 算法层，明确不混入 `libuv` 监督环、标量 `point_store`、SQLite、Go `edge-webd` 或 WAMR 应用商店。

---

## 1. 七大承重墙 (Seven Load-Bearing Walls)

以下七条为终态目标；其中部分已由编译器、链接器与 G1 结构门禁在 CI 强制，尚未清零的项目以只减账本记录现状（文中现状数字为 2026-12-30 复核时的账本基线值，以 `ci/baseline/` 与 `ci/scripts/` 当前实现为准）:

1. **不透明聚合根:** 聚合结构体藏入 `.c`，公开 `.h` 仅暴露前置声明句柄与纯 POD 值对象；命令入口原子维护不变量，禁止贫血 Setter 与子实体指针逃逸。现状：`datahub_t` / `stream_engine_t` 仅在公共头前置声明，结构体位于私有头；`check_aggregate_boundary.py` 账本为空（0 条）。
2. **全资源 User Alloc:** 内存 (Allocator/调用方缓冲)、fd、socket、设备节点、SHM、线程、定时器与子进程全由组合根 (`targets/`) 创建并注入；启动期有界分配，热路径零堆分配；`domain/` 与 `components/` 严禁私自调用 `malloc`/`open`/`socket`/`pthread_create`。现状：`ci/baseline/resource_discipline.txt` 记录 `foundation/`+`domain/`+`components/` 源 `.c` 的 `heap_calls=131`（`getenv_calls=0`、`thread_creations=0`），由 `ci/scripts/check_resource_discipline.py` 只减跟踪；`check_caller_allocated_storage.py` 检查调用方存储与放置构造器零堆分配，当前账本为空；`ci/baseline/limits.txt` 的 `ZERO_DYNAMIC_MEMORY_GUARD`/`STACK_USAGE_GUARD` 上限均为 0，`check_no_dynamic_memory.py`/`check_stack_usage.py` 账本为空。
3. **消费者定义端口:** 业务与组件端口头归属消费者自身 `include/`，`infra/` 向上 include 实现依赖反转；`foundation/` 严禁堆放业务端口，只保留极简系统原语 (`allocator`/`clock`/`log`/`crypto_ops`/`thread_port`)。现状：`foundation/include/` 为系统原语与纯线缆 codec；业务/组件端口头在消费者 `include/`（例如 `components/edge_core/include/edge_latest_value_port.h`、`components/edge_io/include/edge_port.h`），由 `check_foundation_purity.py`/`check_plane_isolation.py` 约束。
4. **零可变全局与零跨域串扰:** `domain/`、`components/`、`foundation/`、`infra/` 零可变全局状态，组件全可重入；`nm` 二进制符号门禁保证各产品镜像零跨域死符号。现状：`ci/baseline/global_state_allowlist.tsv` 仍允许 3 个 foundation 注册型可写全局（`foundation/src/edge_log.c:15 s_default_logger`、`foundation/src/edge_thread_port.c:5 s_thread_port`、`foundation/src/hal_crypto.c:3 s_active_crypto_ops`）；`check_global_state_placement.py` 对新增全局直接失败（非零白名单，账本陈旧条目即红）。
5. **实时与安全分级隔离:** 工业监督面 (10-100 ms)、RT 运控/保护面 (1-20 kHz / GOOSE <3 ms) 与安全岛 STO 物理隔离，绝不混跑。
6. **按场景选型最小权限运行面:** 工业侧 C 产品主进程非 root 运行且仅暴露本地 UDS RPC，网络 HTTP/TLS/AuthN/CSRF/WebUI 独占归属单一非 root Go `edge-webd`；机器人侧走零拷贝 DMA-BUF/DDS + ROS 2 开放桥，绝不强塞工业管理面。
7. **声明式产品配方:** `products/<p>/product.yaml` 决定单产品构建、链接与单元测试闭包（目标态）；新工程师可在 30 分钟内单产品独立构建并跑通全部单元测试。现状：`-DEDGEC_PRODUCT=<p>` 已实现；单产品 DCU 构建当前不包含 `edgeos-launcher` 与 `app-host`（`CMakeLists.txt:486-489`），应用平台部署缺口见 `docs/architecture/01-system-context.md`。

---

## 2. 六层目录与依赖铁律 (目标态)

依赖方向严格单向: `targets -> components -> domain <- infra`，全层依赖零外部依赖的 `foundation`。

| 层 | 目标态落位 | 职责与变化频率 | 硬边界约束 |
|---|---|---|---|
| **产品清单** | `products/<p>/product.yaml`（目标态） | 纯声明式裁剪 domain / components / infra 与运行时开关 | 零业务代码 |
| **薄组合根与高频映射** | `targets/<p>/`（目标态，`app/`、`mappings/`、`systemd/`） | 独占资源创建注入 (`main <= 100` 行)、单一 `config_load()`、协议 ID 映射表 (698 OI / 104 IOA / Modbus 寄存器)、静态 `product_profile_t` | 吸收高频产品/站点差异，保护 `domain/` 不震荡；零 `getenv()` 散落 |
| **通用技术组件** | `components/`（目标态） | 跨产品可复用技术机制 (HOW): `acq`、`edge_io`、`northbound`、`event`/`time`/`control`/`paramset` 与按需勾选数据面 (`point_store`、`stream_ring`、`zc_bus`) | 零业务不变量、零公开 `<uv.h>`、自持技术端口头 |
| **纯净领域核心** | `domain/`（目标态） | 低频稳定的物理与安全不变量 (WHAT): `common/`、`dcu_grid/`、`iems_ess/`、`dist_terminal/`、`app_governance/`、`robotics_wbc/` | 零 `libuv`、零 `SQLite`、零 `zlog`、零协议 ID、自持业务端口头 |
| **基础设施实现** | `infra/`（目标态，合并原 `adapters/` 与 `edge_infra*`） | 操作系统、驱动与外部栈实现: `platform/`、`uds_rpc/`、`drivers/`、`storage/`、`crypto/`、`dds_shm/`、`rt_safety_hw/`、`ros2_bridge/` | 向上 include 消费者端口实现 DIP；**目标态：唯一允许私有 `.c` 包含 `<uv.h>` 的层；现状：`components/` 下仍有 34 个文件（26 `.c` + 8 `.h`）私有包含 `<uv.h>`（`domain/` 与 `foundation/` 为 0），`check_public_uv_boundary.py` 禁止 PUBLIC/include 边界泄漏，私有包含缺口待收敛** |
| **纯净基础库** | `foundation/` | 零三方依赖纯 C11 基座: `types/error`、`net_buf`、`codec` 线缆纯字节编解码、系统原语 (`allocator`/`clock`/`log`/`crypto_ops`/`thread_port`) | `nm -u` 零 `uv_*` 与 `zlog_*`；严禁存放业务端口头 |

---

## 3. 核心架构契约

### 3.1 工业数据面 (Profile A: 一次收敛，取消六阶段双写)

- **`components/point_store`（目标态）:** 纯进程内调用方分配的 64 字节缓存行对齐 POD 最新值表（`_Static_assert(sizeof(point_slot_t) == 64)`，零指针），含 `handle`、`owner_id`、`source_ts_ns`、`server_ts_ns` (`CLOCK_MONOTONIC`)、`seq`、`stale_after_ms`、`type`/`quality`/`flags`、`value union` 与防伪共享填充。索引严格分段 (`[0, product_count)` 静态产品区 + `[app_base, app_base+4096)` 应用区)，彻底删除 `idx = tag_id` 回退与写锁内同步回调。WAL 与快照直接绑定已提交槽位。
- **`components/stream_ring`（目标态）:** 独立事件、录波与批流环。跨进程 POD 环与进程内零拷贝批流 (`local_batch_t`) 使用不同 C 类型，编译期拒绝裸指针跨进程。
- **`acl_resolver`（目标态）:** 共享 C 库读静态 `product_profile_t` (`product@major`) 与注册表快照，统一解析 `product.<p>.<name>` 与 `app.<id>.<point>` 为 `(handle, grant_generation)`。历史数据永按 `(app_id, point_name, contract_version)` 建键，不绑槽位。
- **彻底删除:** 废除全局契约编译器、`contract_registry`、`datahub_mqtt`（MQTT 归属推送型北向）、`datahub_router` 静默吞错路由器，以及 Go 侧对 C 共享内存的跨语言直接映射。

### 3.2 管理面、权限反转与生产 Linux 运维

- **单一管理面:** C 产品进程严禁直接绑定网络 HTTP/HTTPS 端口，仅暴露本地版本化 UDS RPC (`umask(0177)` 先于 `bind` + `SO_PEERCRED` 校验 UID + 唯一错误结构 `{code, message, details, request_id}`)。
- **单一 Go `edge-webd`（目标态）:** 取代全部遗留 Go 网关与 C REST，独占 TLS 1.3、认证/RBAC、CSRF、静态 WebUI 与 WebSocket 实时推送，一切查询/变更经 UDS 代理，严禁触碰 `/dev/shm` 或 SQLite。Playwright E2E 直连真实 `edge-webd` 与产品进程。
- **权限反转:** 产品 C 进程全部以非 root 专用用户运行在 `systemd` 沙箱下 (`NoNewPrivileges=yes`、`ProtectSystem=strict`、cgroup 限额、`Type=notify`、`WatchdogSec`、`SIGTERM` 有序刷盘)。`edgeos-launcher` 改为极小受限独立辅助服务（或 `systemd` transient unit），仅受理授权产品 UID 的已验签 `.eapp` 启动请求。
- **编译加固与真加密:** Release 强制 `-fstack-protector-strong`、`-D_FORTIFY_SOURCE=2`、`-fPIE -pie`、`-Wl,-z,relro,-z,now`，由 CI `readelf` 门禁验真。全部加密/验签统一走 `infra/crypto` (OpenSSL/PSA + 硬件 ESAM)，消灭明文 `app_secret`、XOR 假加密、全零 DLMS IV 与子串 License 校验。
- **两层 OTA 与时钟免疫:** OS 固件 A/B 分区回滚归属 BSP/镜像层（EdgeC 自检健康后触发标记钩子）；应用与配置位于独立数据分区，原子写入 `temp -> fsync -> rename -> dir fsync`；全部内部超时与 `app_now` 强制 `CLOCK_MONOTONIC`。

### 3.3 应用平台契约 (IEMS + DCU 必选，DTU 可选，FTU 豁免)

- **单一 Extension App 运行时（WASM + Native）:** 每个扩展应用运行在独立 OS 进程中；`execution_profile: "wasm"` 走 `targets/app-host`（WAMR），`execution_profile: "native"` 走最小受限 `edgeos-launcher` 沙箱，两者共用 `fd 3` 长度前缀 JSON 线协议与只读根/no-exec 隔离。第三方代码永不进入核心 `iems`/`dcu` 地址空间，禁止进程内 `.so` / `dlopen` 热插拔（ADR-0020）。
- **统一增量 SDK 契约:** 冻结 `edgeos:app@1.0.0`（`sdk/wit/app.v1.wit`）保持既有 WASM 应用与 v1 一致性向量兼容；以 `edgeos:app@2.0.0`（`sdk/wit/app.v2.wit`）作为统一增量超集，覆盖计算、南向设备驱动、北向连接、告警/历史/计费、MCP 工具与声明式 UI 等扩展应用；清单以 `abi` 1|2 与 `execution_profile: "wasm"|"native"` 区分。
- **最小权限与核心安全门控:** 所有敏感能力（`device_io`、`command.handle`、`command.submit`、`stream.read`、`egress`、`secrets.read`、`alarms.emit`、`history.read`、`schedule.cron`、`ui.pages`、`mcp.tools`、`actions`）默认拒绝，须清单声明并经注册表 `app_grant` 授权；`command_write`/`command_submit` 必须先通过 `iems` 消防/SOC/rating/影子门控或 `dcu` ACL 等核心安全管线。注册表、`app_points` 与 `app_grant(app_id, capability, scope)` 同处一个 `BEGIN IMMEDIATE` SQLite 事务；热路径 IPC 读/发校验内存 `grant_generation` 缓存，零同步查库。v1 明确不支持跨应用点位订阅。
- **三层隔离存储与单源生成:** 扩展应用数据分为宿主 KV（`app_kv`）、私有 `data_dir`（`MS_NOEXEC|MS_NOSUID|MS_NODEV` 绑定挂载并按 `limits.storage_kb` 核算配额）与只读 `.eapp` 包；升级只替换只读包并保留 `data_dir`/`app_kv`。`sdk/c/edge_app_sdk.h` 由 `sdk/wit/app.v1.wit` 单源生成，CI 对比生成字节流拦截手工篡改；v2 绑定由 `tools/gen_sdk.py` 从 `sdk/wit/app.v2.wit` 增量生成并纳入 CI 校验。

### 3.4 具身机器人数据面与实时契约 (Profile B · 独立立项，目标态)

- **`components/zc_bus`:** 升级既有 `memfd` 无锁环与 `CycloneDDS` 为 64B `zc_frame_desc_t` 描述符 + `DMA-BUF`/`memfd` 预分配缓冲池，跨进程严禁传裸 `void *` 指针，支持 Latest-Wins 防慢推理反压实时核。（目标态）
- **`domain/robotics_wbc`:** 纯 C11 动力学与力矩/位置/速度安全包络 + Fail-Safe 状态机 (`TRACKING -> VLA_TIMEOUT_DECEL -> DAMPING_SAFE -> BRAKE_LOCKED`)。
- **隔离安全岛:** 独立安全 MCU 掌管双通道 STO 硬线急停 (<5 ms)，与 Linux/GPU 物理隔离。

---

## 4. 终态完成定义 (Definition of Done)

仓库到达终态，必须同时满足以下七条可证伪判据:

1. **单产品独立构建与测试:** `-DEDGEC_PRODUCT=<p>` 对每个活跃产品仅构建该产品最小闭包并跑通其单元测试；`nm` 符号门禁证明零跨域死符号，Release 二进制全部通过 PIE/RELRO/Fortify 加固检查。
2. **七堵墙 G1 门禁全绿:** CMake `PRIVATE` 依赖隔离、`foundation/` 零 `uv`/`zlog`/业务端口、`public-structs` 不透明、`mutable-globals` 零白名单（目标态；当前 3 条 allowlist，见 §1）、`caller-alloc` 禁私自 `malloc/open/socket/thread`（目标态；当前 `heap_calls=131` 基线见 `ci/baseline/resource_discipline.txt`）、`port-bindings` 组合根唯一绑定全部自动拦截并过正反自测。
3. **验证金字塔诚实闭环:** 100% 第一方 `.c`（含 `foundation/`）开启覆盖率插桩并汇报产品可达覆盖率；原生 Linux CI 跑满 ASan/UBSan/TSan + 60s LibFuzzer；`formal --strict` (CBMC + TLA+ + 负例) 在 PR 与 `main` 同等强制；变异守卫覆盖安全 #618、控制回执与 ACL 拒绝。
4. **产品验收 clean:** DCU、IEMS-R1、FTU/DTU 与应用平台 (IEMS + DCU) 各自通过 `test-platform` 验收矩阵（合成运行仅标 `Tested (synthetic)`，真机 + SHA256 方可标 `Verified`）；Playwright E2E 直连真实 `edge-webd` 与产品进程通过。
5. **运维与供应链安全:** 零未吊销私钥入库，零未溯源预编译二进制，发布签名走外部 KMS，SBOM 与 A/B + `.eapp` 升级回滚包齐全，非 root `systemd` 单元通过安全校验。
6. **单源文档与自动看板:** `ENDSTATE.md` 零仓外路径、零手工快照数字；`docs/adr/` 编号清晰且有索引；CI 自动产出 `status.json` 看板；`check_doc_references.py` 覆盖核心文档且用符号校验替代行号哈希。二次开发与向后兼容规范见 [docs/architecture/SECONDARY-DEV.md](docs/architecture/SECONDARY-DEV.md)。
7. **已锁定决策无活冲突:** §5 已锁定决策与仓库代码、ADR、领域计划完全对齐，旧稿全部标 `Superseded`。

---

## 5. 已锁定顶层架构裁决 (2026-12-03)

| ID | 裁决内容 |
|---|---|
| **A1** | 两套运行时家族共享纯净底座: 工业 Profile A (DCU / IEMS / 参数化共核 FTU-DTU + RT 保护协处理器，FTU 豁免应用平台) 与具身机器人 Profile B (独立立项，1-20kHz RT + 零拷贝 DMA-BUF/DDS + 安全岛 STO + ROS 2 桥，零 Go/WAMR/SQLite)。SmartBox 永久移除。 |
| **A2** | 取消六阶段 DataHub 双写；一次受控解冻 `edge_core` 拆分为纯进程内 64B `point_store` (删 `idx=tag_id` 与 Go SHM) + 独立 `stream_ring` (编译期类型隔离 `local_batch_t`)；删除 `datahub_mqtt`/`router`/`contract_registry`。（目标态） |
| **A3** | `<uv.h>` 合法落位修正为: `foundation/`、全部公共头与纯 `domain/` 零 `<uv.h>` 零 `zlog`；`infra/` (原 `adapters/`) 私有 `.c` 合法允许 `<uv.h>`；禁止 `components/` 对 `libuv` 使用 `PUBLIC` 链接；不把 libuv 塞进组合根。（现状：`components/` 34 个文件——26 `.c` + 8 `.h`——私有包含 `<uv.h>`；`domain/`/`foundation/` 为 0；PUBLIC 链接仍禁。） |
| **A4** | 废除 C 网络 HTTP 与全部遗留 Go 网关，统一为“C 本地 UDS RPC + 单一非 root Go `edge-webd`”；产品主进程降权非 root 运行，`edgeos-launcher` 改为极小受限独立辅助服务。 |
| **A5** | 批准 `ADR-0018`（规格是唯一期望值权威，v3 只补未规定细节，有意偏离记入 `V3-DIVERGENCES.md`）；IEMS 拆分为 `IEMS-R1`（标准站型 v3 切换，与应用平台及长尾模板解绑）与 `IEMS-R2`。 |
| **A6** | 统一六层目录 `products/`、`targets/`、`components/`、`domain/`、`infra/`、`foundation/`；业务端口归还消费者 `include/`；全量诚实插桩覆盖率（含 `foundation/`）；用符号检查取代行号 SHA256 哈希；`ENDSTATE.md` 静态自包含，指标交由 CI 生成 `status.json`。 |
| **A7** | 应用平台采用每应用一独立 `app-host` 进程 (真 OS 隔离)，v1 明确禁止跨应用点位订阅；IEC 61850 采用商用栈许可 (`DEC-15`) 不自研；HIL/EMC/型式试验作为发布证据不进 CI。 |

---

## 6. 非目标 (Non-Goals)

- 不保留 SmartBox、医疗康复 (`edge_health`/`rehab_companion`)、航天/医疗测试驱动 (`CCSDS`/`HL7 FHIR`)、演示目标 (`nexus_lab`) 或独立无生产者 `edge_mcp_server`。
- 不恢复全局契约编译器或全局数字 `TagID`。
- 不在单线程 Linux `libuv` 监督环内强行实现 IEC 61850 GOOSE、4 kHz SV、1 ms 硬件 SOE 或 1 kHz 机器人全身动力学运控。
- 不在普通开源 Linux + libuv + SQLite + Go + WAMR 运行时上宣称车规前装 ISO 26262 ASIL 合规（车外超充/换电站属工业 IEMS 主场；车内前装需独立车规工具链与认证 OS）。
- 不允许合成测试输入标记 `Verified`；真实输入缺失时保持 `BLOCKED` 或 `Tested (synthetic)`。
- west 多仓拆分不在本终态范围内。

---

## 7. 变更控制

1. 任何范围、架构铁律或完成判据变更，必须先经分支修改本文件并合入 `main`，再同步受影响 ADR 与执行计划。
2. 动态进度、覆盖率、测试计数与债务余量不写回本文件，统一以 CI 产出的 `status.json` 与 `docs/evidence/` 为准。
3. 严禁直接提交 `main`；所有变更走分支、独立验收与合并后全套守卫复跑。
