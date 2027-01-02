# Domain Pack 规范 v1（domain-pack-spec-v1）

本文定义 EdgeC 行业领域包（domain pack）的分层、交付形态、目录契约、
验证等级、红线与门禁。字段名、枚举值与路径均按字面量书写；门禁
`ci/scripts/check_domain_pack.py` 与本文使用同一套枚举，二者必须同步修改。

## 1. 三层架构

### L0 components：跨行业复用组件

- 跨 ≥2 个行业复用的通用能力放在 `components/`（如 `components/calibration`
  统一标定与告警口径）。
- 零堆：新组件与 pack 核心使用 caller-allocated 结构 + `_create_in` 模式，
  不拥有堆分配。
- 命名与 API 不带行业名；行业语义（点位名、行业策略、报表口径）不得下沉
  进 L0。
- 通用组件的边界与依赖方向由既有架构守卫（`check_component_boundary.py`、
  `check_plane_isolation.py`）约束。

### L1 profiles + edge_point_mapping：声明式点位映射（Scheme B）

- 点位映射统一采用 hx `edge_point_mapping` 风格，以 YAML 声明。
- 同协议接新厂商 = 只新增一个 profile（`profiles/*.yaml`），0 行 C 代码。
- 不使用点表生成器；点表统一走 hx + `edge_point_mapping`。语义字典
  （`catalog/semantic-dict`）只负责对象语义，不承担点表生成职责。

### L2 catalog/seeds eapp：行业 pack

- 行业 pack 以 `.eapp` 形态交付，位于 `catalog/seeds/<domain>-pack/`，
  不侵入产品组合根（composition root 零污染，新 pack 不改产品组合根代码，
  由 `ci/scripts/check_composition_root.py` 等组合根守卫保持约束）。
- 存量 16 个 pack 均不进 `products/` 闭包，不进任何产品主二进制。

## 2. 载体选型表

| 时延/形态 | 载体 |
| --- | --- |
| <20ms 硬实时 | Native C + 共享内存（SHM） |
| 50ms–1s | WASM |
| ≥1s | TS script eapp |
| 重协议（复杂协议栈/大状态机） | 受控 Native sidecar，设备 fd 由 launcher/helper 授出，pack 不自开设备 |

## 3. 目录契约（每个 `*-pack`）

每个 `catalog/seeds/<id>/`（目录名 = manifest `id`，且 `id = domain + "-pack"`）
必须满足以下契约。

### manifest.json

- `id`：等于目录名，且等于 `domain + "-pack"`。
- `domain`：枚举值，v1 为：
  `basestation-energy`、`building-retrofit`、`carbon-metering`、`coldchain`、
  `datacenter`、`ess-pv`、`ev-station`、`irrigation`、`marine`、`microgrid`、
  `mining-oilgas`、`taiqu`、`water-utility`、`mfg-oee-vibration`、
  `hvac-coldchain`、`marine-powertrain`。
- `execution_profile`：`native` | `wasm` | `script` | `sidecar`。
- `capabilities`：object；包含 `tags.read` / `tags.write` / `points.publish`
  等权限声明（`tags` 与 `points` 为 object）。
- `protocols`：非空、无重复、取值 ⊆
  `modbus` | `bacnet` | `mqtt` | `ocpp` | `host-tags` | `dlt698` |
  `dlms-cosem` | `iec104` | `opc-ua` | `j1939`。
  其中 `host-tags` = 核心消费宿主点位，不是无线协议实现；无线协议实现需
  单独的协议枚举与 codec，另行立项。
- `verification_level`：`L1_UNIT` | `L2_SIM_E2E` | `L3_HARDWARE`。
- `verification_evidence`：非空字符串；`L3_HARDWARE` 时必须记录真机证据
  （设备/日期/报告路径），缺失或无证据直接门禁红。
- `limits`：资源上限 object，必须是正整数，包含
  `heapKb`、`cpuMsPerSec`、`callsPerSec`、`publishPerSec`、`storage_kb`。
- 新 domain / protocol 必须先修改本 spec 与 `ci/scripts/check_domain_pack.py`
  的枚举，再新增 pack；不得只加 pack 不改枚举。

### profiles/

- 至少 2 个异构厂商/设备类模板（`profiles/*.yaml`，hx `edge_point_mapping`
  格式）。
- 每个 profile：`kind: edge_point_mapping`、`schema_version: 1`、
  `protocol` ∈ manifest `protocols`、`name` / `prefix` 非空且 pack 内唯一、
  `points` 非空、文件内 `handle` / `name` 唯一、`access` ∈ `RO` | `RW` | `WO`、
  `scale` 存在时非零、`min < max`（两者都存在时）。
- 异构性：至少两个 profile 的 `prefix` 不同，且点名集合不同，或同名点的
  `scale` / `address` 不同；完全同构复制直接门禁红。
- 无真机证据时，profile 文件文本必须含 `UNCHECKED` 标记（`verification_level`
  不是 `L3_HARDWARE` 时门禁强制）。

### config/edge_point_mapping.yaml

- pack 语义点位契约（hx `edge_point_mapping` 格式）：
  `kind: edge_point_mapping`、`schema_version: 1`、`protocol` ∈ manifest
  `protocols`、`points` 非空。
- 每点含 `handle`、`name`、`semantic_id`、`value_type`、`access`、`unit`、
  `min`、`max`；pack 内 `handle` / `name` / `semantic_id` 唯一。
- `value_type` ∈ `Real` | `Unsigned` | `Enumerated` | `Boolean` | `F64` |
  `U64` | `I64` | `U32` | `I32` | `F32` | `U16` | `I16`；
  `access` ∈ `RO` | `RW` | `WO`；`min < max`。
- `semantic_id` 形如 `a.b.c`，首段 == `domain` 或 `domain` 首个连字符段
  （如 `building.*` 对 `building-retrofit` 合法）。
- 点位恰好覆盖 manifest `capabilities.tags.read` ∪ `points.publish` 短名
  （publish 名称最后一段）；孤立点与缺失点都门禁红，并列出差集。
  例外形态：`building-retrofit` 为 BACnet 对象点位 = publish 点位，
  `tags.read` 为空，仍满足覆盖等式。
- `source` 若存在 ∈ `input` | `derived` | `measured`；`source: input` 的点
  必须在 `tags.read`；`source: derived` 的点必须在 `points.publish` 短名。
- `access` 为 `RW` / `WO` 的点必须有写权限声明：manifest `capabilities.tags.write`
  非空或 capabilities 含 command 类能力（`command.handle` / `command.submit`
  任一），否则门禁红。
- `semantic_id` 使用 provisional 命名空间；注册进 `catalog/semantic-dict`
  是独立评审步骤，不由 pack 自动完成。

### 单位一致性

同名点在 `config/edge_point_mapping.yaml`、`profiles/*.yaml` 与
`manifest.json` 的 `contributes.telemetry.points`（若有）之间 `unit` 必须
一致；冲突门禁红并列出两个来源。

### 源码

- 平铺结构：pack 根目录至少 1 个 `*_test.c` 与 1 个非 test `.c`（核心
  `.c/.h` + `*_app.c` 宿主胶水 + `*_test.c` 单测）；或 `src/` 与 `tests/`
  目录齐备的等价结构。

### README.md

- 含含「边界」字样的 Markdown 标题。
- 边界段包含「适用」「不支持」「依赖」「实测」四个标签。
- 含 manifest 的 `verification_level` 字面值。
- `verification_level` 不是 `L3_HARDWARE` 时，必须含「未真机」「无真机」
  「UNCHECKED」任一。

## 4. verification_level 定义（诚实分级）

- `L1_UNIT`：纯核单测（`catalog/seeds/index.json` 的 `verify` 含
  `gcc-run`），无 fake host 场景。
- `L2_SIM_E2E`：单测 + `eapp-host-run` fake host 仿真场景（`index.json` 的
  `verify` 含 `eapp-host-run`）；fake host 不是真机、不是分类证书。
- `L3_HARDWARE`：真机实测，必须有 `verification_evidence` 字段记录证据
  （设备/日期/报告路径）；无证据字段门禁直接红。

证据对账：`index.json` 必须存在对应 seed；`L2_SIM_E2E` 缺 `eapp-host-run`
或 `L1_UNIT` 缺 `gcc-run` 都门禁红。`L1_UNIT` 额外带 `eapp-host-run` 属低报，
允许。存量 16 个 pack 无一 `L3_HARDWARE`。

## 5. 七条红线

1. **`_create_in` 零堆不回退**：新组件 / pack 核心走 caller-allocated，
   `#412` ratchet（`ci/baseline/user_alloc_missing_create_in.txt` 只减不增）
   不许回退。
2. **禁自开设备**：pack 不自己 `open`/`connect` 设备，fd 由 launcher/helper
   授出（`device_io` capability 声明）；越权 fd 必须 fail-closed。
3. **标定/告警统一走 `components/calibration`**：不各 pack 自造标定与告警
   口径。
4. **fail-closed 安全态**：坏质量 / 断链 / 脏数据时输出安全态并置
   validity/alarm，不拿旧值或猜测值冒充正常。
5. **≥3 类负例**（断链、脏数据、越权 fd）在 ASAN+UBSAN 下跑，对齐现有
   `ci/scripts/check_eapp_ci.py` 的做法。
6. **新协议先独立 codec + fuzz**：codec 放 `fuzz/` 覆盖范围，codec 不与 pack
   业务逻辑耦合。
7. **组合根零污染**：新 pack 只进 `catalog/seeds` + profiles/mapping，不改
   组合根；同域新产品加东西不改老东西，非改不可改的人负责全部回归。

## 6. 存量 16 pack 清单

以下与各 `manifest.json` 当前值一致（门禁实时校验）：

| pack | domain | protocols | verification_level | profiles |
| --- | --- | --- | --- | --- |
| `basestation-energy-pack` | `basestation-energy` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `building-retrofit-pack` | `building-retrofit` | `bacnet`, `modbus` | `L1_UNIT` | 2 |
| `carbon-metering-pack` | `carbon-metering` | `host-tags`, `modbus`, `mqtt` | `L2_SIM_E2E` | 2 |
| `coldchain-pack` | `coldchain` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `datacenter-pack` | `datacenter` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `ess-pv-pack` | `ess-pv` | `host-tags`, `modbus` | `L2_SIM_E2E` | 3 |
| `ev-station-pack` | `ev-station` | `host-tags`, `modbus`, `ocpp` | `L2_SIM_E2E` | 2 |
| `irrigation-pack` | `irrigation` | `host-tags`, `modbus` | `L2_SIM_E2E` | 3 |
| `marine-pack` | `marine` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `microgrid-pack` | `microgrid` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `mining-oilgas-pack` | `mining-oilgas` | `host-tags`, `modbus` | `L2_SIM_E2E` | 4 |
| `taiqu-pack` | `taiqu` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `water-utility-pack` | `water-utility` | `host-tags`, `modbus` | `L2_SIM_E2E` | 2 |
| `mfg-oee-vibration-pack` | `mfg-oee-vibration` | `opc-ua` | `L2_SIM_E2E` | 2 |
| `hvac-coldchain-pack` | `hvac-coldchain` | `bacnet` | `L2_SIM_E2E` | 2 |
| `marine-powertrain-pack` | `marine-powertrain` | `j1939` | `L2_SIM_E2E` | 2 |

## 7. 门禁

`ci/scripts/check_domain_pack.py`（纯 Python stdlib，自带 YAML 子集解析器，
不依赖 PyYAML）校验上述全部内容：

- 逐 pack 校验 manifest、index 证据对账、profiles、mapping、单位一致性、
  README 边界段与源码等价结构；期望的 16 个 pack id 必须齐全，额外
  `*-pack` 一并校验。
- 成功时每个 pack 打印一行 `ok ...`，末行汇总 `16/16 domain packs ok`；
  失败时逐条向 stderr 打印 `❌ [DOMAIN_PACK] <pack>: <原因>` 并 exit 1。
- `--selftest` 把 16 个 pack 与 `index.json` 复制到临时目录：干净副本必须
  全绿，再逐个篡改（L3 无证据、只剩 1 个 profile、mapping 孤立点、单位冲突、
  未声明权限的 RW、README 缺「不支持」、domain 越界、index 删
  `eapp-host-run`）必须变红；篡改锚点找不到同样失败。

本地运行：

```sh
python3 ci/scripts/check_domain_pack.py --root . --selftest
python3 ci/scripts/check_domain_pack.py --root .
```

CI 在架构门禁步骤（`.github/workflows/ci.yml`）与本地等价脚本
`ci/scripts/run_arch_gates.sh` 的 `check_eapp_ci.py` 之后以相同参数登记
上述两条命令，并由 `ci/scripts/check_ci_gate_parity.py` 校验两边一致。
