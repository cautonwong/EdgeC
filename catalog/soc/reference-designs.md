# 参考 SoC 清单

规格为公开已知大类，未逐项核对厂商 datasheet，整表 `UNCHECKED`；
具体参数以 datasheet 为准，核对后在证据 summary 中留出处并去掉
对应条目的 UNCHECKED。tier 定义见 tiers.md；当前全部 wip——
仓内只有 aarch64 交叉编译证据，无真机实测，不得对外宣称支持。

| SoC | 规格大类（UNCHECKED） | 典型用途 | tier | 证据 | 备注 |
|---|---|---|---|---|---|
| RK3588 | 八核 Cortex-A76+A55 大小核 / Mali-G610 级 GPU / 6 TOPS 级 NPU | 高性能网关、边缘 AI、主节点（仓内规划曾以其作主节点，见 docs/plans/wayfinder_edge_control_map.md） | wip | — | 功耗/散热与工业温度等级 UNCHECKED，选型前核 datasheet 与板级设计 |
| RK3568 | 四核 Cortex-A55 / Mali-G52 级 GPU / 1 TOPS 级 NPU | 中端工业网关、配电终端类 | wip | — | 外设路数（CAN/串口/网口）随板卡而异，UNCHECKED |
| RK3399 | 双核 Cortex-A72 + 四核 Cortex-A53 / Mali-T860 级 GPU / 无独立 NPU | 存量板卡兼容、低成本网关 | wip | — | 上市较早，供货与生命周期 UNCHECKED，新增设计优先评估 RK3568 级 |

## 候选池（未入表）

其他厂商 SoC（NXP i.MX、TI Sitara、STM32MP 等）暂不入表：没有
EdgeC 侧的任何实测或规划引用时入表只会制造「已支持」错觉。
有具体产品需求或真机到手时，按 README 流程以 wip 入表。

## 维护规则

- 改 tier 必须同批提交证据（evidence/<board>/），check_soc.py 硬校验。
- 规格大类被 datasheet 推翻时直接改表并在备注注明出处，不保留旧值。
- 板卡（具体厂商/型号）与 SoC 分开记：同一 SoC 不同板卡证据不互通，
  evidence 目录按板卡命名，summary 中注明 SoC 与板卡型号。
