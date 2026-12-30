# 08 质量门禁

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。

## 1. 总览

质量系统分四层：

1. 测试：约 440 个 CTest 注册、Go 测试、前端 Playwright 与验收台架。
2. 覆盖率：按目录的下限，只升不降。
3. 形式化：CBMC 有界证明与 TLA+ 不变量。
4. 守卫：架构、资源、协议、文档与 CI 一致性检查，每个守卫都有正反夹具。

CI 入口是 `.github/workflows/ci.yml`。本地镜像入口是 `ci/scripts/run_arch_gates.sh <build> <base-ref>`，与 CI 的一致性由 `check_ci_gate_parity.py` 保证。

## 2. 测试

`tests/CMakeLists.txt` 是一个约 2300 行的单体注册文件。宏 `add_edge_test` 在 `tests/CMakeLists.txt:15`，统一链接一个大 start-group，设置 180 秒超时与 sanitizer 环境。注册文件里有 330 处 `add_edge_test` 与 85 处直接 `add_test`，静态注册 416 个。`ci/baseline/coverage_floor.txt` 记录的是 2026-11-28 的 380/380，已经落后于当前注册数。

测试分类：

| 类别 | 规模与位置 | 说明 |
|---|---|---|
| C 单元测试 | 431 个 `test_*.c`，376 个包含 cmocka | 主体 |
| 集成测试 | 5 个带 `integration` 的用例，加配置加载与 mock 服务 | 链接真实组件 |
| 协议测试 | 76 个匹配 dcu、dlt698、645、modbus、iec104 的用例 | 51 个 DCU，7 个 698/645，8 个 Modbus |
| 端到端 | `tests/e2e/app_platform_e2e.py` | 正常 ctest 排除，CI 单独以特权运行 |
| 模糊测试 | `fuzz/` 三个 harness | sanitizer 构建下用 libFuzzer，否则跑种子 |
| 守卫自测 | `ci/scripts/run_guard_selftest.py` 与 189 个夹具 | 证明守卫能红能绿 |
| 前端 | Playwright 三个项目：iems、ai、dcu | 启动 mock-server 与两个 Vite 服务 |

前端端到端有一个重要限制：它验证的是 Node mock-server，不是设备侧 C HTTP 服务（见 07 与 D-27）。绿色只证明 mock 的行为。

## 3. 覆盖率

`ci/scripts/check_coverage.py` 读取 lcov 结果并对 `ci/baseline/coverage_floor.txt` 比较。当前下限：

| 范围 | 下限 |
|---|---|
| 全部 | 74.5 |
| foundation | 65.0 |
| foundation/src/protocol | 78.0 |
| components/edge_core | 75.0 |
| components/edge_io | 60.0 |
| components/data_plane/stream_ring | 65.0 |
| components/edge_mgmt | 87.0 |
| adapters | 66.5 |
| cmd | 76.5 |
| targets/dcu/app | 86.8 |

下限只升不降。2026-12-03（W0-04）做过唯一一次诚实重标定：foundation 全部 `.c`
库直接插桩，foundation 口径从 236 行头文件变成真实 `.c` 行（实测 66.3%），
不再只测 `edge_codec` 的 protocol 子集。baseline 文件里的注释记录了测量命令、
日期与子进程 gcda 不稳定的原因，改动下限要保留这些上下文。

## 4. 形式化

形式化清单在 `formal/manifest/iems.tsv` 与 `formal/manifest/dcu.tsv`，共 18 列，由 `formal_manifest.py` 校验 schema、路径与负例规则。

已证明的内容：

- IEMS：CBMC 有界验证 Modbus RTU 解码（0 到 260 字节、缓冲区内、返回码 `{0,1,-1,-2}`、CRC 拒绝）；TLA+ 验证仲裁器不变量 `NoDoubleSettle`、`NoDispatchWhileOwner`、`NoDispatchInRecovery`、`LateResponseNotAssignedToNext`（`arbiter.c` 与 `master_engine.c`）。
- DCU：20 条 CBMC 记录，覆盖 7 个工件，包括 698 解码、GetRecord、REPORT 编码、GetList、GetList 多对象、GetRecord 编码与响应编码（`components/dlt698_codec/src/dlt698_codec.c`）。

`ci/scripts/check_formal.sh` 校验清单、CBMC 版本与 SHA、TLC jar 的 SHA 与版本、Java 17，并按模式运行。`--strict` 把缺失工具变成失败。`check_formal_negative.sh` 跑清单声明的负例，例如删掉 `in->len < resp_len` 守卫或 TLC 不变量，断言证明变红。`check_formal_sync.py` 检查覆盖符号存在、同步提交是祖先、每个受跟踪的 `formal/` 文件都已声明。`check_formal_isolation.py` 禁止产品引用 `formal/`。

## 5. 变异守卫

`ci/scripts/run_mutation_guards.py` 读取 `ci/mutation_guards.tsv`。每条记录还原一个历史缺陷，重建，要求指定测试先红后绿。`--selftest` 证明守卫自身有效。这比普通回归测试强，因为它证明测试真的能抓住那个缺陷。

## 6. 架构与资源守卫

`ci/scripts/run_guard_selftest.py` 当前注册 137 个 script 条目。每个守卫要拒绝坏夹具、通过好夹具、在真实仓库上运行，并对 `ci/baseline/` 的只减账本检查。它由 ctest `test_ci_architecture_guards` 注册（`tests/CMakeLists.txt:1992`），CI 也运行。

守卫分组：

| 组 | 代表脚本 | 作用 |
|---|---|---|
| 构建 | `check_build_warnings.py`、`run_fanalyzer.py`、`check_build_freshness.py` | 警告、静态分析、构建目录新鲜度 |
| 组件 | `check_component_targets.sh`、`check_component_budgets.py`、`check_component_metadata.py` | 独立构建、RAM 预算、27 个 `component.meta` |
| 静态形状 | `check_caller_allocated_storage.py`、`check_public_structs.py`、`check_single_responsibility.py`、`check_open_closed_plugins.py` | 不透明指针、公共结构审计、文件与函数大小、表驱动分发 |
| 架构 | `check_architecture_graph.py`、`check_plane_isolation.py`、`check_component_boundary.py`、`check_composition_root.py`、`check_composition_root_budget.py` | 分层、边界、组合根排他 |
| 资源 | `check_no_dynamic_memory.py`、`check_stack_usage.py`、`check_resource_discipline.py` | 实时路径零堆分配、栈上限、资源账本 |
| 协议 | `check_protocol_id_isolation.py`、`check_protocol_selection.py`、`check_dcu_698_catalog.py`、`check_iems_control_slave.py` | 协议 ID 归 cmd、协议选择、698 目录一致性 |
| 覆盖率 | `check_coverage.py` | 目录下限 |
| 形式化 | `check_formal.sh`、`check_formal_negative.sh`、`check_formal_sync.py` | 证明与负例 |
| CI 一致性 | `check_ci_gate_parity.py`、`check_script_permissions.py`、`check_privileged_test_runs.py` | 本地与 CI 同步 |
| 文档 | `check_doc_references.py` | 仅检查 `docs/design/DCU_698_OBJECT_MODEL.md` |

## 7. 缺口

| 编号 | 缺口 | 证据 |
|---|---|---|
| D-26 | 文档门禁只检查一篇文档；其余受跟踪文档不受检查 | `ci/scripts/check_doc_references.py:12` |
| D-27 | 前端 E2E 只证明 mock-server，不证明设备 HTTP | `web/mock-server/server.mjs`；`web/playwright.config.ts:13-24` |
| D-28 | 文档引用检查有双层缺口。仓库门禁只覆盖一篇文档（`ci/scripts/check_doc_references.py:12`），且只校验路径存在与 `dcu_*` 符号存在（`:42-63`）；本次临时检查器只校验文件存在与行号边界，不校验被引行内容。多轮复核发现多处指针错位与证据表述问题 | `ci/scripts/check_doc_references.py:12`、`:42-63`；`.audit/architecture-run.tsv` 的 review 行 |
| D-29 | 多个账本与基线可能落后于树；`run_guard_selftest.py` 的 live 检查是主要防线 | `ci/baseline/` |
| D-30 | `build.sh:55` 调用的 tag 一致性检查依赖已不存在生成物，空跑通过 | `scripts/check_tag_consistency.sh:22-73`；`build.sh:55` |
| D-50 | 明文密钥门禁不扫描 PEM 等非选定扩展；仓库私钥未被拦截 | `ci/scripts/check_plaintext_secrets.py:15-17`；live 扫描 658 文件退出 0 |

符号级链接断言已落地：`ci/scripts/check_product_symbol_isolation.py` 用 `nm` 证明 DCU、IEMS 的二进制不含 CCSDS、HL7 FHIR、ECG、康复、SmartBox、重复 WASM 运行时符号，也不含对方产品符号（W0-02；正反夹具在 `run_guard_selftest.py`）。认证边界按链进去的代码算，不按目录声明算（D-58、D-59）。

## 8. 本地命令

```bash
# 全量 CTest
ctest --test-dir build --output-on-failure

# 架构与反熵门禁（全量构建后只跑一次；FORMAL_OUT_DIR 必须指向仓库外的日志目录）
FORMAL_OUT_DIR=/home/power/worktrees/logs/formal-arch ./ci/scripts/run_arch_gates.sh /tmp/edgec-build/<task> "$(git merge-base HEAD origin/main)"

# 守卫自测
python3 ci/scripts/run_guard_selftest.py --root . --build build

# 形式化
FORMAL_OUT_DIR=/home/power/worktrees/logs/formal-run ./ci/scripts/check_formal.sh --strict
FORMAL_OUT_DIR=/home/power/worktrees/logs/formal-run ./ci/scripts/check_formal_negative.sh --strict

# 变异守卫
python3 ci/scripts/run_mutation_guards.py --root . --selftest

# Go 与 Web
(cd go && go test ./...)
(cd web && npm test)
```

## 9. 相关文档

- 质量宣言：`QUALITY.md`
- 流程与规则：`AGENTS.md`
- 覆盖率基线：`ci/baseline/coverage_floor.txt`
- 形式化清单：`formal/manifest/`
- 守卫注册：`ci/scripts/run_guard_selftest.py`
