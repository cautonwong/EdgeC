# EdgeOS & EdgeC 生产级软件质量宣言 (QUALITY.md)

本文档是 **EdgeOS & EdgeC** 工业边缘操作系统的生产级软件质量声明，深度借鉴国际顶级开源通信中间件 **eprosima Fast-DDS** 与 **ROS 2 REP-2004 Quality Level 1** 严苛认证标准，结合工控储能行业高可靠性与硬实时要求制定。文中数字为 2026-12-30 对当前树的复核值；易变数字以对应脚本/账本/构建输出为准。

---

## 1. 版本控制与稳定性政策 (Version Policy)

### 1.1 语义化版本 (SemVer)
- EdgeOS / EdgeC 严格遵循 [Semantic Versioning 2.0.0](https://semver.org/) 规范；
- 主版本号（Major）：仅允许在架构大版本升级时进行破坏性改动；
- 次版本号（Minor）：向后兼容的功能新增与非破坏性契约扩展；
- 修订版本号（Patch）：向后兼容的缺陷修复与安全性加固。

### 1.2 公共 API 稳定性
- 公共 API 位于各组件自身的 `include/` 与 `foundation/include/`；
- **不透明指针物理封装 (Opaque Encapsulation)**：核心聚合根公开头仅暴露前置声明句柄，通过 `*_storage_t` 与 `*_create_in` 暴露内存契约，避免 ABI 破坏。

---

## 2. 变更控制与门禁流程 (Change Control Process)

### 2.1 变更申请 (Pull Requests Only)
- 任何功能新增、算法重构或缺陷修复必须通过独立 GitHub Pull Request 提交；
- 严禁直接向 `main` 主干分支推送未经审查的代码。

### 2.2 对抗式同行评审 (Adversarial Gatekeeper Review)
- 所有 PR 必须经过架构守卫（Gatekeeper）的对抗式独立复现与审查；
- 必须遵循“无失败测试不修复 (Reproduce Before Fix)”原则。

### 2.3 CI 自动化全量红线拦截
每个 PR 必须 100% 自动化通过 CI 质量门禁。下表是早期列出的 11 个架构/边界守卫子集（完整守卫集为 `ci/scripts/check_*.py` 共 91 个，另有 3 个 `check_*.sh`）；每个守卫既跑正反夹具，也登记了活树检查（见 `ci/scripts/run_guard_selftest.py` 的 `TEST_MATRIX` 与 `LIVE_CHECK_SCRIPTS`）。当前 `ci/baseline/check_*.txt` 账本均为空、`ci/baseline/limits.txt` 上限全为 0，因此下列守卫当前均为 0 违规：

| 守卫 | 规则 | 当前状态 |
| :--- | :--- | :--- |
| `check_plane_isolation.py` | 层依赖方向与消费者头文件所有权（路径规则 + `CROSS_CONTEXT`） | **0 违规**（账本空；上限 0） |
| `check_aggregate_boundary.py` | 聚合根不透明 + 禁止跨模块访问内部字段 | **0 违规**（账本空；上限 0） |
| `check_composition_root.py` | 装配入口排他（`ci/baseline/architecture_graph.json` 的 `composition_roots`） | **0 违规**（账本空；上限 0） |
| `check_caller_allocated_storage.py` | 存储对齐 + `_Static_assert` + 放置构造器零堆分配 | **0 违规** |
| `check_no_dynamic_memory.py` | 执行路径（`*_proc` / `*_step` / `*_run` / …）零堆分配 | **0 违规**（账本空；上限 0） |
| `check_stack_usage.py` | 自动变量缓冲区 ≤ 512 B | **0 违规**（账本空；上限 0） |
| `check_open_closed_plugins.py` | 禁止 `switch` / `strcmp` 巨型分发 | **0 违规**（账本空；上限 0） |
| `check_single_responsibility.py` | 文件 ≤ 1500 行，函数 ≤ 200 行 | **0 违规** |
| `check_app_isolation.py` | 算法层不得触达 RTOS 内部 | **0 违规** |
| `check_dependencies.py` | 第三方依赖 40 位 SHA 锁定 | **0 违规** |
| `check_exemptions.py` | `ci/exemptions.json` 的 `exemptions` 数组为空 | **0 违规** |

另有：
1. **全量 C 单元测试**：`tests/` 下有 **439** 个 `test_*.c`（递归计数；顶层 406）；静态注册口径：`tests/CMakeLists.txt` + `tests/suites/*.cmake` 中 `add_edge_test` 调用 **338 处**、`add_test` 调用 **78 处**（对全 `tests/` 树 grep `add_edge_test` 字样为 344 处，其中 2 处是 `tests/guards/fixtures` 夹具、4 处是宏定义/注释）。以上均为**静态注册计数，不是 `ctest` 实跑数**，实跑数需构建后 `ctest -N`。覆盖目标仍为 100% Green。
2. **门禁正反自测**（`ci/scripts/run_guard_selftest.py`）：`TEST_MATRIX` 有 **214 个条目**（按定义块中每个带 `guard_name`/`script` 的字典条目计）；`LIVE_CHECK_SCRIPTS` 列出 **74 个脚本**做活树扫描。计数口径说明：`guard_name` 字样在脚本中共 223 处，包含条目外的校验/错误信息，**不是断言数，也不是条目数**。
3. **裁剪构建矩阵**：`CONFIG_EDGE_INFRA_DDS=n` / `CONFIG_EDGE_INFRA_MQTT=n` 必须可链接 (#416)。

#### 跟踪债务的记账方式 (Shrink-only ledger)
`ci/baseline/<guard>.txt` 是**唯一**的守卫违规账本来源，格式 `<path>|<RULE_ID>|<scope>|<owning-issue>`：
- 守卫发现账本中不存在的违规 → 失败（新增债务必须当 PR 修掉，或显式加账并说明问题）；
- 账本条目不再复现 → 告警，要求 `--update-baseline` 把账本向下收；
- 账本条目必须挂 issue，不允许匿名豁免。

当前 `ci/baseline/check_*.txt` 账本条目数均为 **0**（文件仅有注释），`ci/baseline/limits.txt` 中各守卫上限均为 **0**。账本只允许缩小。

---

## 3. 架构原则与物理真实性 (Architectural Pillars)

### 3.1 消费者定义接口 (Consumer-Defined Ports)
- 领域与控制层（Consumer）定义抽象操作表（Ops/Callbacks），底层硬件驱动（Producer）向其适配，严禁业务层反向依赖底层传输驱动。
- 由 `check_plane_isolation.py` 的 `CROSS_CONTEXT` 规则强制：模块只能包含自己拥有的头文件，或 `ci/baseline/architecture_graph.json` / 守卫内 `MODULE_ALLOWED` 白名单内的上层头文件；`check_foundation_purity.py` 固定 `foundation/include/` 允许集，业务/组件端口头归属消费者 `include/`。

### 3.2 聚合根不透明物理封装 (Aggregate Root Opaque Encapsulation)
- 公共头文件严禁暴露聚合根状态结构体字段；
- 外部使用统一遵循 **Caller-Allocated Storage** 模式，实现 0 堆内存碎片。
- 由 `check_aggregate_boundary.py` 强制：`OPAQUE_ROOT` 从结构体形状自动识别聚合根（不依赖硬编码类型名），`FIELD_ACCESS` 按类型解析拦截 `X->内部字段`。
- **当前状态**：`datahub_t` 在 `components/edge_core/include/datahub_ops.h` 仅前置声明，结构体在 `components/edge_core/src/datahub_priv.h`；`stream_engine_t` 在 `components/data_plane/stream_ring/include/stream_engine.h` 仅前置声明，结构体在 `components/data_plane/stream_ring/src/stream_engine_priv.h`；原 `datahub_router_t` 已不存在。账本无剩余债务。

### 3.3 组合根与零动态内存 (Composition Root & Zero-Alloc)
- 仅允许在 `targets/common/assembly/`（`edge_bootstrap` 组件元数据位于 `targets/common/assembly/component.meta`）与 `ci/baseline/architecture_graph.json` 的 `composition_roots` 列出的产品入口执行装配；
- `check_exemptions.py` 只校验 `ci/exemptions.json` 的 `exemptions` 数组为空（当前 0 条）；它**不**检查各守卫内的硬编码白名单（例如 `check_foundation_purity.py` 的 `ALLOWED`、`check_plane_isolation.py` 的 `MODULE_ALLOWED`）或 `ci/baseline/` 账本。这些豁免分别由对应守卫、正反夹具、只减账本与人工 review 约束，不得将 `check_exemptions.py` 误认为豁免集中化门禁。

---

## 4. 测试与验证体系 (Testing & Quality Gates)

```
                            EdgeOS 测试金字塔
    ┌────────────────────────────────────────────────────────┐
    │ 1. 契约与模糊测试 (Fuzzing / Contract Verification)     │
    │ 2. 端到端物理仿真 (OMNIS Matrix Simulation)           │
    │ 3. 确定性实时死线测试 (Realtime Deadline & Circuit Breaker)│
    │ 4. 动态防御矩阵 (ASAN / TSAN / UBSAN Sanitizers)       │
    │ 5. 单元测试与微基准 (439 个 test_*.c，95%+ Coverage Goal)│
    └────────────────────────────────────────────────────────┘
```

### 4.1 动态防御矩阵 (Sanitizers)
- **ASAN (AddressSanitizer)**：自动检测堆栈越界与悬垂指针；
- **UBSAN (UndefinedBehaviorSanitizer)**：检测浮点除零、严格边界溢出与未对齐指针访问；
- **TSAN (ThreadSanitizer)**：拦截多线程共享状态竞争与死锁隐患；`ci/scripts/check_tsan_policy.py` 强制默认 fail-closed（`halt_on_error=1:exitcode=66` 与 `ci/tsan.supp`），fail-open 仅限登记在 `EXEMPT_TESTS` 的具名测试。

### 4.2 确定性实时性保障
- 当前仓内**没有** AEP-720 死线监控器的生产实现或调用者：仅 `components/data_plane/stream_ring/include/edge_tensor_pipeline.h` 有 `wcet_limit_us` 字段，`tests/test_cdd_tensor_schema.c` 有常量测试，`tests/suites/core.cmake` 注释提及 AEP-720。不得据此宣称关键任务已配置 AEP-720 监控器与 WCET 统计。
- 控制线程的确定性约束（禁止阻塞/优先级反转）仍是目标要求，由各模块 review 与运行时测试跟踪，不以未落地的监控器声称已覆盖。

---

## 5. 依赖声明与隔离 (Dependencies)

| 依赖库 | 类别 | 质量要求与隔离策略 |
| :--- | :--- | :--- |
| `libuv` | 事件循环与异步 I/O | 主要封装于 `infra/` 适配层；`check_public_uv_boundary.py` 禁止 PUBLIC/include 边界泄漏与产品 PUBLIC 链接。现状：`components/` 下 34 个文件（26 `.c` + 8 `.h`）私有包含 `<uv.h>`，属待收敛缺口；`domain/`、`foundation/` 为 0 |
| `cJSON` / `QuickJS` | 配置与脚本运行时 | 隔离在使用方组件（如 `components/edge_mgmt/`、`components/data_plane/stream_ring/`） |
| `CycloneDDS` / `PahoMQTT` | 工业总线与遥测 | 通过消费者端口/后端虚表注入；DDS 后端可选编译时回退 SHM 并告警 |
| `SQLite3` | 边缘持久化 | 不只是审计与配置：遥测/事件落盘、流结果持久化、应用治理/授权/配额/点位与 SnF 等均走 SQLite（见 `infra/storage/sqlite_adapters/`、`infra/storage/edge_infra_storage/sqlite_service.c`、`targets/dcu/app/dcu_storage.c`、`components/data_plane/stream_ring/src/standard_stages.c`）；实时最新值在进程内 `point_store`，跨进程事件环为 memfd ring |

---

_EdgeOS Quality Declaration - Aligned with Fast-DDS REP-2004 Level 1 Standards_
