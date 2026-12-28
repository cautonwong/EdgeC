# 支持分级（tier）定义与准入标准

借鉴 Armbian 的 supported / community / wip 分级：分级表达的是
「谁在维护、证据到哪一步、出问题谁负责」，不是性能排名。
EdgeC 的准入以可复查的证据目录为准，不以口头宣称准。

## supported（官方支持）

定义：EdgeC 维护者承诺该板卡在当前版本可构建、可启动、核心功能
可用，回归由维护者在发版前实测。

准入（全部满足）：

- evidence/<board>/ 齐全：summary.md（板卡/SoC/镜像/内核版本、
  EdgeC commit、测试日期与执行人）+ certification-checklist.md
  全部必选项勾选并附 logs/ 原始输出。
- 构建：目标架构构建与 ctest 在该板或等价环境实测通过（交叉编译
  通过不算，必须有真机运行证据）。
- 核心外设按产品定位实测：网口、串口、存储、看门狗至少覆盖；
  CAN/RS485 等按该板宣称的功能逐项测，不宣称的可标 N/A 并说明。
- 有明确维护人（summary 中记名），发版前回归有排期。

降级：连续两个发版周期无回归证据、维护人退出且无人接替、
上游内核/镜像停止维护导致无法构建——降为 community 或 wip，
并在 reference-designs.md 备注原因与日期。

## community（社区支持）

定义：有社区/二次开发者提供真机证据并愿意答疑，但 EdgeC 维护者
不承诺发版回归；问题修复靠社区 PR。

准入（全部满足）：

- evidence/<board>/ 齐全（同 supported 的 summary+checklist+logs），
  必选项可有未过项，但必须如实记录失败项与影响范围。
- 有可联系的贡献者（summary 中留 GitHub ID 或等价联系方式）。
- 构建与启动证据为真机实测，不接受仅交叉编译或模拟器证据。

升级：维护者接手并补齐必选项与发版回归承诺后升 supported。
降级：证据超过 12 个月未更新且贡献者失联，降 wip。

## wip（进行中 / 候选）

定义：候选 SoC/板卡，尚无真机证据，或证据不完整。只表达
「在评估名单上」，不表达任何可用性承诺。

准入：reference-designs.md 加一行即可；规格标 UNCHECKED，
证据列写 — 或指向进行中的 evidence 目录。

移除：确认不做（供货终止、与产品定位冲突、评估结论为否）时
从表中删除并在提交信息中说明，不保留僵尸条目。

## 通用纪律

- 无证据不升 tier：check_soc.py 拦 supported/community 无证据目录、
  证据目录缺 summary/checklist 的情况；人工评审拦「证据与宣称不符」。
- 证据只对所测板卡+镜像+commit 有效；换板、换大版本镜像后
  summary 须更新，旧证据保留在 logs/ 并注明日期。
- 对外文档（README、产品页）引用 tier 时必须与本表一致，
  wip 条目不得写成「支持 RKxxxx」。
