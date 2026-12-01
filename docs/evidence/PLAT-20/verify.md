# PLAT-20 验证证据：文档引用守卫的路径逃逸与 EXEMPT 引用白名单

- 基线：`main@6a11309b`（PLAT-19 合入后的 main；本单元同时修复了该基线上已变红的 D-28 内容引用）
- 分支：`plat/plat-20-doc-ref-exempt`（worktree `/tmp/edgec-plat-20/wt`）
- 结论：`check_doc_ref_content.py` 拒绝归一化后逃出仓库根的引用（默认与 `--update-baseline` 均 rc=1，且不写基线）；EXEMPT 行引用改为显式白名单（`ci/baseline/doc_ref_content_exempt.tsv`，30 条），未登记/陈旧均 rc=1。真实树 rc=0，selftest rc=0（349 PASS），doc gate rc=0。未跑构建。

## 1. 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 文档引用的路径必须是相对路径，normpath/realpath 后仍位于仓库根内；EXEMPT 行（目标态/计划等）跳过内容校验，但其 `path:line` 引用必须逐条登记在独立白名单中，未登记或白名单条目已无对应引用均失败。 |
| 不变量 | 不改变非 EXEMPT 引用的既有内容基线语义；EXEMPT 判定口径与 `check_doc_references.py` 完全一致；白名单只存 token+line，不含内容哈希；不放松既有断言；不跑构建。 |
| 可观测输出 | 守卫 rc 与错误串：`escapes the repository root`、`exempt reference ... is not registered in <白名单>`、`stale exempt whitelist entry`；基线/白名单行数；selftest 正反断言。 |
| 验收判据 | 真实树默认检查 rc=0；相对逃逸引用在默认与 `--update-baseline` 模式均 rc=1 且不产生/不写入基线；未登记与 stale 夹具各 rc=1，已登记夹具（good）rc=0；`run_guard_selftest.py` rc=0；`check_doc_references.py` rc=0；`git status` 提交后为空。 |
| 非目标 | 不校验 EXEMPT 行被引内容（目标可能不存在）；不改 `check_doc_references.py`；不消解基线上的 doc 来源（同一 token+line 仍只记一次）；不跑全量构建。 |

## 2. 变更（file:line）

- `ci/scripts/check_doc_ref_content.py`
  - `EXEMPT_BASELINE`（:28）：新增白名单路径 `ci/baseline/doc_ref_content_exempt.tsv`；
  - `_inside_root()`（:46）：token 非绝对且 realpath 后 commonpath 仍在 root 内（含符号链接逃逸）；
  - `_references()`（:58）：返回 `(refs, exempt_refs)` 两个字典，EXEMPT 行引用不再丢弃而是单独收集；
  - `_load_exempt_baseline()` / `_write_exempt_baseline()`（:134、:162）：2 列 TSV（token、line），重复与非整数行报错；
  - `--update-exempt-baseline`（:173、:203-218）：按当前 EXEMPT 行引用重写排序白名单；
  - 默认检查（:225、:251-261）：普通引用与 EXEMPT 引用先做逃逸校验；EXEMPT 引用未登记/白名单陈旧报错；`--update-baseline` 分支（:191）同样先校验逃逸。
- `ci/baseline/doc_ref_content_exempt.tsv`（新增，30 行）：现有 EXEMPT 行引用的逐条初始白名单（26 处引用展开区间端点后 30 个 token+line）。
- `ci/baseline/doc_ref_content.tsv`：`run_guard_selftest.py` 的 D-28 夹具登记引用机械漂移后重新生成（966/997 → 1030/1061，内容同构，仅行号移动）。
- `docs/architecture/00-debt-register.md:100`：D-28 行夹具登记引用机械修正 `run_guard_selftest.py:966-997` → `:1030-1061`（PLAT-19 在 selftest 中插入 6 组条目导致行号漂移，基线上该守卫已因此变红；见 3.3）。
- `ci/scripts/run_guard_selftest.py:567、:575`：新增 2 组 `check_doc_ref_content.py` 正反用例（exempt unregistered、exempt stale）。
- 夹具：
  - `tests/guards/fixtures/good_doc_ref_content/`：扩展一条 EXEMPT 引用并新增已登记白名单（即“已登记”绿例）；
  - `tests/guards/fixtures/bad_doc_ref_content_exempt_unregistered/`：同引用、无白名单；
  - `tests/guards/fixtures/bad_doc_ref_content_exempt_stale/`：白名单含一条已无对应引用的条目。

## 3. 命令与原始输出

### 3.1 路径逃逸（默认与 --update-baseline）

临时根中放置引用 `docs/../../../../tmp/.../outside.txt:1`（normpath 为 `../../../tmp/...`）：

```text
$ python3 ci/scripts/check_doc_ref_content.py --root /tmp/edgec-plat-20/esc --update-baseline
❌ [DOC_REF_CONTENT] docs/architecture/x.md:1: `../../../tmp/edgec-plat-20/outside.txt:1` escapes the repository root
update_rc=1
$ python3 ci/scripts/check_doc_ref_content.py --root /tmp/edgec-plat-20/esc
❌ [DOC_REF_CONTENT] 1 violation(s):
  - docs/architecture/x.md:1: `../../../tmp/edgec-plat-20/outside.txt:1` escapes the repository root
check_rc=1
$ ls /tmp/edgec-plat-20/esc/ci/baseline/    # 空：不写基线
```

### 3.2 EXEMPT 白名单夹具

```text
$ … --root tests/guards/fixtures/good_doc_ref_content
✅ [DOC_REF_CONTENT] 3 reference(s) match the baseline content            # rc=0；EXEMPT 引用已登记
$ … --root tests/guards/fixtures/bad_doc_ref_content_exempt_unregistered
❌ [DOC_REF_CONTENT] 1 violation(s):
  - docs/architecture/fixture.md:4: exempt reference `cmd/demo/ref.c:3` is not registered in ci/baseline/doc_ref_content_exempt.tsv; review and run --update-exempt-baseline
rc=1
$ … --root tests/guards/fixtures/bad_doc_ref_content_exempt_stale
❌ [DOC_REF_CONTENT] 1 violation(s):
  - ci/baseline/doc_ref_content_exempt.tsv: stale exempt whitelist entry for `cmd/demo/ref.c:1` (reference no longer exists)
rc=1
```

### 3.3 基线上的既有红灯与机械修正

在 `main@6a11309b` 上先跑守卫（未改动任何文件）：

```text
❌ [DOC_REF_CONTENT] 2 violation(s):
  - docs/architecture/00-debt-register.md:100: `ci/scripts/run_guard_selftest.py:966` content changed since baseline and the citation was not reviewed
  - docs/architecture/00-debt-register.md:100: `ci/scripts/run_guard_selftest.py:997` content changed since baseline and the citation was not reviewed
```

原因：PLAT-19 在 selftest 插入 6 组条目，`check_doc_references.py` 夹具块从 966-997 移到 1030-1061。按 PLAT-04/PLAT-18 口径机械修正引用后重生成基线（行内代码未变，仅行号移动）：

```text
✅ [DOC_REF_CONTENT] baseline updated: 471 reference(s)
✅ [DOC_REF_CONTENT] 471 reference(s) match the baseline content
```

### 3.4 真实树与白名单生成

```text
$ python3 ci/scripts/check_doc_ref_content.py --root . --update-exempt-baseline
✅ [DOC_REF_CONTENT] exempt whitelist updated: 30 reference(s) -> ci/baseline/doc_ref_content_exempt.tsv
$ wc -l ci/baseline/doc_ref_content.tsv ci/baseline/doc_ref_content_exempt.tsv
  471 …
   30 …
$ python3 ci/scripts/check_doc_ref_content.py --root .
✅ [DOC_REF_CONTENT] 471 reference(s) match the baseline content
$ python3 ci/scripts/check_doc_references.py --root .
docrefs_rc=0
```

### 3.5 guard selftest

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [PASS] check_doc_ref_content.py (exempt unregistered) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_ref_content.py (exempt unregistered) (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_doc_ref_content.py (exempt stale) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_ref_content.py (exempt stale) (Refutation / Bad Fixture correctly caught and rejected)
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_rc=0（349 条 [PASS]）
```

`git status` 提交前仅本单元文件；提交后为空。

## 4. 残余与限制

1. 白名单键只有 token+line，不区分引用来源 doc；同一引用出现在多篇 EXEMPT 行时只登记一次。
2. 省略行号的 `path` 引用（`path:line` 之外的裸路径）本就不在本守卫处理范围，EXEMPT 行上的裸路径同样不登记。
3. EXEMPT 行引用的目标文件可不存在（目标态/计划语义）；白名单只登记引用位置，不校验目标，这正是与内容基线的分工。
4. `_inside_root` 的 realpath 校验允许指向仓库内部的符号链接；指向根外的 token 一律拒绝，即使被引文件在该路径可达。

## 5. 追加：live 列表补入三个守卫（同日）

- 背景：`run_guard_selftest.py` 的 live 列表是硬编码的；PLAT-19 合入后 main `6a11309b` 上 `check_doc_ref_content.py` 实际为红（D-28 行号漂移，见 3.3），但 live 列表没有它，selftest 仍 rc=0——红了的主干被放行。
- 变更：live 列表（`ci/scripts/run_guard_selftest.py:2148-2150`）加入 `check_sbom_artifacts.py`、`check_python_lock.py`、`check_doc_ref_content.py`（均走既有 `--root REPO_ROOT`）。`check_sbom_links.py` 需要构建后的 `--linked-libs` 清单，不加入裸 `--root` live；列表上方 :2102 注释说明它由构建后单独步骤执行，避免假绿。
- 自测（本树即 PLAT-20 修复后的树）：

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [LIVE_PASS] check_sbom_artifacts.py
  ✅ [LIVE_PASS] check_python_lock.py
  ✅ [LIVE_PASS] check_doc_ref_content.py
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
rc=0
```

- 反证：把 D-28 引用 `run_guard_selftest.py:1030-1061` 人为改成 `:1030-1060` 后复跑，selftest 被 live 守卫抓住；随后用备份恢复并校验 sha256：

```text
tamper_selftest_rc=1
❌ [LIVE_CHECK_FAIL] check_doc_ref_content.py reported violations on repository:
❌ [DOC_REF_CONTENT] 2 violation(s):
  - docs/architecture/00-debt-register.md:100: `ci/scripts/run_guard_selftest.py:1060` has no baseline entry; review the line and run --update-baseline
（恢复后）
docs/architecture/00-debt-register.md: OK
✅ [DOC_REF_CONTENT] 471 reference(s) match the baseline content
```
