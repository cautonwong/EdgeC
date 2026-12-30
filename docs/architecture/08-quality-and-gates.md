# 08 质量门禁

状态：2026-12-30 复核（基线 `ec7050f6`）。本文描述当前实现。

## 1. 总览

质量系统分四层：

1. 测试：静态注册 **338 处 `add_edge_test` 调用 + 78 处 `add_test` 调用**（`tests/CMakeLists.txt` + `tests/suites/*.cmake`；全 `tests/` 树 grep `add_edge_test` 字样为 344 处，其中 2 处是 `tests/guards/fixtures` 夹具、4 处是宏定义/注释）；`tests/` 下 **439** 个 `test_*.c`（递归；顶层 406）；另有 Go 测试、前端 Playwright 与验收台架。（静态注册计数是 grep 口径，不是 `ctest` 实跑数；实跑数需构建后 `ctest -N`。）
2. 覆盖率：按目录的下限，只升不降。
3. 形式化：CBMC 有界证明与 TLA+ 不变量（`formal/manifest/` 三份分片）。
4. 守卫：架构、资源、协议、文档与 CI 一致性检查；登记在 `ci/scripts/run_guard_selftest.py` 的守卫有正反夹具与活树检查。

CI 入口是 `.github/workflows/ci.yml`。本地镜像入口是 `ci/scripts/run_arch_gates.sh <build> <base-ref>`，与 CI 的一致性由 `check_ci_gate_parity.py` 保证。

## 2. 测试

`tests/CMakeLists.txt` 为 166 行，注册拆到 `tests/suites/*.cmake`（8 个 suite 文件）。宏 `add_edge_test` 在 `tests/CMakeLists.txt:37`，统一链接一个大 start-group，设置 180 秒超时与 sanitizer 环境。当前静态注册计数为 338 处 `add_edge_test` 调用与 78 处 `add_test` 调用（2026-12-30 在 `tests/CMakeLists.txt` 与 `tests/suites/*.cmake` 按非注释调用行统计；全树 grep `add_edge_test` 为 344 处含夹具/宏定义/注释。非 ctest 实跑数）。

测试分类：

| 类别 | 规模与位置 | 说明 |
|---|---|---|
| C 单元测试 | `tests/` 下 439 个 `test_*.c`（顶层 406），其中顶层 368 个包含 cmocka | 主体 |
| 集成测试 | 5 个文件名带 `integration` 的用例，加配置加载与 mock 服务 | 链接真实组件 |
| 协议测试 | 按文件名匹配 dcu/dlt698/645/modbus/iec104 共 78 个（dcu 55、dlt698 8、645 4、modbus 7、iec104 4，命名可能重叠） | 覆盖 698/645/Modbus/IEC104 等 |
| 端到端 | `tests/e2e/app_platform_e2e.py` | 正常 ctest 排除，CI 单独以特权运行 |
| 模糊测试 | `fuzz/` 三个 harness | 当前 CI 执行固定种子回放（`fuzz_protocol_decoder` 3 个种子 + 固定 LCG 变异 20000 轮；`fuzz_cp56time` / `fuzz_simd_cdd` 各跑一次固定 seed）；`ENABLE_FUZZING` 的 libFuzzer 分支未在 CI 启用 |
| 守卫自测 | `ci/scripts/run_guard_selftest.py`；`TEST_MATRIX` 214 个条目，`LIVE_CHECK_SCRIPTS` 74 个脚本 | `tests/guards/fixtures/` 下 295 个夹具目录用于正反夹具 |
| 前端 | Playwright 四个工程：`real-iems`、iems、ai、dcu | `real-iems` 走真实栈；其余为开发态 mock |

前端端到端现状：`real-iems` 工程由 `acceptance/run_webui.sh` 拉起真实 `iems`/`dcu` 与真实 `edge-webd`，以 `EDGE_WEBUI_REAL=1` 运行 `web/tests/e2e/real_stack.spec.ts`；开发态 Playwright 工程仍使用 mock-server，但 CI 验收走真实栈（D-27 已修复）。

## 3. 覆盖率

`ci/scripts/check_coverage.py` 读取 lcov 结果并对 `ci/baseline/coverage_floor.txt` 比较。当前下限：

| 范围 | 下限 |
|---|---|
| 全部 | 74.5 |
| foundation | 65.0 |
| foundation/src/protocol | 78.0 |
| components/edge_core | 75.0 |
| components/edge_io | 95.1 |
| components/data_plane/stream_ring | 65.0 |
| components/edge_mgmt | 87.0 |
| infra | 66.5 |
| targets | 76.5 |
| targets/dcu | 88.5 |

下限只升不降。2026-12-03（W0-04）做过唯一一次诚实重标定：foundation 全部 `.c` 库直接插桩，foundation 口径从 236 行头文件变成真实 `.c` 行（实测 66.3%），不再只测 `edge_codec` 的 protocol 子集。baseline 文件里的注释记录了测量命令、日期与子进程 gcda 不稳定的原因，最近一次上调为 2026-12-16 的 `components/edge_io` 95.1 与 `targets/dcu` 88.5；改动下限要保留这些上下文。

## 4. 形式化

形式化清单在 `formal/manifest/iems.tsv`、`formal/manifest/dcu.tsv` 与 `formal/manifest/dist_terminal.tsv`，共 18 列，由 `formal_manifest.py` 校验 schema、路径与负例规则。owner 集为 `{iems, dcu, dist_terminal}`。

当前 manifest 摘要（以 manifest 实值为准）：

- IEMS（7 行）：`modbus_decode.c` 的 proof/cover/function（proof property_count=1136）、`Arbiter.tla`（state_count=84083）、`point_store_bounds.c` 的 proof/function（proof property_count=662）、`AppRegistryTx.tla`（state_count=44160466）。
- DCU（23 行）：8 proof / 8 cover / 7 function，覆盖 8 个 CBMC 工件（`dlt698_decode.c`、`dlt698_get_record.c`、`dlt698_encode_report.c`、`dlt698_encode_get_list.c`、`dlt698_encode_get_record.c`、`dlt698_encode_responses.c`、`dlt698_encode_get_list_multi.c`、`dlt698_encode_requests.c`）；各 proof 行的 property_count 以 manifest 为准（2952/2940/2934/3611/3631/3611/3600/3608）。
- dist_terminal（1 行）：`SboControl.tla`（state_count=175）。

已证明的内容：IEMS 的 Modbus RTU 解码（0 到 260 字节）与 TLA+ 仲裁器不变量；`point_store_bounds.c` 的有界点表读写与脏位/陈旧判定函数；`AppRegistryTx.tla` 的注册表事务模型；DCU 的 698 解码/GetRecord/REPORT/GetList/响应/请求编码有界证明与 `fcs_reject` 等 function 入口。

TLA+ 说明：`Arbiter.tla`、`AppRegistryTx.tla`、`SboControl.tla` 是**有界抽象模型**，不是生产实现等价证明；`check_formal_sync.py` 当前只校验 `covers` 中的文件/符号存在，不校验模型分支、常量或数据结构与生产代码一一对应。结论只覆盖模型常量声明的范围。

`ci/scripts/check_formal.sh` 校验清单、CBMC 版本与 SHA、TLC jar 的 SHA 与版本、Java 17，并按模式运行。`--strict` 把缺失工具变成失败。`check_formal_negative.sh` 跑清单声明的负例，例如删掉 `in->len < resp_len` 守卫或 TLC 不变量，断言证明变红；当前 runner 只检查负例日志文件存在（`-f`），不检查日志非空（`-s`）。`check_formal_sync.py` 检查覆盖符号存在、同步提交是祖先、每个受跟踪的 `formal/` 文件都已声明；当前 manifest 所有行 `sync` 均为 `ec7050f6f87a733eccca2bce1d20b6871813b355`。`covers` 文件在 sync 之后有改动默认只打印 warning，`--strict` 下作为错误失败（exit 1）；无“两个迭代周期后转硬失败”的周期计数逻辑，而 CI 的 `build-and-test`/`formal` job 与 `run_arch_gates.sh` 均使用 `--strict`。`check_formal_isolation.py` 禁止产品引用 `formal/`。PR 的 `run_formal` 由 `ci-plan` 计算：除 manifest 的 `covers` 路径外，还扫描 manifest 工件与 covers 源文件的直接 `#include`（存在的相对路径或 basename 匹配，不递归），入口文件不可读时 fail-closed 触发 formal job。

## 5. 变异守卫

`ci/scripts/run_mutation_guards.py` 读取 `ci/mutation_guards.tsv`。每条记录还原一个历史缺陷，重建，要求指定测试先红后绿。`--selftest` 证明守卫自身有效。这比普通回归测试强，因为它证明测试真的能抓住那个缺陷。

## 6. 架构与资源守卫

`ci/scripts/run_guard_selftest.py` 当前 `TEST_MATRIX` 有 214 个条目（每个带 `guard_name`/`script`），其中 `LIVE_CHECK_SCRIPTS` 列出 74 个脚本在真实仓库上运行。每个守卫要拒绝坏夹具、通过好夹具、在真实仓库上运行，并对 `ci/baseline/` 的只减账本检查。它由 ctest `test_ci_architecture_guards` 注册，CI 也运行。

守卫分组：

| 组 | 代表脚本 | 作用 |
|---|---|---|
| 构建 | `check_build_warnings.py`、`run_fanalyzer.py`、`check_build_freshness.py` | 警告、静态分析、构建目录新鲜度 |
| 组件 | `check_component_targets.sh`、`check_component_budgets.py`、`check_component_metadata.py` | 独立构建、RAM 预算、34 个 `component.meta` |
| 静态形状 | `check_caller_allocated_storage.py`、`check_public_structs.py`、`check_single_responsibility.py`、`check_open_closed_plugins.py` | 不透明指针、公共结构审计、文件与函数大小、表驱动分发 |
| 架构 | `check_architecture_graph.py`、`check_plane_isolation.py`、`check_component_boundary.py`、`check_composition_root.py`、`check_composition_root_budget.py` | 分层、边界、组合根排他 |
| 资源 | `check_no_dynamic_memory.py`、`check_stack_usage.py`、`check_resource_discipline.py` | 实时路径零堆分配、栈上限、资源账本（`resource_discipline.txt` 当前 `heap_calls=131`） |
| 协议 | `check_protocol_id_isolation.py`、`check_protocol_selection.py`、`check_dcu_698_catalog.py`、`check_iems_control_slave.py` | 协议 ID 归 targets、协议选择、698 目录一致性 |
| 覆盖率 | `check_coverage.py` | 目录下限 |
| 形式化 | `check_formal.sh`、`check_formal_negative.sh`、`check_formal_sync.py` | 证明与负例 |
| CI 一致性 | `check_ci_gate_parity.py`、`check_script_permissions.py`、`check_privileged_test_runs.py`、`check_codeowners.py`、`check_tsan_policy.py` | 本地与 CI 同步、CODEOWNERS 路径存在、TSan fail-closed 策略 |
| 发布包 | `check_package_contents.py` | TGZ/DEB 内容：私有运行库、systemd 单元、默认配置、许可证与 SBOM（CI package 矩阵 full 时运行） |
| 文档 | `check_doc_references.py` | 根文档、产品 CONTEXT、关键 README、`docs/adr`、`docs/architecture`、`docs/design/app-platform` 与 `docs/design/DCU_698_OBJECT_MODEL.md` 等 |

## 7. 缺口

| 编号 | 缺口 | 证据 |
|---|---|---|
| D-26 | 部分覆盖：文档门禁已覆盖根 README/QUALITY/CONTEXT/CONTEXT-MAP、`targets/dcu/CONTEXT.md`、`targets/iems/CONTEXT.md`、`formal/README.md`、`sdk/README.md`、`catalog/semantic-dict/README.md`、architecture/adr/app-platform 与 DCU 对象模型/发布清单；`docs/design` 其余文档、`docs/plans`、`docs/evidence` 等仍不在范围 | `ci/scripts/check_doc_references.py` |
| D-27 | 已修复（2026-12-04，W1-03）：CI 验收走真实 `iems`/`dcu` + `edge-webd`；开发态 mock 工程仍保留但不作为验收证据 | `acceptance/run_webui.sh`；`web/playwright.config.ts`；`web/tests/e2e/real_stack.spec.ts` |
| D-28 | 已修复（2026-12-03）：行号 SHA256 基线改为路径存在性 + 符号存在性校验；仍不校验被引行内容与相对简写 | `ci/scripts/check_doc_references.py` |
| D-29 | 多个账本与基线可能落后于树；`run_guard_selftest.py` 的 live 检查是主要防线 | `ci/baseline/` |
| D-50 | 已修复（2026-11-30，PLAT-01）：明文密钥门禁扫描 PEM 等扩展并识别私钥头 | `ci/scripts/check_plaintext_secrets.py`；`run_guard_selftest.py` 的 PEM 条目；live 扫描退出 0 |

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
