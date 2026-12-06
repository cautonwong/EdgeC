# EdgeC 架构文档

状态：Proposed（评审中），2026-11-30，基线 `main@ef387aa1`。本文集描述当前实现。目标态内容按行标记，见"状态标记"。

## 先读哪一篇

- 新加入的工程师：01 系统上下文，02 构建与组合，06 产品域。
- 架构评审人：00 债务登记，10 外部复核采纳记录，09 重构方案。
- 协议与驱动开发者：03 数据面，04 南向，05 北向。
- 前端与应用平台开发者：07 应用平台与 Web。
- 质量与发布负责人：08 质量门禁。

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
| [SECONDARY-DEV.md](SECONDARY-DEV.md) | 单根二次开发规范：新增 eapp/domain/target/protocol/设备点表的极简路径与向后兼容守卫 |

## 事实源与优先级

冲突时按下面的顺序取事实。上层覆盖下层。

1. 机器事实：`ci/baseline/architecture_graph.json`、各 `modules/*/component.meta`、CMake 目标图、`formal/manifest/*.tsv`。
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
