# EdgeC 终态（ENDSTATE）

- 版本：v1.0（2026-12-02），范围已锁定；遗留决策见 §7。
- 基线：2026-12-02 合入本文前的本地 `main@9302c588`（tree 5877）；下列数字是当时快照。
- 最近全量证据：2026-12-02T02:50Z 窗口，head `9302c588`：ctest/ASAN/UBSAN 445/445、mutation 65/65、arch rc=0、e2e/strict formal/SBOM/Go/coverage/acceptance 全绿；TSAN 仅 WSL 环境限制（48 条 mapping、0 race），auditor VERIFIED。
- 文档地位：本文件是**终态范围、裁决、验收判据、当前距离**的唯一真理，与 `AGENTS.md` 同级必读。`AGENTS.md` 承载协作规则；`docs/architecture/` 描述结构与实现；两者不重复终态内容。`09-architecture-refactor-proposal.md`、DCU 生产计划、IEMS 迁移计划、distribution-terminal 草案、IEMS 执行路线、TASK-POOL 都是执行计划/领域输入/证据，冲突时一律以本文件为准；冲突需按 §11 回写 repo 文档。实现证据仍以 `docs/evidence/`、`.audit/`、test-platform 报告为准。
- 执行路线：IEMS 见工作区 `/home/power/worktrees/migration/IEMS-V3-MIGRATION-ROUTE-2026-12-02.md`，只细化执行、不另立终态。

## 0. 执行摘要

EdgeC 的终态是四个独立产品（DCU、IEMS、FTU、DTU）在同一可复用组件/端口架构上完成产品化，而不是继续扩展现有两个组合根：

- DCU：DL/T 698.45 从站全类全 OI 真实闭环 + 采集/控制/事件/上报/安全 + P6 发布证据。
- IEMS：v3 全上下文迁移，G0–G5 整机切换与回滚，test-platform 对 v3 做迁移前后一致性对比。
- FTU/DTU：独立 `cmd/ftu`/`cmd/dtu`，完整四遥/SOE/104/定值/SBO/录波/故障/FA/重合闸；IEC 61850 MMS+GOOSE 进核心，SV 可选；硬件/EMC 证据。
- 应用平台：四产品 app host，产品静态剖面 + ACL resolver + app-manager 注册表 + ABI/RPC；小遥测走产品 point store，DataHub 只传波形/录波/大对象。
- 架构：一产品一组合根、foundation 纯、端口/适配器、一个点模型、一条控制路径、一个 API/端口契约、`<uv.h>` 边界可执行；test-platform 是唯一验收入口；硬件/HIL 与外部型式试验算发布证据。
- west 多仓延后，不进入本次终态；组件仍按 module/component.meta 管理。

**距离判断**：完整终态约完成 **1/5–1/4**。工程护栏（445 测试、65 mutation、formal 子集、6h 窗口）强；产品闭环、四产品壳、FTU/DTU 完整产品化、DataHub→产品 store 迁移、v3 对照、硬件证据是主要缺口。IEMS 的执行路线见 `IEMS-V3-MIGRATION-ROUTE-2026-12-02.md`（G0–G5 + 真实双跑/覆盖率/回滚门）。

## 1. 术语与范围

| 术语 | 定义 |
|---|---|
| 四产品 | DCU、IEMS、FTU、DTU 四个独立产品壳/发布物；SmartBox 移出终态。FTU/DTU 不共用 `cmd/dist_terminal` 壳。 |
| L0–L5 | 事实源/架构/产品线/迁移/应用平台/产品集合六层验收；见 §2。 |
| 产品 point store | 每产品自有的最新值表：handle、type、value、quality、source_ts、server_ts、seq、owner、stale；小遥测唯一真相，不是全局 DataHub。 |
| ACL resolver | 产品 ACL 内的共享 C 库：把 `product.<product>.<name>` / `app.<id>.<point>` 解析为原生 handle，校验类型/单位/版本/授权；产品进程是最终强制点。 |
| app-manager | 产品进程内模块：注册表唯一写者，负责安装/批准/启停/升级/回滚/grant/slot/snapshot/generation。 |
| DataHub | 终态只做 bulk：ring、DDS/MQTT、进程内 REF/BATCH、显式 publish；不拥有名字/授权/最新值。 |
| test-platform | `/home/edge/test-platform`，产品无关验收平台；pin `acceptance/testplatform.sha`，四档结论；终态唯一验收入口。 |
| HIL/型式试验 | 硬件在环/台架证据 + 外部实验室 EMC/宽温/振动/IP/介电/功耗报告；不是 CI。 |
| spec | 五栏：业务规则/不变量/可观测输出/验收判据/非目标；issue 与任务池强制字段。 |

## 2. 终态分层与判据

| 层 | 终态 | 单一判据 | 当前（9302c588） |
|---|---|---|---|
| L0 事实源 | 文档/计数/ADR/产品决策单一真相；旧稿标 Superseded | 09 §10.2/§10.5/§10.6 + D-26/28/37/38/39/40 | 阶段 0 文档侧未达成：三套测试计数、ADR 缺 0006/两个 0011、CONTEXT/CONTEXT-MAP/02/ROADMAP 旧模型、00 基线过期 |
| L1 架构 | 一产品一组合根；main.c≤150；组合根预算 3681/73 只降不升；三套 map_fn 消失；无 `idx=tag_id`；698 计数单源；raw_io 退出控制；一个 envelope；REST 认证；`<uv.h>` 边界可执行 | 09 §2/§4/§6/§10；ARCH-UV-01 | 阶段 0 代码侧部分；阶段 1 部分；阶段 2/3 未达成；阶段 4 决策已定但实现未做；阶段 5/6 部分；实测预算 3688/75（高于 09 基线） |
| L2a DCU | 26 类、514 OI 目录、155 对象行、150 ACL、11 Class8 参数；GET/SET/ACTION/Record/Report 五路径；S1–S18；§7.7 12 条；P6 报告；P99/24h soak/安全 | DCU 计划 §7.7/§8 | P6 未开始；S1/S5/S10/S13/S14/S15/S18 与 Report 执行面缺；继电器/DO、10 类 producer、24h soak、安全套件缺 |
| L2b FTU/DTU | 独立壳；四遥/SOE/104/定值/SBO/录波/故障/FA/重合闸；IEC 61850 MMS+GOOSE（SV 可选）；就地 FA；硬件/EMC | distribution-terminal + terminal-common-components + 本文件 | 0–5%：`cmd/ftu`/`cmd/dtu` 与 edge_event/fault/fa/capture/pq/acq/control/paramset/time 均不存在；无 61850/GOOSE；无台架/型式试验 |
| L3 IEMS | 全 v3 上下文；424 点名映射；G0–G5；整机切换不启动 v3；回滚演练 | IEMS 迁移计划 §1/§6 | G0 受阻（模板/台架/424）；G1–G5 未验证；W1 A1/C1/D2 已合；104 单客户端/无对时，OPC UA 缺 |
| L4 应用平台 | 四产品 app host；34 条 P0；注册表事务/Grant/ABI/沙箱/升级回滚；产品 point store + ACL resolver；HTTP 管理面收口 | app-platform 05/10/11/12；ADR-0012 | 仅 IEMS 部分接通；DCU/FTU/DTU 无 app host；值仍走 DataHub shadow；无产品剖面/resolver；app 点不可订阅；grant generation 缺 |
| L5 产品集合 | DCU+IEMS+FTU+DTU 四独立壳；SmartBox 移出 | operator 2026-12-02 | 已锁定；壳与发布物未建 |

**一句话**：L0 单一事实源 → L1 架构收尾 → L2a/L2b/L3 三产品线可发布 → L4 四产品应用平台 P0 → L5 四产品范围固定。每层用“命令 + 产物 + 独立 verifier”结账。

## 3. 四产品终态与验收矩阵

### 3.1 DCU

- 对象/ACL：26 类全部有真实 GET/SET/ACTION/Record/Report 路径；当前对象表 155 行、ACL 150、Class8 11；目录 26 类/514 OI（513 为旧计划口径，DEC-08 冻结）。
- 五路径：GET（单/NormalList/Record）、SET、ACTION、Record、REPORT（含 SnF）；Report 执行面当前缺（ADR-0017）。
- 控制：129/130/131 选择-执行、真实继电器 OAD→表/DO、响应校验、fail-closed；当前 `dcu_relay_map_t` 为空，S5/S14 DAR 诚实但不闭环。
- 生产来源：Class 5/11/12/17/18/19/21/23/25/26 每类真实 producer 或产品书面接受 DAR 5；Class 14/15/16/2 已有 sink。
- 验收：S1–S18 全绿；§7.7 **12 条**（D6-10 写“11 条”是笔误）逐条命令+结果；P6 `docs/evidence/DCU-P6/summary.md`；4096 表 P99；24h soak；未授权/重放/MAC/闭锁安全套件。
- 当前准确差距：S1/S5/S10/S13/S14/S15/S18 与 Report 执行面缺；S2/S3/S4/S6/S7/S8/S9/S11/S12/S16/S17 有或部分；P6/DCU-D6-03/05/06/10 目录不存在。

### 3.2 IEMS

- 完成谓词：每个 v3 限界上下文在 EdgeC 有实现；**规格是期望值权威，v3 轨迹只补规格未规定的细节**；录制轨迹点位/告警/命令一致；全矩阵与守卫通过；每能力 old/shadow/new 覆盖率 100%、shadow 差异 0、控制命令单执行；目标台架整机切换不启动 v3、回滚演练通过。
- G0：P0-01..06 全验证；当前受阻于 7 模板/north map/nodemap/424 点名/台架。执行细化为 `IEMS-G0-INPUTS`（INPUTS.md + 424 点名豁免）与 `IEMS-G0-TRACE`（trace v2：input/expected 分离 + 两跑噪声 + 只增不减）。
- G1–G5：地基、试点对拍、设备与北向、业务与平台、整机切换；当前待验证。W1（A1/C1/D2）已合，但 424 映射、BESS/微网/策略、104 多客户端/对时、OPC UA、告警 runtime 未闭环。G1 门加入 `IEMS-G2-ORACLE`（真实 v3 双跑 + 5 个种错 target 全红）与 `DEC-18`（规格权威 ADR）；G2 加入 `IEMS-G2-TRAPS`/`IEMS-G2-DRIFT`；G5 加入 `IEMS-G5-SWITCH`（覆盖率/审计/回滚）。
- 验收：test-platform `acceptance/iems`（16 任务/28 case）+ v3 对照（见 §5）；G0–G5 台账；整机切换 runbook。执行路线：`/home/power/worktrees/migration/IEMS-V3-MIGRATION-ROUTE-2026-12-02.md`。

### 3.3 FTU / DTU（完整产品化）

- 独立壳：`cmd/ftu`、`cmd/dtu`；共享 `TERM-DOMAIN`、edge_acq/event/time/control/capture/pq/fault/fa/aux/paramset、iec104_transport。
- 能力：四遥、SOE、104 多客户端/对时/SBO、定值区/成组切换/审计、录波（故障前后窗口）、故障检测、FA（集中执行端+就地）、重合闸、宽温/EMC/硬件 IO。
- IEC 61850：MMS 核心（报告/控制/定值）、GOOSE 核心（联闭锁/跳闸、T0/T1、VLAN/优先级）；SV 可选变体（IEEE1588/合并单元）；商用栈或 libiec61850 商用许可 + 电科院/KEMA 一致性认证；厂商类型只在 adapters。
- 证据：领域单测、模拟主站/模拟 IED、HIL/台架、24h/72h、故障注入、掉电、EMC/环境型式试验报告。
- 当前：`cmd/ftu`/`cmd/dtu`、TERM-*、61850、FA、录波、HW/EMC 全部缺，约 0–5%。

### 3.4 应用平台（四产品）

- P0 34 条：核心 11–13（真实掉电/grant 事务）、17–20（ABI/import/资源/收敛）、27（逐字节隔离）；完整清单见 `05-p0-vertical-slice.md`，本文件以“每产品逐条通过”为判据。
- 架构：产品静态剖面（`product@major`）+ ACL resolver；app-manager 注册表（名字/类型/单位/contractVersion/staleAfter/owner/slot）；app-host ABI；grant/revocation/generation；应用点只按 `(app_id, point_name, contract_version)` 建历史，不按 slot。
- 小遥测：产品 point store 为真相；app-host 经现有 socketpair RPC；北向/UI/策略/MCP/Go 迁到产品 store；DataHub 只 bulk。
- 当前：仅 IEMS 有 app-manager/app-host 部分链路；DCU/FTU/DTU 无；无 `product_profile_t`/`product.` resolver；app 点不可订阅；`grant_generation` 只有文档；grant 表主键与设计不一致；secret 加密未实现。

## 4. 平台架构终态

### 4.1 组合与端口

- 一产品一组合根：`cmd/<product>/main.c` ≤150；组合根只装配；`product_assembly` 显式；`component_scorecard.py` 的 `composition_root_lines`/`getenv_calls` 只降不升（当前 3688/75，09 基线 3681/73）。
- foundation 纯：不链接 zlog/libuv/数据库；端口头在 `foundation/include/`，实现全部在 adapters；opaque pointer、调用方分配、资源统一注入。
- 一个点模型：产品静态剖面 + ACL resolver；三套 map_fn 消失或只剩薄适配器；删除 `idx=tag_id` 静默回退；app 4096 槽只是产品 store 键区。
- 一条控制路径：`raw_io` 退出控制；控制走 `CMD_ACTION_CONTROL` + 驱动校验 + ACL；失败 fail-closed。
- 一个 API/端口契约：一个错误 envelope；设备 REST 有身份/授权/CSRF/TLS 或明确实验面；OpenAPI 与实现一致；管理面单入口（UDS 权威 + edge-web 会话/代理）；旧全局 Contract Compiler/TagID 不回归。

### 4.2 DataHub 边界与迁移

- 终态 DataHub：SHM ring、DDS/MQTT bulk、进程内 REF/BATCH、显式 publish；不做名字/授权/最新值/跨进程 BATCH 指针。
- 产品 point store：每产品最新值真相；app-host 经 RPC；北向/UI/策略/MCP/Go 逐步迁入；双时间戳（source_ts/server_ts）、quality/stale、owner/generation。
- 迁移顺序：P0 store+dual-write → P1 只读观察面（REST/UI/CLI/MCP/事件监控）→ P2 北向/策略 → P3 app-host → P4 写路径收敛 → P5 删 shadow。
- 风险：Go/UI mmap 零拷贝、双时间戳、app 点历史按名字、授权旁路（Go batch set/SmartBox gateway 直写 shadow）、DCU capacity 32768 < 135168、BATCH/REF 未拒绝、MQTT 从不 connect。
- 必须先提交 ADR-0012 修订，废止“应用点值由 DataHub slot 承载”；同步 10/05/APP_PLATFORM/11。

### 4.3 `<uv.h>` 合法落位（ARCH-UV-01）

- `foundation/include`：零 `<uv.h>`、零 uv 类型。
- `modules/*/include`、`adapters/*/include`、`sdk`：只允许前置声明 + 指针（`typedef struct uv_loop_s uv_loop_t;`），不得内嵌 uv 结构体。
- `<uv.h>` 只允许在 `src/*.c`、`src/*_priv.h`、`adapters/*/src`、`cmd/*` 私有实现；`foundation` 纯库不链接 libuv/zlog。
- 当前违例：`net_buf.h`、`datahub.h`、`edge_os_port.h`、`north_result_queue.h`、`northbound_mgr.h` 内嵌 uv；`edge_netbuf -> libuv`、`edge_log -> zlog`；产品私有头 DCU 9/IEMS 10/SmartBox 4 直接 include。
- 守卫：`check_public_uv_boundary.py` 扫描公共头 + 正反夹具 + selftest；`check_component_boundary.py` 加 uv 禁止头；`nm` 断言 foundation 无 `uv_*` 未定义符号。

### 4.4 安全与数据面

- #618 P0：WAMR 签名长度/字符串校验；REST 拒连栈 UAR + Release 池边界；DLMS 真 IV/IC 抗重放；ESAM SW1/SW2；License 无默认 ENT；沙箱递归只读/0600；Go 网关 AuthN/常量时间。
- 数据面：SQLite 单写者、任意 SQL 不进主连接；WAL/seqlock/ring 正确；GC/保留期；MQTT connect/reconnect；路由显式；BATCH/REF 入口拒绝；无全局可写状态。
- 当前：P0-3、P0-2 销毁 UAF 已修；P0-1/P0-2 剩余/P0-4/P0-5 开；D-11..D-15、D-31/D-32 开。

## 5. 验证与证据终态

### 5.1 test-platform

- 唯一入口：四产品、WebUI、v3 对照、HIL/台架；`acceptance/run.sh` 按产品发现任务；pin `acceptance/testplatform.sha`；平台可修改，修改后更新 pin。
- 平台扩展：设备/传输工厂、entry points、pytest `@case`、四档 gate（clean/failed/invalid/incomplete）；当前 gate 已实现；缺 app-platform 验收任务、FTU/DTU 任务、v3 对照、HIL。
- DCU/IEMS 当前 acceptance：DCU 2 task/38 用例；IEMS 16 task/28 case；FTU/DTU 0；app-platform 0；WebUI 只证 mock。

### 5.2 iems-v3 对照

- edgec-digger 已在 `/home/power/worktrees/iems-v3-x64`（tip `deb9d33`）完成 x86_64 移植并用 test-platform 跑通协议矩阵：`p0_04a_iems_v3_x64` **23 passed**（verifier 独立复跑 `batch9-verify` 同样 23 passed，650s）、verdict clean；5 个 Modbus 从站 + DLT645 读 + IEC104 + OPC UA 读写订阅历史聚合方法 + MQTT binaryFlow 工程值/mTLS + YDT/CAN test transport + 故障注入；`coverage.json` 为 **28 PASS(synthetic)/2 BLOCKED/0 Verified**，BLOCKED 为 `real_inputs` 与 `edgec_dido_alarm_parity`；完整 EdgeC `cmd/iems` 产品静态 30/30 + PV 9/9 + FC06 写回读对拍；OPC UA aggregates/bounds、MQTT mTLS、1h soak PASS；24h soak 在 **12.63h（759 采样，全部 ok）时按 operator 要求停止，24h 未完成**。
- 四条件更新：1 运行体 **部分满足**（x64 可跑，非现场基线）；2 适配器 **协议矩阵已跑通**（合成夹具；YDT/CAN 是 test-only transport）；3 单轨迹 53/53 回放 + 完整 EdgeC 产品静态/PV/命令对拍，**DIDO/告警映射仍缺**（EdgeC 点表编译在 `iems_driver_adapter.c`，告警评估器无产品调用者）；4 硬件 **部分**（仅软件级故障注入）。
- 两个 BLOCKED：`real_inputs`（7 模板/3 north map/nodemap/EMS/VLC/alarm/日历缺失）与 `edgec_dido_alarm_parity`（EdgeC 产品缺 DIDO 点表扩展/告警 raise 接线）；因此 0 项 Verified。下一步：EdgeC DIDO/告警产品任务、真实输入/台架、真实 YDT UART/SocketCAN、field PKI、24h soak 重跑；迁移侧按路线 G0→G1 推进。依赖与 EdgeC parity 构建放 `/home/power/worktrees/iems-v3-deps`、`/home/power/worktrees/edgec-iems-build`，不再放 `/tmp`。

### 5.3 CI/形式化/质量

- 矩阵：Release/COVERAGE/ASAN/TSAN/UBSAN/Go/WebUI/acceptance；main 上 formal 非 strict（PR strict）；trimmed/arm64 不跑测试。
- 形式化：CBMC dcu 20 条、iems 4 条；TLA+ 仅 Arbiter；无 app platform/registry/authz/DataHub 模型。
- 动态：fuzz 3 个 harness 仅 seed、未进 CI；mutation 65 条；coverage floor 380/380（实际 445）；guard selftest 169 条目（08 仍写 137）。
- 证据：`docs/evidence/<ID>/` 无统一 schema/validator；部分只有 summary；app platform P0 证据未齐；6h 窗口是操作约定，非 CI 强制。

## 6. 当前距离（判断，不是工期）

| 维度 | 当前 | 主要缺口 |
|---|---|---|
| 产品面 | ~15–20% | DCU 结构 70/功能 50/证据 10；IEMS ~20%；FTU/DTU 0–5%；应用平台 5–10% |
| 数据/点位 | ~15% | DataHub 仍是中心；产品 store/ACL resolver 未建；shadow 消费者未迁 |
| 架构 L1 | ~25% | 点模型/组合根/API/foundation/uv/控制路径未收；预算 3688/75 |
| 安全 #618 | ~25% | P0-3/P0-2 UAF 已修；其余 P0 开 |
| test-platform/v3 | ~15–20% | v3 x64 可跑但合成；无对照/真实轨迹；四产品/HIL/型式试验缺 |
| 文档/治理 | ~20% | 计数/ADR/池/分支池/计划状态漂移 |

**综合约 1/5–1/4。** 最大硬阻塞：FTU/DTU 完整产品化（61850/FA/硬件/EMC）、DataHub→产品 store 全消费者迁移、四产品 app host、v3 真实输入与对照、台架。

## 7. 决策日志

### 已锁定（2026-12-02）

1. 四产品独立壳：DCU/IEMS/FTU/DTU；`cmd/dist_terminal` 草案作废。
2. FTU/DTU 完整产品化：MMS+GOOSE 进核心，SV 可选；就地 FA/重合闸/录波/定值/硬件 IO 进。
3. 硬件/EMC：功能/HIL/掉电/通信异常走 test-platform+台架；EMC/环境/型式试验用外部实验室报告。
4. DataHub 只传大数据；小遥测走产品 point store；应用平台静态剖面+ACL resolver+注册表+ABI/RPC；删除 `idx=tag_id`。
5. test-platform 唯一验收入口，允许修改，改后更新 pin。
6. west 延后，不拆仓；组件仍用 module/component.meta。
7. `<uv.h>` 边界按 §4.3；ARCH-UV-01 落实守卫。
8. issue 必须含五栏 spec + spec 路径；spec 未补全不得 READY。

### 未决（需 operator/架构）

| ID | 问题 | 推荐 |
|---|---|---|
| DEC-03 | REST 生产管理面 | OpenAPI 降 mock 契约，设备 REST 标实验面；要生产管理面单独立项 |
| DEC-04 | OI 8000 遥控 | 保持 fail-closed，排除 P6，直到继电器/DO/ACL 齐备 |
| DEC-05 | IEMS G0 输入 | 2026-12-04 截止；拿不到书面豁免样例，424 映射转 P1-02c |
| DEC-06 | H3 BESS/SOC | 先只读聚合，SOC 等现场 BMS 语义 |
| DEC-07 | AUDIT-28 | 固定窗口+计数封顶+丢最旧；写 ADR+红测试 |
| DEC-08 | 513/514 OI | 以目录 514 为唯一口径；计划/文档统一改 514 |
| DEC-09 | License/PEM | 删除默认 ENT-EVAL-KEY；PEM 按 D-49 风险接受并标期限 |
| DEC-13 | app-host 进程模型 | 采用当前“每应用一 app-host”（隔离强），更新 11 号文档；若要多实例再立 ADR |
| DEC-14 | app 点订阅 | v1 允许他人 app 点只读订阅（tags.read），或明确不支持；二选一同步 03/06/ABI |
| DEC-15 | IEC 61850 栈/认证 | 商用栈或 libiec61850 商用许可；MMS+GOOSE；电科院/KEMA 认证；不自研 |
| DEC-16 | FTU/DTU 型式试验清单 | 由产品认证负责人给检测项；EMC/宽温/振动/IP/介电/功耗 |
| DEC-17 | test-platform v3 MQTT | 先走 Modbus TCP；是否放开 `access: mqtt` 按 v3 北向范围定 |
| DEC-18 | 规格 vs v3 行为权威 | 规格是期望值唯一权威；v3 只补规格未规定的细节；有意偏离进 `V3-DIVERGENCES.md`；新增 ADR 0018 |

## 8. 依赖与外部输入

- IEMS：7 模板、north map、nodemap、EMS device master/VLC、告警 def、424 点名、台架、真实 v3 轨迹/设备。
- DCU：继电器 OAD→表/DO 映射、真实 DO、B1/B3 点表、实机台架、ESAM 硬件/密钥、24h soak 环境。
- FTU/DTU：一次设备/开关参数、定值清单、FA 模式裁决、61850 CID/SCD、商用栈许可、认证实验室、EMC 检测项、硬件选型/台架。
- 平台：Go/UI 迁移目标、跨进程性能预算、DataHub 消费者清单确认。
- 治理：GitHub 认证（issue/projects）、ADR 回写、文档计数统一。

## 9. 已知冲突/风险

1. DCU 计划 §12 “已合并/验收绿”与 `acceptance/dcu/evidence` 仅两次运行、P6 目录缺失之间存在证据落差；以任务池 PROPOSED 行为准。
2. DCU 513/514、79 行冲突、§7.7 12 条 vs D6-10 11 条未统一。
3. ADR-0012 仍写应用点值走 DataHub slot；与 DataHub 弱化冲突，必须修订。
4. app-host 进程模型、grant 表主键、app 点订阅、secret 加密四处设计/代码冲突。
5. test-platform 只读 vs 允许修改：operator 已授权修改；需更新 repo 文档并管理 pin。
6. 产品 point store 迁移牵动北向/UI/策略/MCP/Go；只改 app-platform 会打断消费面。
7. 四产品/FTU/DTU 与 DCU/IEMS 争同一批写者；任务池按 W0–W2 串行。
8. TSAN 在 WSL 不可用；只认 CI。
9. `.audit` 仅 2 个文件受跟踪；DCU 审计池只在分支；任务池/00/计划需对账。
10. v3 行为与规格冲突：纯 parity 会把 v3 缺陷固化成合同；DEC-18 未决前，G2 只能把 v3 当“未规定细节的基线”，不得当唯一 oracle。

## 10. 任务池与 issue

- `/home/power/worktrees/migration/TASK-POOL.tsv`：157 行（141 未完成），含 FTU/DTU 产品族、ARCH-UV-01、IEMS-V3-X64-ACC、G0-INPUTS/G0-TRACE/G2-ORACLE/DEC-18/G2-DRIFT/G2-TRAPS/G5-SWITCH、spec 列。
- `TASK-POOL.md`：字段/状态机/更新规则；spec 未补全不得 READY。
- `issues-drafts.json`：141 个 issue 草稿，五栏 spec + spec 路径 + marker；Epic 建议：W0、W1-DCU、W1-IEMS、W1-FTU/DTU、W2、test-platform/v3。
- Projects 是视图，issue 是工作项；PR 用 `Fixes #...` 关闭；项目字段 ID/Wave/Owner/Priority/State/Parent/Depends/Acceptance/Evidence。
- GitHub 认证未提供，暂不创建。

## 11. 变更控制

1. 本文件是终态/裁决/距离的唯一真相；领域计划只能补充，不得另立终态。
2. 任何范围/验收判据变更：先改本文件 → 更新 TASK-POOL → 同步 repo 文档（09/00/DCU 计划/IEMS 计划/ADR）→ 再派工。
3. 每 6h 窗口/每次合并后：更新距离表与证据链接；任务池对账守卫 `check_task_pool.py --check` 必须绿。
4. 未决决策由 operator 记录到 DEC 行；决定后标 DONE 并回写受影响文档。
5. 本文件随仓库维护；变更走分支+merge，不直接提交 main。

## Appendix A. 当前指标

- 测试/门禁：ctest 445；mutation 65；guard selftest 169 条目；formal dcu 20/iems 4；coverage floor ALL 74.5、cmd/dcu 86.8；CI matrix 含 ASAN/TSAN/UBSAN/coverage/Go/WebUI/acceptance。
- 组合根：composition_root_lines 3688、getenv_calls 75（09 基线 3681/73）。
- DCU：对象表 155、ACL 150、Class8 11、目录 514 OI；证据目录 161。
- IEMS：acceptance 16 task/28 case；W1 A1/C1/D2 已合；G0 受阻。
- FTU/DTU：0 产品壳/0 TERM 组件/0 acceptance。
- 应用平台：IEMS 唯一接通；34 条 P0 无完整套件；app 点不可订阅；无 grant_generation。
- v3：x64 tip deb9d33，ems_core 可跑；test-platform `p0-04A` 23 passed（独立复验 batch9-verify 23 passed）、coverage 28 PASS(synthetic)/2 BLOCKED/0 Verified；5 Modbus + DLT645 读 + IEC104 + OPC UA 读写订阅历史聚合方法 + MQTT binaryFlow/mTLS + YDT/CAN test transport + 故障注入；完整 EdgeC 产品静态 30/30 + PV 9/9 + FC06；1h soak PASS，24h 在 12.63h/759 采样时按 operator 停止未完成；BLOCKED=real_inputs/edgec_dido_alarm_parity。

## Appendix B. 权威来源

**仓库内（随 main 维护，可被 agent 直接引用）**

- 终态/裁决：本文件 `ENDSTATE.md`。
- 架构历史：`docs/architecture/09-architecture-refactor-proposal.md`、`docs/architecture/00-debt-register.md`、`docs/architecture/08-quality-and-gates.md`。
- DCU：`docs/plans/2026-11-21-dcu-698-production-plan.md`、`docs/design/DCU_698_*`、`docs/evidence/DCU-*`。
- FTU/DTU：`docs/plans/2026-11-21-distribution-terminal-plan.md`、`docs/plans/2026-11-21-terminal-common-components-plan.md`。
- 应用平台：`docs/design/app-platform/*`、`docs/adr/0012-app-platform-host-model.md`。
- 验证：`acceptance/`、`tools/migration/parity/`、`docs/design/trace-format.md`。

**工作区/外部（不入仓库；只作执行输入/证据，不构成第二真理）**

- IEMS 历史计划：`/home/edge/IEMS-V3-MIGRATION-PLAN.md`；执行路线：`/home/power/worktrees/migration/IEMS-V3-MIGRATION-ROUTE-2026-12-02.md`；迁移工作区：`/home/power/worktrees/migration/iems-*`。
- 迁移方法参考：`/home/power/worktrees/migration/rust-anything-migration-practices-2026-12-02.md`。
- 任务池/issue 草稿：`/home/power/worktrees/migration/TASK-POOL.*`、`issues-drafts.json`（易变工作项，不入 main）。
- test-platform：`/home/edge/test-platform`（独立仓库，按 pin 引用，不复制进本仓库）。
- iems-v3 源码/运行体：`/home/edge/iems_v3`、`/home/power/worktrees/iems-v3-x64`。

外部文件需要长期留存的结论，必须回写到本文件或上列仓库内文档；否则只算当次执行的证据。
