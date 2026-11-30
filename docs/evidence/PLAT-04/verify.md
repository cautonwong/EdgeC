# PLAT-04 / D-28 验证证据：文档引用行内容校验

- 基线：`main@818ac482`
- 分支：`plat/plat-04-doc-line-content`（worktree `/tmp/edgec-plat-04/wt`）
- 结论：`check_doc_references.py` 现在解析 `path:line` 与 `path:a-b`，校验越界、空行、范围倒置；夹具与 selftest 覆盖四类反例；真实树 6 处空行引用已做机械行号修正，`docs/architecture/*.md` 与 `docs/design/DCU_698_OBJECT_MODEL.md` 检查 rc=0。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 文档中的 `path:line` / `path:a-b` 必须指向被引文件的有效行：行号在 1..行数 内，起止行非空，范围 a<=b；违规输出含文档位置与被引行号。 |
| 不变量 | 原有“路径存在”与 `dcu_*` 符号检查不变；EXEMPT 行仍整行豁免；不要求符号文本出现在被引行内；缺失文件只报一次“文件不存在”，不重复做行校验。 |
| 可观测输出 | `❌ [DOC_REFERENCES] <doc>:<docline>: ...` 错误串；guard 退出码；selftest 的 4 组正反断言与 `LIVE_PASS`。 |
| 验收判据 | 好夹具 rc=0；越界/空行/倒置/缺文件四类坏夹具各自 rc=1 且错误串含对应原因；真实树 rc=0；`run_guard_selftest.py` 退出 0。 |
| 非目标 | 不校验被引行内容与文档断言语义是否一致；不解析同一行内省略路径的 `:line` 简写；不改被引代码。 |

## 2. 独立期望值推导

- `ci/scripts/check_protocol_id_isolation.py` 的 `GENERIC_FRAMING_ALLOWLIST` 从第 21 行开始，最后一个非空行是第 44 行（`ENUM_ASSIGN_RE`），45、46 是空行；因此 `22-46` 的终点必是空行，机械修正终点应为 44。
- `cmd/iems/iems_node.c` 的 `struct iems_node_s` 从 16 行开始、40 行 `};` 结束，41 行空行；`16-41` 的终点是空行，应为 40。
- `cmd/dcu/dcu_storage.c` 的 `dcu_storage_write_freeze` 从 126 行开始、138 行 `}` 结束，139 行空行；应为 138。
- `go/cmd/edge-api-core/main.go`：PLAT-02 在 `OpenShadowMatrix` 前加了一行注释，调用从 628 移到 629；620 在 `func main()` 后本来就是空行。原 `620-628` 的起点与终点都已漂移，机械重锚到 SHM 打开块 `623-629`（shmName 读取到 OpenShadowMatrix 调用）。
- 空行规则：`str.strip()` 为空即视为空行，与 Markdown 排版一致。

## 3. 变更（file:line）

- `ci/scripts/check_doc_references.py:17-21`：`PATH_RE` 增加 `:(\d+)(?:-(\d+))?` 捕获组。
- `ci/scripts/check_doc_references.py:25-48`：新增 `_line_ref_errors`，校验倒置、越界、空行；缺文件由既有路径检查负责。
- `ci/scripts/check_doc_references.py:76,100-102`：主循环缓存被引文件行并调用行校验。
- `ci/scripts/run_guard_selftest.py:838-870`：既有 doc 引用用例加 `expect_bad: 文件不存在`，新增越界/空行/倒置三条反例用例。
- 夹具：`tests/guards/fixtures/good_doc_references`（新增有效行引用与符号）、`bad_doc_references_out_of_range`、`bad_doc_references_empty_line`、`bad_doc_references_range_inverted`。
- 机械行号修正：
  - `docs/architecture/00-debt-register.md:71`、`04-southbound.md:93,133`：`check_protocol_id_isolation.py:22-46` → `:22-44`。
  - `docs/architecture/01-system-context.md:47`：`main.go:620-628` → `:623-629`。
  - `docs/architecture/06-product-domains.md:65`：`iems_node.c:16-41` → `:16-40`。
  - `docs/architecture/10-external-review-adoption.md:45`：`dcu_storage.c:126-139` → `:126-138`。

## 4. 命令与原始输出

### 4.1 新规则首次跑真实树（修正文档前）

`python3 ci/scripts/check_doc_references.py --root .` 在修正文档前暴露 6 处空行引用（原始输出）：

```text
❌ [DOC_REFERENCES] docs/architecture/00-debt-register.md:71: 行号 46 是空行 `ci/scripts/check_protocol_id_isolation.py:46`
❌ [DOC_REFERENCES] docs/architecture/01-system-context.md:47: 行号 620 是空行 `go/cmd/edge-api-core/main.go:620`
❌ [DOC_REFERENCES] docs/architecture/04-southbound.md:93: 行号 46 是空行 `ci/scripts/check_protocol_id_isolation.py:46`
❌ [DOC_REFERENCES] docs/architecture/04-southbound.md:133: 行号 46 是空行 `ci/scripts/check_protocol_id_isolation.py:46`
❌ [DOC_REFERENCES] docs/architecture/06-product-domains.md:65: 行号 41 是空行 `cmd/iems/iems_node.c:41`
❌ [DOC_REFERENCES] docs/architecture/10-external-review-adoption.md:45: 行号 139 是空行 `cmd/dcu/dcu_storage.c:139`
```

### 4.2 机械修正后真实树

```text
$ python3 ci/scripts/check_doc_references.py --root .
$ echo rc=$?
rc=0
```

### 4.3 夹具（好/坏）

```text
== good_doc_references
rc=0
== bad_doc_references_out_of_range
❌ [DOC_REFERENCES] docs/architecture/fixture.md:3: 行号 9 超出 `cmd/dcu/line_fixture.c:9` 范围 1-5
❌ [DOC_REFERENCES] docs/architecture/fixture.md:3: 行号 9 超出 `cmd/dcu/line_fixture.c:1-9` 范围 1-5
rc=1
== bad_doc_references_empty_line
❌ [DOC_REFERENCES] docs/architecture/fixture.md:3: 行号 3 是空行 `cmd/dcu/line_fixture.c:3`
rc=1
== bad_doc_references_range_inverted
❌ [DOC_REFERENCES] docs/architecture/fixture.md:3: 行号范围倒置 `cmd/dcu/line_fixture.c:4-2`
rc=1
== bad_doc_references
❌ [DOC_REFERENCES] docs/design/DCU_698_OBJECT_MODEL.md:5: 文件不存在 `cmd/dcu/dcu_698_event.c`
❌ [DOC_REFERENCES] docs/design/DCU_698_OBJECT_MODEL.md:7: 函数/符号不存在 `dcu_698_freeze_read`
❌ [DOC_REFERENCES] docs/architecture/fixture.md:3: 文件不存在 `docs/architecture/missing.md`
rc=1
```

### 4.4 guard selftest

```text
$ python3 ci/scripts/run_guard_selftest.py; echo exit=$?
  ✅ [PASS] check_doc_references.py (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_references.py (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_doc_references.py (line out of range) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_references.py (line out of range) (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_doc_references.py (empty line) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_references.py (empty line) (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_doc_references.py (inverted range) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_doc_references.py (inverted range) (Refutation / Bad Fixture correctly caught and rejected)
  ...
  ✅ [LIVE_PASS] check_doc_references.py
  ...
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
exit=0
```

### 4.5 语法检查

```text
$ python3 -m py_compile ci/scripts/check_doc_references.py ci/scripts/run_guard_selftest.py
py_compile ok
```

## 5. 内容断言存疑清单（未改语义）

1. `ci/scripts/check_protocol_id_isolation.py:56-71`（`docs/architecture/00-debt-register.md:71`、`04-southbound.md:93,133` 的同一行简写引用）：没有路径前缀，当前 PATH_RE 不解析，因此不会被行校验；按现行文件，56 在 `scan_file` 内、71 在 `check_repo` 内，跨函数，疑似历史行号。未改。
2. `docs/architecture/00-debt-register.md:54` 的 D-10 行：行号引用机械有效，但该债务已由 PLAT-02（main `b4ef3f63`）修复；行的状态与证据未随之更新，属内容更新，需债务登记负责人处理。
3. 本次机制只保证“行存在且非空”，不保证被引行与文档断言语义一致；两套文档共约 478 处 `path:line` 引用，语义核对不在本单元范围。

## 6. 残余

1. 同一行内省略路径的简写 `:line` / `:a-b`（如 `net_buf.c:116-123`、`:132`）不在 PATH_RE 匹配范围，未做行校验；后续可扩展为“相对上一个完整路径”。
2. 行内容校验是机械规则：指向非空但错误内容的引用仍会通过。
3. 被引文件若在检查后被修改，行号漂移只能在下一次门禁运行时发现。

## 7. 复现

```bash
cd /tmp/edgec-plat-04/wt
python3 ci/scripts/check_doc_references.py --root .
python3 ci/scripts/check_doc_references.py --root tests/guards/fixtures/good_doc_references
python3 ci/scripts/check_doc_references.py --root tests/guards/fixtures/bad_doc_references_out_of_range
python3 ci/scripts/run_guard_selftest.py
```
