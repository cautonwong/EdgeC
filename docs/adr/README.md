# 架构决策记录索引 (ADR Index)

本目录按编号保存已决与提案中的架构决策。状态含义：`Accepted` 已生效；
`Proposed` 待评审；`Superseded` 已被后续 ADR 取代，正文仅作历史记录。

| 编号 | 标题 | 状态 | 文件 |
| --- | --- | --- | --- |
| 0001 | DataHub 内建可观测性 Metrics 通道 | Accepted | `docs/adr/0001-observability-metrics-channel.md` |
| 0002 | 语义契约编译器云端化演进 | Superseded → 0010 | `docs/adr/0002-contract-compiler-evolution.md` |
| 0003 | Branch Merge Strategy & Quality Gates | Accepted | `docs/adr/0003-branch-merge-strategy.md` |
| 0004 | 顶级开源技术架构集成与演进规范 | Accepted | `docs/adr/0004-open-source-architecture-integration.md` |
| 0005 | Three-Backend Concurrent DataHub Architecture | Superseded → 0010 / 0019 | `docs/adr/0005-three-backend-datahub-shm-dds-mqtt.md` |
| 0006 | （空缺） | — | 历史迁移中未创建该编号，无对应文件 |
| 0007 | EdgeOS Storage Subsystem Hardening | Accepted | `docs/adr/0007-storage-subsystem-hardening.md` |
| 0008 | 15 年防腐化工程架构白皮书与治理宪章 | Superseded → 0010 | `docs/adr/0008-anti-entropy-clean-architecture-charter.md` |
| 0009 | 工业边缘 AI 推理引擎分轨选型与 WASM Tensor ABI | Accepted | `docs/adr/0009-edge-ai-inference-backends-and-tensor-abi.md` |
| 0010 | 废除全局契约编译器与数字 TagID | Accepted | `docs/adr/0010-eliminate-global-contracts-and-tagid.md` |
| 0011 | 北向通信分两族 | Accepted | `docs/adr/0011-northbound-two-family-model.md` |
| 0012 | 应用平台宿主模型与点位承载 | Accepted | `docs/adr/0012-app-platform-host-model.md` |
| 0013 | 698 从站 A-XDR 端口 | Accepted | `docs/adr/0013-698-slave-axdr-port.md` |
| 0014 | 698 从站记录型读的取数端口 | Accepted | `docs/adr/0014-698-slave-record-port.md` |
| 0015 | 698 应用连接会话状态与对象表 ACL | Accepted | `docs/adr/0015-appconn-session-acl.md` |
| 0016 | 变量类的值形状与寻址 | Accepted | `docs/adr/0016-variable-value-shapes.md` |
| 0017 | 698 从站主动上报端口 | Accepted | `docs/adr/0017-698-slave-report-port.md` |
| 0018 | 规格是期望值的唯一权威 | Accepted | `docs/adr/0018-spec-authority-over-legacy-trace.md` |
| 0019 | DataHub 归 infra，组件只通过端口访问 | Accepted | `docs/adr/0019-datahub-ownership.md` |
| 0020 | 统一扩展应用平台 `edgeos:app@2.0.0` | Accepted | `docs/adr/0020-unified-extension-app-platform.md` |
| 0021 | `stream_ring` 二进制黑匣子（`.elog`）、双有界故障快照与闭环虚拟时钟回放 | Accepted | `docs/adr/0021-elog-blackbox-virtual-clock-replay.md` |
| 0022 | Core 统一故障降级严格偏序仲裁格（Failsafe Escalation Lattice）与定值锁 | Accepted | `docs/adr/0022-failsafe-lattice-param-lock.md` |
| 0023 | `edge_io` 被动从站异常驱逐（Outlier Detection）与北向 Retry Budget | Accepted | `docs/adr/0023-edge-io-outlier-detection-north-retry-budget.md` |
| 0024 | `edgeos:app@2.1` WASM 批量 64B 定长切片 ABI、崩溃熔断与 CPU/I/O 分离配额 | Accepted | `docs/adr/0024-wasm-slice-abi-quarantine-cpu-io-quota.md` |
| 0025 | `edge_north` Store-and-Forward 毒丸死信隔离区（Quarantine）与补传通道隔离 | Accepted | `docs/adr/0025-snf-poison-quarantine-archive-backfill.md` |
| 0026 | 10 年 4 GB eMMC 闪存护盘——ALP-RLE 真压缩、列式 BLOB 批写与硬件磨损遥测 | Accepted | `docs/adr/0026-emmc-flash-protection-alp-columnar-chunks.md` |
| 0031 | EdgeC 是标准嵌入式 Linux 用户态工业语义与扩展引擎 | Accepted | `docs/adr/0031-standard-linux-userspace-engine.md` |

## 编号历史

- 0011 曾同时存在两份文件（DataHub 归属与北向两族）。2026-12-03 保留
  `0011-northbound-two-family-model.md`，DataHub 归属改为 0019，相关引用同步更新。
- 0006 空缺：编号在历史迁移中被跳过，没有可恢复的决策记录。
- 0027–0030 尚未落盘（#645 第七部分草案，Stage 1 各 Sprint 逐项实施）；0025/0026 已于 Stage 1 Sprint 1 落盘，0023/0024 于 Sprint 2 落盘，0021/0022 于 Sprint 3 落盘；0031 按 #645 v2 / #647 v2 裁决编号落盘。
