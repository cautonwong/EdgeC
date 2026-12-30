# catalog/seeds — 种子目录

`.eapp` 应用与 Profile 的种子清单：新产品/新应用从种子起步，
不从零搭。机器可读索引是 `index.json`，一致性与可构建性由
`catalog/check_catalog.py` 校验（CI x86_64 arch gates 中运行）：

```sh
python3 catalog/check_catalog.py --root . --selftest
python3 catalog/check_catalog.py --root .
```

## 状态口径（不夸大）

当前 16 个种子**全部 `runnable`**，校验器强制：任何种子不是
`runnable` 即失败。`runnable` 是硬规则，不是标签：

- `.eapp` / sidecar 种子：必须有 `manifest-schema` 校验，且有真实
  构建/运行证据（`gcc-run`、`clang-wasm`，或 `eapp-host-run`——
  真构建后对 `catalog/eapp_harness.py` 的 fake host 运行并断言
  调用与值）。
- Profile / 库种子（非 .eapp）：必须有 `profile-run` 语义校验
  （字段、唯一性、预算、引用存在性等真运行校验，不只是 YAML
  可解析），库/演示种子另有 `gcc-run` / `python-run` 冒烟真运行。

旧状态 `validated` / `manifest-only` / `planned` 不再被校验器
接受。校验器对缺失前置条件（gcc/clang/Go 工具链、头文件目录、
PyYAML）报失败并点名，不静默跳过。

诚实边界（写在各种子 notes 里）：iems-demand-control 默认时段表/
限值为示例，上站须按电价表与 PCS 额定重整定，不声称替代 iems
协调器真机闭环；rt-control-loop 只是逻辑骨架，
不声称实时能力（真机证据待 `docs/rt/RT_CHECKLIST.md` E1/E2）；
example-bms-mapping 地址/scale 为未核占位；custom-inverter-driver
冒烟是模拟 poll，非真机 Modbus；ref 应用 `entry_sha256` 为占位，
打包时填充，完整打包/签名/启动由 `tests/test_extension_app_e2e.c`
覆盖。

新增种子：先在 `index.json` 登记（名称/用途/类型/状态/路径/
verify），再让校验器全绿；没有真实构建/运行证据不得标
`runnable`，而非 `runnable` 的种子会让校验器直接失败——先补齐
verify 再登记。
