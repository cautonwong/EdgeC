# EdgeC 二次开发与向后兼容规范（单根 monorepo）

- 版本：`v1.1`（2026-12-06，基于 `main@9e28079d` 实测；W2-07 已将下列工具与守卫落库）
- 目标：在**单根主干（`main` 唯一真理，严禁长生命周期客户分叉分支）**前提下，让全部 6 类高频二开做到 **极简接入（优先零 C 代码/声明式）** 且 **可机检向后兼容**。
- 机器可查：本规范引用的每条约束都有一个可执行的守卫；"文档说不行"永远同时是"CI 判红"。

---

## 0. 单根仓库与向后兼容铁律（宪法层）

1. **单根主干，零客户分叉（One Root, Zero Customer Forks）**
   - 任何客户/项目定制**禁止**拉长期分支；全部通过主干上的**声明式配置、策略表、`product.yaml`、`.eapp` 应用包**表达。
   - **禁止**在 `foundation/`、`domain/`、`components/`、`infra/` 中出现 `#ifdef CUSTOMER_*`、`#if defined(CUSTOMER_*)` 或 `#ifdef CUSTOM_*`；客户差异只允许停在 `products/<p>/`、`targets/<p>/mappings/`、`config/` 与外置 `.eapp` 包。
   - 机检：`python3 ci/scripts/check_backward_compat.py --root .`（LIVE + `run_guard_selftest.py` 反向夹具）。

2. **双速契约治理（外冻内演，默认只增不破）**
   - **外部契约（冻结，禁止原地破坏）**：
     - App Host ABI：`sdk/wit/app.v1.wit`（`package edgeos:app@1.0.0`），`check_sdk_wit.py` / `check_app_abi_surface.py` 字节级锁定；`check_backward_compat.py` 另外锁定 9 个 v1 导出（`point-resolve`/`point-read`/`point-subscribe`/`point-publish`/`log`/`now`/`app-init`/`app-on-event`/`app-stop`）。新增能力必须升包版本 `app.v2.wit` 并与 `v1` 并存。
     - 管理面 REST / UDS RPC：`/api/v1/*` 响应字段只增不删不改语义；破坏性变更开 `/api/v2/*`。
     - 持久化与包格式：`point_store` `PS_FORMAT_VERSION`、`.eapp` 包头带显式版本；升版本必须保留旧版本读取或提供确定性迁移器（由各自单测/formal 守卫锁定）。
     - `product.yaml` `schema_version`：`check_backward_compat.py` 只接受冻结合集 `{1}`；升版本必须同时改守卫的 `SUPPORTED_PRODUCT_SCHEMAS`（一次显式的契约升级 PR）。
   - **内部契约（单根可演进，但须过全目标兼容门禁）**：
     - 修改 `domain/`、`components/`、`infra/` 必须保证主干上**所有** `targets/*` 编译通过、原有验收与形式化/变异守卫全绿，且 `check_product_symbol_isolation.py` 证明未向无关产品注入新符号。

3. **变化频率落位总表（越高频越靠外，绝不惊动内核）**

| 二开类型 | 理想终态改动位置 | 需改核心 C 代码？ | 兼容机制 |
| --- | --- | --- | --- |
| 1. 新增算法应用 | 独立 `.eapp`（WASM/原生）基于 `sdk/wit/app.v1.wit` | **0 行**（无需重编固件） | 冻结 `app.v1` ABI + 沙箱 + 显式 grant |
| 2. 新增 `domain` | `domain/<d>/` + 单测 + 形式化 | 仅新增目录，**0 行**动旧产品 | `check_product_symbol_isolation.py` 零污染隔离 |
| 3. 新增 `target` | `products/<p>/product.yaml` + `targets/<p>/`（`main.c <= 100L`） | 仅薄装配根，**0 行**动旧产品 | 单产品闭包构建 + `main_c`/RSS/体积预算守卫 |
| 4. 修改已有 `domain` | 分 3 级：修缺陷 / 追加策略表 / `v2` 并行共存 | 禁止原地破坏既有语义 | 回归+变异守卫+CBMC；破契约必走 `v2` 并行 |
| 5. 新增协议 | 纯编解码器（零 OS）+ `infra/drivers/` `edge_driver_t` | 仅新增两文件 + 目标注册 | `driver_manager` 统一虚表 + 协议 ID 隔离守卫 |
| 6. 新增南向设备 | 同协议：**1 份 `hx` YAML 点表**；新协议：#5 + 1 份 YAML | 同协议理想态 **0 行 C** | `hx` 构建期 Schema 校验 + 现有设备点表零改动 |

---

## 1. 如何增加新的算法应用

### 1.1 理想终态标准路径（占 95% 场景：套利、需量优化、自定义告警、故障诊断、预测控制）
- **完全不改 EdgeC 仓库 C 代码，不重刷固件**。
- 步骤（`W2-04` 已全部落地可用）：
  1. 针对冻结契约 `sdk/wit/app.v1.wit`，用 C / Go / JS / Python SDK 编写算法逻辑（SDK 由 `tools/gen_app_sdk.py` 字节级同步生成）。
  2. 在应用 `manifest.json` 中声明所需点位（`product.<p>.<name>` 或 `app.<owner>.<name>`）与最小权限集。
  3. 用 `tools/edgeos-pack` 打包并做 Ed25519 签名生成 `.eapp`。
  4. 通过 `edge-webd`（`POST /api/v1/apps/package`）在线安装并在运维台批准 grant；热路径走 `point_store` + `acl_resolver`（0 SQL），运行在 `edgeos-launcher` + `app-host` 沙箱中，崩溃不拖垮主程序。
- **骨架生成**：`python3 tools/scaffold.py eapp <name> --out <dir>` 一次生成 `manifest.json` + 基于冻结 ABI 的 C 应用骨架（`app_init`/`app_on_event`/`app_stop`）。
- **向后兼容保障**：`app.v1.wit` 永久冻结；旧 `.eapp` 在未来固件上持续可跑；新增 Host 能力开 `app.v2.wit` 并存，不破坏 `v1`。

### 1.2 例外路径（硬实时 <1ms DSP 或硬件级安全联锁）
- 仅当算法需要微秒/亚毫秒级确定性闭环（如过压保护、硬件急停、高频 DSP）时，才作为纯 C11 逻辑进入 `domain/<d>/`，通过进程内强类型回调接入 `targets/<p>/`（严禁把裸指针塞回 `stream_ring`）。

---

## 2. 如何增加新的 `domain/`

- **定位**：承载与 OS、协议帧、传输层、UI 完全无关的纯业务不变量、状态机与领域规则。
- **极简 4 步**：
  1. `python3 tools/scaffold.py domain <name> --out .` 生成 `domain/<name>/{CMakeLists.txt, component.meta, include/, src/, tests/}`（纯 C11，只允许依赖 `foundation/` 与 `domain/common/`，零 `<uv.h>`、零 `sqlite3`、零 `open()`、零 `getenv()`、零可写全局状态）。
  2. 在 `ci/baseline/architecture_graph.json` 登记该 domain 节点（若使用脚本自动生成则零手写）。
  3. 补齐 `tests/test_<name>.c`（以及核心不变量的 `formal/cbmc/<name>_*.c` + `formal/manifest/<owner>.tsv`）。
  4. 在需要它的产品 `products/<p>/product.yaml` 的 `domains:` 列表里显式勾选。
- **向后兼容保障**：
  - 未勾选 `<name>` 的现有产品（`dcu`、`iems`）**零代码改动、零符号引入**（`check_product_symbol_isolation.py` 对 ELF 跑 `nm` 强制验零）。
  - 所有六层守卫（`check_architecture_graph.py`、`check_protocol_id_isolation.py`、`check_global_state_placement.py`、`check_resource_discipline.py`）自动生效，无需额外写白名单。

---

## 3. 如何增加新的 `target/`（如 `ftu`、`dtu`、`bess-lite`）

- **定位**：产品组合根与协议点表映射层；只做"选材 + 装配 + 映射"，不写领域算法。
- **极简 4 件套**（零分叉、不改旧目标）：
  1. `python3 tools/nd.py new target <name>`（等价 `tools/scaffold.py target <name> --out .`）生成 `products/<name>/product.yaml`（完整 schema：`runtime_profile`、`domains`、`components`、`infra`、`features`、`budgets`；闭包与 dcu/iems 共享工业闭包一致）、`targets/<name>/CMakeLists.txt`、`targets/<name>/prj.conf`、`targets/<name>/app/{main.c,config_load.c,config_load.h}`、`targets/<name>/mappings/<name>_point_mapping.yaml` 与 `targets/<name>/systemd/edge-<name>.service`（非 root 用户）。生成后不改任何文件即可 `cmake -S . -B build-<name> -DEDGEC_PRODUCT=<name>` 配置并构建 `edge-<name>`（2026-12-28 以 `scaffold_demo` 实测：生成 0.6s、配置 46s、构建 3.1s，共享 CPU）。新产品名不再需要登记白名单：`tools/gen_product_cmake.py` 以 `products/<name>/product.yaml` 本身为注册，`tests/CMakeLists.txt` 对新产品只跑 core 套件。
  2. `targets/<p>/mappings/*.yaml`：由 `.local/linux-x86_64/bin/hx` 编译生成 `.rodata` 只读点表/对象表（所有协议 ID 严格锁死在 `targets/<p>/` 下）。
  3. `targets/<p>/app/`：
     - `main.c`（硬预算 `<= 100` 行，必须含 `setvbuf(stdout, NULL, _IOLBF, 0)`；`check_iems_stdout_line_buffered.py` 机检）。
     - `config_load.c`（该产品唯一允许调用 `getenv()` 的文件）。
     - 薄装配代码：把所选 `domain/`、`point_store`、`driver_manager`、`edge-webd` UDS 与可选 `edge_app_host` 接起来。
  4. `acceptance/<p>/` 最小验收任务。
- **向后兼容保障**：
  - 独立单产品构建 `-DEDGEC_PRODUCT=<p>` 与既有 `-DEDGEC_PRODUCT=dcu` / `iems` 完全隔离；既有产品的二进制体积、符号表、验收套件不受任何影响。

---

## 4. 如何修改已有的 `domain/`（允许改吗，还是只能增加？）

**明确裁决：允许改，但按"三级治理规则"执行，绝不允许原地悄悄改变既有契约语义。**

| 级别 | 变更性质 | 允许方式 | 强制门禁证据 |
| --- | --- | --- | --- |
| **L1 缺陷修复** | 实现违背既有规格（Bug Fix） | 允许直接修改现有函数实现 | 先证红后证绿的回归单测 + 变异守卫（`ci/mutation_guards.tsv`）+ 全量 `check_formal.sh --strict` + 所有引用该 domain 的产品验收绿 |
| **L2 兼容扩展** | 新增规则、可选策略参数、新状态（旧输入产出完全不变） | **只增不破（Open-Closed）**：追加带安全默认值的策略表字段或新增策略表实例（如新的 `const iems_soc_policy_t`），旧调用方行为零变化 | 既有产品测试 100% 不改断言全绿 + 新行为独立单测；禁止在 `domain/` 出现客户名/环境变量分支 |
| **L3 语义破坏变更** | 同一输入要求不同输出（如改写保护动作逻辑、计量口径） | **禁止原地改写旧函数！** 必须并行新增 `v2` 函数/策略对象并留 ADR；旧 `target` 继续绑定 `v1`，新 `target` 选用 `v2`。仅当单根仓库下**全部** `target` 完成迁移并验收后，再统一退役 `v1` | `v1` 与 `v2` 并行测试全部通过；退役 `v1` 走独立提交并确认 0 调用方 |

- **额外只读边界**：`components/edge_core/` 与 4 个受保护 `foundation/include/` 核心头受 `STRICT_CORE_GATE=1 ./scripts/check_core_readonly.sh` 锁死，不在普通二开可改范围内，确需改动必须走架构双签登记 `contracts/schema/core_readonly_whitelist.txt`。

---

## 5. 如何新增协议（如 DNP3、OPC-UA 增强、CANopen、自定义串口协议）

严格按 **两层正交拆分**，禁止把业务点表写进协议代码：

1. **纯无状态编解码层（Codec）**：
   - 职责：纯字节流 <-> 强类型 C 帧结构体，零 `<uv.h>`、零 `malloc`、零文件/网络 IO、零产品点位 ID。
   - **关键约束**：`foundation/include/` 已锁定 30 个核心头（`check_foundation_purity.py`），**不要为了新协议去撑大 `foundation/include/`**！新协议编解码器放 `foundation/src/protocol/<proto>_codec.c`（若需对外头文件，推荐在 `infra/drivers/io_drivers/codecs/` 或独立协议组件 `components/protocol_codecs/<proto>/` 维护，保持 `foundation/include/` 永久 30 头纯净）。
   - 必备验证：`tests/test_fuzz_<proto>.c`（模糊/畸形帧）+ `formal/cbmc/<proto>_decode.c`（边界无越界证明）+ 编解码往返单测。
   - 骨架生成：`python3 tools/scaffold.py protocol <name> --out .`（codec + `edge_driver_t` 驱动骨架 + 往返测试 + `component.meta`，生成即过协议 ID 隔离与组件元数据守卫）。

2. **薄有状态驱动层（Driver）**：
   - 位置：`infra/drivers/io_drivers/src/driver_<proto>.c`（新独立驱动组件可用 `infra/drivers/<proto>/`）。
   - 契约：实现统一 `const edge_driver_t` 虚表（`init`/`poll`/`write`/`destroy`），私有状态放调用方分配的 `alignas(max_align_t) priv[4096]`（零堆分配），仅依赖抽象传输口（UART/TCP/UDS/CAN）。
   - 装配：在需要该协议的 `targets/<p>/` 组合根调用 `driver_manager_register(&driver_<proto>)`；`driver_manager` 支持最多 `MAX_DRIVERS=32` 独立驱动，**零 `if/else` 协议分派膨胀**。
   - 协议 ID 铁律：`check_protocol_id_isolation.py` 强制寄存器号/OI/IOA/CAN-ID 只准出现在 `targets/<p>/mappings/`，绝不准硬编码进编解码器或驱动。

- **向后兼容保障**：纯增量注册；未注册该驱动的旧产品零代码改动、零链接膨胀。

---

## 6. 如何增加南向设备接入（新点表 / 新协议）

按现场最常见的两类情形区分：

### 情形 6A：已有协议 + 新设备/新厂商点表（占 90% 现场交付，如新品牌逆变器/PCS/BMS/电表）
- **理想终态（零 C 代码，纯数据驱动）**：
  1. **内置认证机型（编译期 `.rodata` 表）**：在 `targets/<p>/mappings/` 新增 **1 份声明式 YAML**（`.local/linux-x86_64/bin/hx`，`kind: edge_point_mapping`），声明协议寄存器/IOA、原始类型、量纲倍率/偏移、读写权限、映射到的规范点位名。
  2. 构建期由 `hx` 自动校验（拦截地址冲突、量纲非法、未知点位名、位宽错配）并生成只读 `.rodata` C 表；`hx schema verify --strict-stale` 保证生成头与 YAML 字节级一致。
  3. **现场免重编热接入（运行时配置）**：对于标准 Modbus/IEC104/645 通用设备，通过运维台 / `inventory` SQLite + 经边界 Schema 校验的 JSON/YAML 点表加载，直接接入新设备无需重编固件。
- **骨架生成**：`python3 tools/scaffold.py device-map <name> --out <dir>` 生成通过 `hx schema validate` 的 `targets/<name>/mappings/<name>_point_mapping.yaml`。
- **厂商 Profile（BMS/PCS/电表）**：`python3 tools/nd.py new profile <vendor>_<device> --device bms|pcs|meter` 在 `targets/iems/mappings/profiles/` 生成厂商点表 YAML（地址/量纲为 UNCHECKED 占位，按厂商手册填写后 `hx schema validate|gen|verify`）。仓内示例：`targets/iems/mappings/profiles/feilton_pcs.yaml`、`targets/iems/mappings/profiles/xiankong_pcs.yaml`、`targets/iems/mappings/profiles/example_bms.yaml`；2026-12-28 实测每份生成+校验+生成头+编译检查约 0.8–1.0s，改配置后重新校验+生成约 0.01s——配置档出货是分钟级以内，瓶颈只在手册点表本身。
- **已落地（W2-07 实测）**：
  - **DCU 已达标**：`W2-02` 把 514-OI 698 表全部迁到 `targets/dcu/mappings/dcu_698_registry.yaml` 由 `hx` 生成，新增 698 对象只改 YAML；`check_dcu_698_registry.py` 锁定。
  - **IEMS 已收敛**：`targets/iems/mappings/iems_modbus_mapping.yaml` 是 IEMS Modbus 家族点表的唯一来源（`handle` = tag id，`address` = 真实寄存器，`scale` = 量纲），`hx schema gen` 产出 `targets/iems/generated/iems_modbus_mapping_gen.h`，`targets/iems/app/iems_driver_adapter.c` 的点表由生成头驱动；`ci/scripts/check_iems_point_mapping.py` 同时校验 YAML→生成头字节一致，并把点模型/`s_iems_tag_metadata`/产品档 native→tag 翻译的 name/tag/dense 与 YAML 逐点对拍，任何一侧手改即红。
  - **hx 能力边界（工具实测）**：`kind: edge_point_mapping` 是单协议、每点必须有协议地址的映射表；`tag/dense/unit/min/max` 不是生成字段（YAML 中作为元数据保留并由上述守卫对拍），无寄存器点位（内部 ADC、系统健康点）不属于协议映射。新增协议映射照此模式各一份 YAML。

### 情形 6B：新协议 + 新南向设备
- 组合执行 **§5（新增 Codec + `edge_driver_t`）+ §6A（新增 1 份 `hx` YAML 点表 + `targets/<p>/` 注册驱动）**。
- 原有协议、原有设备点表、原有 `.eapp` 应用全部零改动、零回归。

---

## 7. 三个已落库的工程杠杆

1. **杠杆 1 — IEMS 点表 `hx` YAML 化（已落库）**：`targets/iems/mappings/iems_modbus_mapping.yaml` + `targets/iems/generated/` + `ci/scripts/check_iems_point_mapping.py`（LIVE + 反向夹具）。
2. **杠杆 2 — 一键脚手架 `tools/scaffold.py`（已落库）**：`python3 tools/scaffold.py {domain,target,protocol,device-map,eapp} <name> --out <dir>`；`python3 tools/scaffold.py --selftest` 在临时树中跑 `hx schema validate`、`check_iems_stdout_line_buffered.py`、`check_protocol_id_isolation.py`、`check_component_metadata.py`，全部绿才算过；已接入 `run_guard_selftest.py`。
3. **杠杆 3 — affected CI `ci/scripts/run_affected.py`（已落库）**：`python3 ci/scripts/run_affected.py --affected --base <ref> --build-dir build` 按真实构建图（Make 的 `link.txt`/`compiler_depend.make` 或 Ninja 的 `build.ninja`）做反向依赖闭包，只跑受影响的 ctest 与路径映射守卫；改动构建图本身（根 `CMakeLists.txt`、`cmake/`、`foundation/include/`、`product.yaml` 闭包、测试套件、CI workflow）时 fail-closed 跑全量。CI 的 PR fast tier 有一步只做选集审计（`--list-only`），全量仍是门禁，切换为只跑选集需另行决策。注意精度上限来自测试链接模型：`add_edge_test` 把共享库与 `iems_app_lib`/`dcu_app_lib` 链进每个测试，改核心库选集接近全量是图真相（实测 `domain/common` 162/171、`targets/iems/app/iems_node.c` 347/407）；叶子模块（如 `domain/dist_terminal`）选集为 1/407，厂商 Profile 改动选集为 0 个测试 + 1 个 `hx validate` 守卫。
4. **杠杆 4 — 向后兼容守卫 `ci/scripts/check_backward_compat.py`（已落库）**：
   - 锁定 `sdk/wit/app.v1.wit` 的 `package edgeos:app@1.0.0` 与 9 个 v1 导出；
   - 锁定每个 `products/*/product.yaml` 的 `schema_version` 属于冻结合集；
   - 禁止 `foundation/`、`domain/`、`components/`、`infra/` 出现 `#ifdef CUSTOMER_*` / `#if defined(CUSTOMER_*)` / `#ifdef CUSTOM_*`，从根上保卫"单根主干、零分叉"；
   - 正/反向夹具接入 `run_guard_selftest.py`，并随 `run_arch_gates.sh` 与 `ci.yml` 每次构建执行。

---

## 8. 新增任何二开前的 30 秒自检

```bash
python3 tools/nd.py --selftest                       # 脚手架模板本身可用（6 类）
python3 ci/scripts/run_affected.py --affected --base origin/main --build-dir build --list-only  # 本次改动选集
python3 ci/scripts/check_backward_compat.py --root . # 单根/冻结契约未被破坏
python3 ci/scripts/check_iems_point_mapping.py --root .  # 点表 YAML 与生成头/产品表无漂移
python3 ci/scripts/run_guard_selftest.py             # 全部架构守卫与反向夹具
```
