# PLAT-18 / D-28 验证证据：文档 `path:line` 引用内容漂移守卫

- 基线：`main@a8624322`（发送前合并 `main@1a5bb3e4`，见 3.4）
- 分支：`plat/plat-18-doc-ref-content`（worktree `/tmp/edgec-plat-18/wt`）
- 结论：新增 `check_doc_ref_content.py` 与 `ci/baseline/doc_ref_content.tsv`（初始 473 条引用，合并 main 后 471 条），真实树 rc=0；内容漂移/目标缺失/基线陈旧三类夹具 rc=1；selftest rc=0。未跑全量构建（CPU 轻任务）。

## 1. 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 扫描 `docs/architecture/*.md` 中反引号包裹的 `path:line` / `path:a-b`；每个端点按基线 `path\tline\tsha256(规范化行内容)` 校验内容未漂移；`--update-baseline` 重写排序基线。 |
| 不变量 | 不改文档引用写法（除必要的机械行号修正）；不改 `check_doc_references.py`；不碰 `docs/evidence`；基线缺条目、哈希不符、条目无对应引用、目标行不存在/越界均失败。 |
| 可观测输出 | 守卫 rc 与错误串（引用位置、path:line、失败原因）；基线文件行数与内容；selftest 正反断言。 |
| 验收判据 | 真实树 `--update-baseline` 后 rc=0；内容漂移/目标缺失/基线陈旧夹具各 rc=1；`run_guard_selftest.py` rc=0；`git status` 提交后为空。 |
| 非目标 | 不改引用写法、不改现有 `check_doc_references.py`、不覆盖 `docs/evidence`、不跑构建。 |

## 2. 变更（file:line）

- `ci/scripts/check_doc_ref_content.py`（新增）：
  - `_references()`（:43）：按 Markdown 反引号代码段提取引用，复用 `check_doc_references.PATH_RE` 与 EXEMPT；
  - 基线解析（:81）：3 列 TSV、sha256 校验、重复条目报错；
  - `--update-baseline`（:133、:112）：按当前引用重写排序基线；
  - 默认检查（:150-170）：目标缺失/越界、无基线条目、内容哈希不符、基线陈旧。
- `ci/baseline/doc_ref_content.tsv`（新增）：真实树生成的 path/line/sha256；初始 473 行，合并 main 后 471 行（见 3.4）。
- `ci/scripts/run_guard_selftest.py:510-531`：新增 3 组 `check_doc_ref_content.py` 正反用例（内容漂移、目标缺失、基线陈旧）。
- 夹具：`tests/guards/fixtures/{good_doc_ref_content,bad_doc_ref_content_drift,bad_doc_ref_content_missing,bad_doc_ref_content_stale}`。
- `docs/architecture/00-debt-register.md:100`：D-28 行的夹具登记引用从 `run_guard_selftest.py:855-872` 机械修正为 `:966-997`（本单元插入 selftest 条目后行号漂移；旧引用已指向其它 guard，属既有陈旧）。

## 3. 命令与原始输出

### 3.1 真实树基线

```text
$ python3 ci/scripts/check_doc_ref_content.py --root . --update-baseline
✅ [DOC_REF_CONTENT] baseline updated: 473 reference(s) -> ci/baseline/doc_ref_content.tsv
update_rc=0
$ wc -l ci/baseline/doc_ref_content.tsv
473 ci/baseline/doc_ref_content.tsv
$ python3 ci/scripts/check_doc_ref_content.py --root .
✅ [DOC_REF_CONTENT] 473 reference(s) match the baseline content
check_rc=0
```

基线生成后，守卫首次运行即发现 D-28 引用 `run_guard_selftest.py:855`、`:872` 的内容已变化：原因是本单元在 selftest 中新增条目导致行号漂移，且旧行号早已指向其它 guard。按 PLAT-04 口径做机械行号修正（`855-872` → `966-997`，指向当前 `check_doc_references.py` 夹具块）后重生成基线：

```text
✅ [DOC_REF_CONTENT] baseline updated: 473 reference(s)
✅ [DOC_REF_CONTENT] 473 reference(s) match the baseline content
```

### 3.2 夹具（好/坏）

```text
$ … --root tests/guards/fixtures/good_doc_ref_content
✅ [DOC_REF_CONTENT] 3 reference(s) match the baseline content
rc=0
$ … --root tests/guards/fixtures/bad_doc_ref_content_drift
❌ … `cmd/demo/ref.c:2` content changed since baseline and the citation was not reviewed
rc=1
$ … --root tests/guards/fixtures/bad_doc_ref_content_missing
❌ … `cmd/demo/ref.c:99` 行号越界（1-5）
rc=1
$ … --root tests/guards/fixtures/bad_doc_ref_content_stale
❌ ci/baseline/doc_ref_content.tsv: stale baseline entry for `cmd/demo/ref.c:1` (reference no longer exists)
rc=1
```

`--update-baseline` 模式在夹具副本上实测：更新 rc=0，随后检查 rc=0。

### 3.3 guard selftest

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [PASS] check_doc_ref_content.py (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_ref_content.py (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_doc_ref_content.py (missing target) (Positive …)
  ✅ [PASS] check_doc_ref_content.py (missing target) (Refutation …)
  ✅ [PASS] check_doc_ref_content.py (stale baseline) (Positive …)
  ✅ [PASS] check_doc_ref_content.py (stale baseline) (Refutation …)
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_rc=0
```

`git status` 提交前仅本单元文件；提交后为空。

### 3.4 合并前进后的 main（1a5bb3e4）与基线刷新

发送前 main 从 `a8624322` 前进到 `1a5bb3e4`（verifier 的 D-20 引用修正）；`git merge main` 后守卫按设计报出两条基线陈旧：

```text
❌ [DOC_REF_CONTENT] 2 violation(s):
  - ci/baseline/doc_ref_content.tsv: stale baseline entry for `modules/edge_io/src/engines/slave_engine.c:36` (reference no longer exists)
  - … `modules/edge_io/src/engines/slave_engine.c:38` (reference no longer exists)
```

核对 D-20 行：verifier 已把旧 `slave_engine.c:36/:38` 引用改为无行号的文件引用，删除是刻意修正。随后刷新基线（473 → 471 条，两条旧引用消失）：

```text
✅ [DOC_REF_CONTENT] baseline updated: 471 reference(s)
✅ [DOC_REF_CONTENT] 471 reference(s) match the baseline content
$ python3 ci/scripts/run_guard_selftest.py   # rc=0
```

合并后的守卫行为符合预期：先报陈旧，人工确认后 `--update-baseline`。

## 4. 残余与限制

1. 仅扫描 `docs/architecture/*.md`；`docs/design/DCU_698_OBJECT_MODEL.md` 与其它文档不在本守卫范围。
2. 同一 `path:line` 被多处引用时基线只存一份内容哈希；引用位置在报错信息中给出，但基线不区分引用来源。
3. 只校验被引行的内容哈希，不校验引用语义/上下文；行号机械漂移需 `--update-baseline` 前人工审阅（本次 D-28 修正即如此）。
4. 省略路径的 `:line` 简写仍未覆盖（与现有 `check_doc_references.py` 一致）。
5. EXEMPT 行（目标态/计划等）整行跳过，不登记基线。
