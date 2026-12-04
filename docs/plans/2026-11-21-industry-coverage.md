# 行业与终端覆盖矩阵

> 日期：2026-11-21　状态：草案，待评审
> 读者：产品、架构、解决方案
> 关联：`docs/plans/2026-11-21-terminal-common-components-plan.md`

## 1. 结论

上一轮梳理只覆盖了配电自动化终端，那不是电力行业的全部，也不是仓库的全部。仓库里已经有医疗健康、机器人、雷达、振动、航空、过程控制、楼宇与物联网的 PRD 与部分实现。

对组件规划的直接影响：采集、事件、控制、对时、应用容器这五类能力可以跨行业复用，`edge_acq`、`edge_event`、`edge_control` 的端口本来就与行业无关。行业差异落在协议、领域模型与合规上。认证要求会把共用部分切开，不能对外宣称一套运行时通吃受监管行业。

## 2. 电力行业全景

| 环节 | 典型设备与系统 | 仓库现状 | 覆盖判定 |
| --- | --- | --- | --- |
| 发电 | 光伏逆变器、跟踪支架、风电主控与变桨、储能 PCS 与 BMS、柴发与微燃机 | IEMS 覆盖储能与部分逆变器；`driver_dlms`、`modbus_*`、`can_*` 可接入 | 部分覆盖 |
| 输电 | 线路在线监测（覆冰、舞动、弧垂、防外破）、杆塔倾斜、通道监拍、电缆隧道环境 | 通用 Modbus 与 MQTT 可接；无专用领域组件 | 未覆盖 |
| 变电 | 保护测控、合并单元、智能终端、站控层 IEC 61850、辅控与巡检机器人接入 | 无 IEC 61850 实现；辅控可由 `edge_aux` 承担 | 未覆盖 |
| 配电 | 集中器、TTU、FTU、DTU、故障指示器、融合终端、辅控 | DCU 与 IEMS 已有；FTU/DTU 在计划中 | 部分覆盖 |
| 用电与计量 | 智能电表、负荷管理、有序充电、台区融合 | DCU 覆盖抄表；负荷控制可复用 IEMS 控制路径 | 部分覆盖 |
| 调度 | 远动 RTU、AGC 与 AVC 执行侧、WAMS 子站 | 104、101 驱动具备；无调度侧领域组件 | 部分覆盖 |
| 电力物联网 | 边缘物联代理、传感器汇聚 | 通用采集与北向可复用 | 部分覆盖 |

判定依据：驱动与编解码按 `infra/drivers/io_drivers/src` 与 `foundation/src/protocol` 的实际文件；产品能力按 `targets/dcu/app`、`targets/iems/app` 与计划中文档。

## 3. 其他行业

| 行业 | 仓库证据 | 已有能力 | 缺口 |
| --- | --- | --- | --- |
| 医疗与养老 | `MED_CTRL_PRD.md`；`modules/edge_health` 14 个算法头文件；`driver_hl7_fhir.c`；DICOM 解析 | 生理信号算法、HL7 FHIR 接入、影像解析 | IEC 62304 软件生命周期证据、器械注册资料 |
| 机器人与运动控制 | `ROBOT_PRD.md`；`driver_can.c`、`driver_cia402.c` | CAN 与 CiA402 状态机接入 | 功能安全（ISO 13849）与实时性验证 |
| 雷达感知 | `RADAR_EDGE_PRD.md`；`driver_radar_fmcw.c` | FMCW 数据接入与 DSP 阶段 | 场景标定与目标跟踪精度验收 |
| 振动监测 | `VIBRA_SENSE_PRD.md`；DSP 阶段 | 高频采样与频谱分析积木 | 传感器标定与工况库 |
| 航空航天 | `AERO_EDGE_PRD.md`；`driver_ccsds.c` | CCSDS 遥测帧接入 | DO-178C 类证据链与硬件基线 |
| 工业过程控制 | `PROCESS_CTRL_PRD.md`；Modbus 与仪表协议 | 采集、控制与联锁基础 | 回路整定与 SIL 等级证据 |
| 楼宇与配电箱 | `cmd/smart_box`、`web/products/smart_box` | 微断监控、环境感知、双授权操作 | 与楼控协议（如 BACnet）的适配 |
| 物联网融合 | `IOT_HUB_PRD.md`、`AIOT_FUSION_PRD.md` | 多协议接入与北向 | 设备模型目录与批量运维 |
| 虚拟电厂 | `VPP_AGENT_PRD.md`；IEMS 调度能力 | 负荷与储能调度积木 | 聚合商接口与市场规则 |

这张表的作用不是宣称都能做，而是标出哪些已经有代码可以复用，哪些只有文档。

## 4. 能力与行业矩阵

必需记为 M，可选记为 O，空白表示不需要。

| 能力 | 电力配电 | 电力发电 | 医疗 | 机器人 | 雷达 | 航空 | 过程控制 | 楼宇 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 周期采集 | M | M | O | M | M | M | M | M |
| 事件与 SOE | M | O | M | M | M | M | M | M |
| 控制下发 | M | M | O | M | | O | M | O |
| 对时 | M | M | M | M | M | M | O | M |
| 高采样与录波 | M | O | M | M | M | O | O | |
| 应用容器 | M | O | O | O | O | | O | O |
| 北向与断点续传 | M | M | O | O | O | M | M | M |
| 确定性实时 | M | M | O | M | M | M | M | |
| 行业合规证据 | M | M | M | M | M | M | M | O |

## 5. 用三个行业检验组件

医疗、机器人、雷达三列最能暴露组件里的工业假设。

- `edge_acq`：医疗是低频生理信号，机器人是高频伺服反馈，雷达是突发数据块。计划仓储与调度要支持三种节奏，不能只按「周期轮询」建模。端口保留 `acq_plan_repo` 即可，产品决定节奏。
- `edge_event`：医疗事件要带操作者与器械状态，机器人事件要带关节与安全状态，雷达事件要带目标批号。事件记录统一为 `{seq, ts, source, type, payload}`，行业字段放 payload，不进公共结构体。
- `edge_control`：电力是选择执行与闭锁，机器人是运动指令与安全停止，医疗是双人确认。状态机的动作集合不同，公共部分只保留「请求、确认、执行、回执、审计」五态，具体动作由端口注入。
- `edge_capture`：电力是故障前后周波，医疗是事件前后秒级，雷达是帧序列。窗口参数与触发条件都由端口给。

能落出的结论只有一条：组件保持对行业的最小假设，行业语义通过端口与配置进入。

## 6. 合规边界

| 行业 | 主要合规要求 | 对组件的影响 |
| --- | --- | --- |
| 电力 | 国网与南网规约、入网检测、二次安防 | 规约适配器要能替换；安全接入由部署侧装置承担 |
| 医疗 | IEC 62304 软件生命周期、器械注册、HL7 与 DICOM | 变更与追溯证据必须可导出；共用组件需要版本锁定 |
| 机器人 | ISO 13849 功能安全、CiA402 状态机 | 安全相关路径与业务路径隔离，不能共用可变状态 |
| 航空 | DO-178C 类证据、CCSDS 帧 | 配置与测试证据按版本冻结 |
| 过程控制 | 回路安全与 SIL 评估 | 联锁逻辑可验证，变更需回归 |

共用运行时可以降低开发成本，但不能降低认证边界。对外表述应写「同一代码基线，按行业配置与证据集交付」，不写「一套系统满足全部行业认证」。

## 7. 对组件规划的建议

1. 组件命名去行业化。`edge_acq`、`edge_event`、`edge_control`、`edge_capture`、`edge_time` 已符合；避免 `edge_fa` 这类只有电力能懂的组件进入公共层，它属于电力行业的领域组件，放在行业包或产品目录。
2. 端口保留行业扩展位。事件的 payload、控制的动作集合、采集的节奏都由端口提供，公共结构体不加行业字段。
3. 合规证据按行业配置生成。测试报告、覆盖率台账、发布清单能按行业标签导出，避免事后补材料。
4. 行业包机制。电力的 `edge_fa`、`edge_pq`、`edge_fault` 归入电力行业包；医疗算法留在 `edge_health`；机器人状态机归机器人行业包。公共层只放跨行业组件。

## 8. 开放问题

1. 行业包是否要建独立目录与构建目标，还是继续放在 `modules/` 下用 `component.meta` 的 subdomain 标记。
2. 医疗与航空的合规证据由谁维护，是否需要独立的质量体系文档树。
3. 是否要在本仓库同时维护多个行业的发布分支与认证快照。
4. 机器人安全路径是否复用 `edge_control`，还是必须独立实现。

## Appendix A. 参考

- 根目录 PRD：`GRID_CORE_PRD.md`、`IEMS_PRD.md`、`MED_CTRL_PRD.md`、`ROBOT_PRD.md`、`RADAR_EDGE_PRD.md`、`VIBRA_SENSE_PRD.md`、`AERO_EDGE_PRD.md`、`PROCESS_CTRL_PRD.md`、`IOT_HUB_PRD.md`、`AIOT_FUSION_PRD.md`、`VPP_AGENT_PRD.md`
- `modules/edge_health/include/`（14 个算法头文件）
- `infra/drivers/io_drivers/src/driver_hl7_fhir.c`、`driver_ccsds.c`、`driver_radar_fmcw.c`、`driver_can.c`、`driver_cia402.c`
- `docs/plans/2026-11-21-terminal-common-components-plan.md`
