# catalog/seeds — 种子目录

`.eapp` 应用与 Profile 的种子清单：新产品/新应用从种子起步，
不从零搭。机器可读索引是 `index.json`，一致性与可构建性由
`catalog/check_catalog.py` 校验：

```sh
python3 catalog/check_catalog.py --selftest
```

## 状态口径（不夸大）

| 状态 | 含义 |
| --- | --- |
| `runnable` | 本机真实构建/运行通过，且 manifest 过 schema 子集校验 |
| `validated` | 本机可构建或可解析，但尚非可部署包（如缺 manifest） |
| `manifest-only` | 文件在仓内，目录校验器未构建（依赖主工程/缺工具链，原因写在 notes） |
| `planned` | 尚无文件，仅占位登记，不声称能力 |

校验器对缺失前置条件（编译器、头文件目录、PyYAML）报失败并点名，
不静默跳过：查不了的种子应降级状态，而不是放行。

当前 15 个种子：4 runnable（hello-telemetry、ref-driver、
ref-connector、wasm-moving-average）、5 validated、5 manifest-only、
1 planned（rt-control-loop，待 RT 证据链，见
`docs/rt/RT_CHECKLIST.md`）。以 `index.json` 为准，本表仅为导读。

新增种子：先在 `index.json` 登记（名称/用途/类型/状态/路径/
verify），再让校验器全绿；`runnable` 必须带真实 verify 步骤。
