# SoC 预认证清单（catalog/soc）

EdgeC 参考 SoC / 板卡的**预认证**（pre-certification）台账：先把候选
SoC、支持分级、认证检查项与证据格式定下来，实测证据逐项填入，
再决定哪块板能对外宣称 supported。

边界（如实标注）：

- 本目录是清单与模板，**不是认证结论**。当前没有任何板卡达到
  supported：仓内现状是 aarch64 交叉编译通过、目标板为 Rockchip
  aarch64 且具体型号/镜像待定（见 docs/design/app-platform/README.md），
  真机证据为零。清单中全部条目为 wip。
- 规格只写公开已知的大类（CPU 核型/GPU/NPU 量级），未逐项核对厂商
  datasheet，一律标 `UNCHECKED`；引用具体参数（主频、功耗、温度等级、
  外设路数）前必须查 datasheet 并在证据中留出处。
- tier 借鉴 Armbian 的 supported / community / wip 分级思路，
  定义与准入标准按 EdgeC 自身证据要求改写，见 tiers.md。

## 文件

| 文件 | 内容 |
|---|---|
| reference-designs.md | 参考 SoC 清单（RK3568/RK3588/RK3399），规格大类 + tier + 证据链接 |
| tiers.md | supported / community / wip 定义、准入/降级/移除标准 |
| certification-checklist.md | 认证检查项：方法、通过标准、证据文件 |
| evidence-template/ | 证据目录结构模板（复制为 evidence/<board>/ 后填写） |
| check_soc.py | 台账校验：tier 合法、supported/community 须有真实证据目录、证据目录须含 summary+checklist |

## 用法

    python3 catalog/soc/check_soc.py --root .            # 台账校验（CI）
    python3 catalog/soc/check_soc.py --root . --selftest # 变异负例自检

新增板卡：先在 reference-designs.md 加一行（tier=wip），复制
evidence-template/board-template/ 为 evidence/<board>/，按
certification-checklist.md 逐项实测填证据，达到 tiers.md 准入标准后
再改 tier。check_soc.py 会拦住「无证据标 supported/community」。
