# EdgeC 架构文档

状态：2026-12-30 复核（基线 `ec7050f6`）。本文集描述当前实现；各章节按各自状态行，未标明基线处的旧数字以 2026-12-30 复核为准。目标态内容按行标记，见"状态标记"。

## 先读哪一篇

- 新加入的工程师：01 系统上下文，02 构建与组合，06 产品域。
- 架构评审人：00 债务登记，10 外部复核采纳记录，09 重构方案。
- 协议与驱动开发者：03 数据面，04 南向，05 北向。
- 前端与应用平台开发者：07 应用平台与 Web。
- 质量与发布负责人：08 质量门禁。

## 运行时架构速览
系统由 systemd 拉起一组进程。产品进程不拉起 `edge-webd`，也不拉起 `edgeos-launcher`。

| 部署 | 常驻进程 | 按需进程 | 稳态进程数 |
|---|---|---|---|
| IEMS | `iems`、`edgeos-launcher`、`edge-webd@iems` | 每个运行应用一个 `app-host` | 3 + N |
| DCU | `dcu`、`edgeos-launcher`、`edge-webd@dcu` | 每个运行应用一个 `app-host` | 3 + N |
| FTU/DTU | 无 | `edge-ftu` / `edge-dtu` 自检后退出 | 1（短命） |

`app-host` 最多 8 个（`components/edge_app_host/include/app_host_runtime.h:22`）。`edgeos-launcher` 最多托管 32 个应用（`targets/edgeos-launcher/main.c:32`）。

```text
systemd (root)
 ├─ edgeos-launcher.service        root, 常驻   /run/edgeos/launcher.sock
 ├─ edge-iems / edge-dcu            非 root, 常驻  /run/edgec/<product>.sock (UDS HTTP)
 │    └─ 启动请求 ──SEQPACKET + SCM_RIGHTS──> launcher
 │                                   └─ fork/exec ──> app-host ×N（进程内链接 WAMR）
 └─ edge-webd@<product>             非 root, 常驻  TCP/TLS
浏览器 ──TLS──> edge-webd ──HTTP/1.1 over UDS──> 产品
app-host <──fd 3: 4B 大端长度 + JSON──> 产品
app-host 与 edge-webd 无直连；所有跨域数据经产品中转。
```

| 通信边 | 通道 | 关键细节 |
|---|---|---|
| 产品 → launcher | `AF_UNIX SOCK_SEQPACKET` + `SCM_RIGHTS` | `/run/edgeos/launcher.sock`；入 `launch_spec_t`，出 `launch_report_t`；请求携带 socketpair 子端 |
| 产品 ↔ app-host | `socketpair(AF_UNIX, SOCK_STREAM)` | app-host 继承 fd 3；4 字节大端长度 + JSON；单帧上限 1 MiB；无共享内存 |
| edge-webd → 产品 | HTTP/1.1 over `AF_UNIX SOCK_STREAM` | `/run/edgec/<product>.sock` 或 `EDGE_UDS_SOCK`；一连接一请求；标准 envelope |
| 浏览器 → edge-webd | HTTPS/TLS | 唯一网络入口；认证、RBAC、CSRF 在 edge-webd |
| app-host → edge-webd | 无 | 应用数据与控制全部经产品中转 |

- 启动：产品 app-manager 生成启动描述；launcher 校验 `.eapp` 签名与路径，设置 cgroup、只读挂载、专属 UID 与 seccomp，`fexecve` 进入 `app-host`。
- 停止：产品发 `app_will_stop`，等 2 秒 ack，关闭控制 fd；launcher 发 SIGTERM，2 秒后 SIGKILL。
- 异常退出：launcher 报 `launch_exit` 并给产品 SIGCHLD。IEMS 按 1/2/4/8/16 秒退避重试，最多 5 次；DCU 固定 100 ms。
- launcher 退出：产品轮询控制 fd，读到 EOF 即认定应用退出。
- WAMR 不是独立进程。`app-host` 链接 `iwasm::vmlib`，每个应用一个进程，应用代码不进入产品进程。

当前实现有三个部署缺口，详见 01 的"已知部署缺口"：

- DCU 单元未加入 `edge-launcher` 组，也没有 `After=edgeos-launcher`；安装只验包不保存 `package.eapp`；单产品 DCU 构建不含 launcher 与 app-host。
- IEMS 的 launcher 要求 `<apps>/<id>/app-host` 归 root，产品以非 root 创建该目录，仓库内没有 chown 步骤。
- `edge-webd@.service` 传 `/run/edgec/%i-ctl.sock`，产品默认 `/run/edgec/<product>.sock`，需要外部 `EDGE_UDS_SOCK` 对齐。

## 文档地图

| 文档 | 回答的问题 |
|---|---|
| [00-debt-register.md](00-debt-register.md) | 当前有哪些结构性债务、证据在哪、影响是什么 |
| [01-system-context.md](01-system-context.md) | 系统为谁做什么、有哪些产品与进程、部署形态是什么 |
| [02-build-and-composition.md](02-build-and-composition.md) | 有哪些构建目标、组合根如何装配、配置从哪里来 |
| [03-data-plane.md](03-data-plane.md) | 采样如何变成影子值、如何持久化、槽位与所有权归谁 |
| [04-southbound.md](04-southbound.md) | 驱动如何注册与运行、请求如何调度、协议编解码在哪 |
| [05-northbound.md](05-northbound.md) | 推送型与服务型北向如何分工、698/104/645/MQTT 各在哪 |
| [06-product-domains.md](06-product-domains.md) | DCU、IEMS 的聚合、不变量与产品差异 |
| [07-app-platform-and-web.md](07-app-platform-and-web.md) | 应用宿主、授权、REST、MCP/AI、Web 壳如何工作 |
| [08-quality-and-gates.md](08-quality-and-gates.md) | 测试、覆盖率、形式化、变异与架构门禁如何运行 |
| [09-architecture-refactor-proposal.md](09-architecture-refactor-proposal.md) | 分阶段重构方案、验收谓词与回滚方式 |
| [10-external-review-adoption.md](10-external-review-adoption.md) | 外部复核报告的逐条采纳、修正、拒绝与待复核记录 |
| [12-sidecar-profiles.md](12-sidecar-profiles.md) | A/B/C 三档执行模型、sidecar 帧协议与生命周期、端态演示证明了什么 |
| [SECONDARY-DEV.md](SECONDARY-DEV.md) | 单根二次开发规范：新增 eapp/domain/target/protocol/设备点表的极简路径与向后兼容守卫 |

## 事实源与优先级

冲突时按下面的顺序取事实。上层覆盖下层。

1. 机器事实：`ci/baseline/architecture_graph.json`、`components/**/component.meta` 与 `infra/**/component.meta`（含 `targets/common/assembly/component.meta`，共 34 个产品组件元数据）、CMake 目标图、`formal/manifest/*.tsv`。
2. 代码与测试：本套文档的每条结构断言引用 `path:line`。
3. 已接受的决策：`docs/adr/` 中状态为 Accepted 的 ADR。Proposed 的 ADR 只代表提案。
4. 深设计：`docs/design/` 与 `docs/as-is/`。
5. 计划和产品愿景：`docs/plans/`、根目录 `*_PRD.md`。它们不是现状来源。

文档与机器事实冲突时，先修文档。代码与 Accepted ADR 冲突时，开 finding，不要静默改代码。

## 状态标记

- 未标记的行描述当前实现。文件、符号和命令必须存在。
- 目标态、设计态、计划中或尚未实现的内容，在同一行写"目标态""设计态""计划""未实现""旧稿"或"另立"。这是 `ci/scripts/check_doc_references.py` 的约定。
- 数字类断言写明生成命令，例如测试数量用 `ctest --test-dir build -N`，组件数量用 `python3 ci/scripts/component_scorecard.py`。

## 维护规则

- 改端口、组合根、构建默认值、产品边界或门禁时，同一个 PR 更新对应文档。
- 新增 ADR 时同步 `docs/adr/README.md` 索引；编号、状态与历史见该索引。
- 不在本文集复述 ADR 的决策理由。链接到 ADR。
- 本文集不覆盖硬件、BSP 和内核驱动。

## 相关入口

- 终态权威：[ENDSTATE.md](../../ENDSTATE.md)
- 流程与门禁规则：[AGENTS.md](../../AGENTS.md)
- 领域词汇表：[CONTEXT.md](../../CONTEXT.md)
- 战略限界上下文：[CONTEXT-MAP.md](../../CONTEXT-MAP.md)
- 架构决策：[docs/adr/](../adr/)
- 深设计：[docs/design/](../design/)
- 当前状态勘察：[docs/as-is/](../as-is/)
- 终态蓝图 (v2.3 SVG)：[图 1 六层架构](diagrams/edgec_endstate_01_architecture_blueprint_editable.svg)、[图 2A 工业能源运行时](diagrams/edgec_endstate_02_runtime_data_security_editable.svg)、[图 2B 具身机器人运行时](diagrams/edgec_endstate_02b_robotics_runtime_editable.svg)、[图 3 可信交付](diagrams/edgec_endstate_03_trusted_delivery_verification_editable.svg)
