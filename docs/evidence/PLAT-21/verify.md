# PLAT-21 验证证据：HEAD 树完整性守卫（防稀疏 worktree 残缺提交）

- 基线：`main@bf13eb59`，评审时按要求 merge `d498abd9`（merge 提交 `9de9aadf`，未 rebase；合并树 5840 路径，顶层 `cmd/modules/foundation/adapters/tests/ci/docs/contracts` 齐全）
- 分支：`plat/plat-21-head-tree`（worktree `/home/power/worktrees/plat-21-head-tree`）
- 结论：新增 `check_head_tree_completeness.py`；真实树 `--root .` rc=0（5797 路径）；`--selftest` 5 个内存用例全部符合预期；历史坏例 d6d6f0ed（树 1 个文件）喂入判定函数被拒；接入 selftest live/复放、`run_arch_gates.sh`、CI 构建前步骤与架构门禁步骤，`check_ci_gate_parity.py` rc=0。未建 build（纯 Python）。

## 1. 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | HEAD 树必须包含 AGENTS.md、`cmd modules foundation adapters tests ci docs contracts` 每目录非空、总路径数 ≥5000（事故恢复时主树 5797）。事故根因：`git worktree add --no-checkout` + sparse 的 index 只含稀疏路径，从中提交会记录残缺树（d6d6f0ed/c87e5943 只有 AGENTS.md，合并后 main 删 5797 文件）；禁止再用该方式提交。 |
| 不变量 | 判定只用内存路径列表，不建临时仓库、不写 /tmp；live 只读 `git ls-tree -r --name-only HEAD`，不改工作树；不放松既有门禁；不跑构建。 |
| 可观测输出 | live 的路径计数与缺失项；selftest 每个用例的 PASS/FAIL 与拒绝原因；selftest 中 `LIVE_PASS` 与 `LIVE_SELFTEST_PASS`；CI parity 输出。 |
| 验收判据 | live rc=0；`--selftest` rc=0（只有 AGENTS.md、缺 modules、单文件、4999 文件全拒；完整树通过）；全量 `run_guard_selftest.py` rc=0 且含该守卫的 live 与复放；`check_ci_gate_parity.py` rc=0；`git status` 提交后为空。 |
| 非目标 | 不检查 index/工作树（只认 HEAD 提交）；不自动修复残缺树；不动态发现目录（目录清单为常量）；不减低既有门禁阈值。 |

## 2. 变更（file:line）

- `ci/scripts/check_head_tree_completeness.py`（新增）：
  - `MIN_FILES = 5000`（:27，注释写明主树 5797 且“低于此数需评审修改”）、`REQUIRED_FILES`/`REQUIRED_DIRS`（:28-29）；
  - `_violations()`（:33）：AGENTS.md、每目录非空、总路径数下限；
  - `_head_paths()`（:47）：`git -C <root> ls-tree -r --name-only HEAD`；
  - `_selftest()`：内存正反例（完整树、只有 AGENTS.md、缺 modules/、单未知文件、4999 路径）；
  - `main()`：`--root` live 与 `--selftest` 两种模式。
- `ci/scripts/run_guard_selftest.py`：
  - live 列表新增 `check_head_tree_completeness.py`（:2160）；
  - 新增 `--selftest` 复放块（:2199-2209），照 `check_iems_strategy_classification.py` 模式，失败即 `LIVE_SELFTEST_FAIL`。
- `ci/scripts/run_arch_gates.sh:13`：作为第一个门禁调用（在 build 相关检查前；无需 build 目录即可运行）。
- `.github/workflows/ci.yml`：
  - `:68-72` 新增独立步骤 “Verify HEAD Tree Completeness”，在 “Configure & Build” 之前、对所有 matrix 配置执行；
  - `:192` 架构门禁步骤首行加入同一调用，与 `run_arch_gates.sh` 保持 `check_ci_gate_parity.py` 要求的逐行一致（22 arch gates）。
- 说明：CI 两处调用刻意保留——构建前步骤负责快速失败，架构门禁步骤是 parity 比较的对象；两者都是同一个纯本地 git 调用。
- `AGENTS.md` “规则 → 执行者”表新增一行：禁止在 `--no-checkout`/稀疏 worktree 中提交，执行者为该守卫；其余存储/窗口/合入门禁原文保持 main 版本。
- 合并 `d498abd9` 时 `ci/baseline/doc_ref_content.tsv` 冲突按“取 main 侧后用 `--update-baseline` 重生成”处理；重生成后相对 main 侧只差 D-02 引用 `.github/workflows/ci.yml:328 → :335`（合并后 `ENABLE_WEB_BUILD` 的实际行号，哈希不变）。

## 3. 命令与原始输出

### 3.1 live

```text
$ python3 ci/scripts/check_head_tree_completeness.py --root .
✅ [HEAD_TREE] HEAD tree has 5797 path(s); AGENTS.md and all required directories are present.
live_rc=0
```

### 3.2 --selftest 正反例

```text
$ python3 ci/scripts/check_head_tree_completeness.py --selftest
  ✅ [SELFTEST_PASS] complete tree: passed
  ✅ [SELFTEST_PASS] only AGENTS.md (d6d6f0ed shape): rejected: required directory `cmd/` has no files
  ✅ [SELFTEST_PASS] required directory missing (modules/): rejected: required directory `modules/` has no files
  ✅ [SELFTEST_PASS] single unknown path: rejected: missing required file `AGENTS.md`
  ✅ [SELFTEST_PASS] 4999 paths: rejected: only 4999 path(s) in the tree; minimum is 5000
selftest_rc=0
```

### 3.3 历史坏例 d6d6f0ed（不 checkout）

```text
$ git ls-tree -r d6d6f0ed --name-only | wc -l
1
$ git ls-tree -r d6d6f0ed --name-only | python3 -c "…import check_head_tree_completeness…"
paths: 1
  - required directory `cmd/` has no files
  - required directory `modules/` has no files
  - required directory `foundation/` has no files
  - required directory `adapters/` has no files
  - required directory `tests/` has no files
  - required directory `ci/` has no files
  - required directory `docs/` has no files
  - required directory `contracts/` has no files
  - only 1 path(s) in the tree; minimum is 5000
```

该提交只含 AGENTS.md，判定函数拒绝；`git show --stat d6d6f0ed` 同时显示它把 `.clang-format`、`.github/*` 等大量文件记为删除（典型的残缺树提交形状）。

### 3.3b git 调用失败分支（非仓库根，无临时仓库）

`--selftest` 按 verifier 要求只用内存列表（不建临时 git 仓库、不写 /tmp）；`_head_paths` 的 git 失败分支用非仓库根实测覆盖，无需临时目录：

```text
$ python3 ci/scripts/check_head_tree_completeness.py --root /home/edge
❌ [HEAD_TREE] cannot read HEAD tree: fatal: not a git repository (or any of the parent directories): .git
nongit_rc=1
```

### 3.4 CI parity

```text
$ python3 ci/scripts/check_ci_gate_parity.py --root .
✅ [CI_GATE_PARITY] local runner matches CI (22 arch gates, 4 formal gates)
parity_rc=0
```

### 3.5 全量 guard selftest（合并后）

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [LIVE_PASS] check_head_tree_completeness.py
  ✅ [LIVE_PASS] check_no_edge_io_tombstones.py
  ✅ [LIVE_SELFTEST_PASS] check_head_tree_completeness.py --selftest
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_rc=0（412 条 [PASS]/LIVE_PASS）
```

合并前在本 worktree 的三次尝试受宿主负载影响（第 1 次 351/351 反驳用例全过、仅 live 段因 `ci.yml` 行号漂移报红，已修；第 2 次一个 fixture 子进程遇瞬时 `ENOMEM`；第 3 次被外部信号终止，exit 144、无失败输出）。merge `d498abd9` 后于低负载下重跑，全绿。

## 4. 残余与限制

1. 阈值 5000 与当前 5797 之间有 797 的余量：真实删除超过约 800 个文件且未被目录检查发现时才可能漏报；目录非空检查只保证顶层目录存在。`MIN_FILES` 注释已写明“低于此数需评审修改”。
2. 只校验 HEAD 提交树，不校验 index/工作树；事故的提交行为本身靠注释与流程约束禁止，脚本不能阻止 `--no-checkout` 方式提交。
3. `--selftest` 是内存路径列表，不覆盖 git 调用失败分支；该分支用非仓库根实测覆盖（3.3b，rc=1）。按 verifier 要求不建临时 git 仓库、不写 /tmp，因此没有真实仓库集成用例。
4. 必需目录清单为常量；新增顶级目录不会自动纳入，需人工更新 `REQUIRED_DIRS`。
