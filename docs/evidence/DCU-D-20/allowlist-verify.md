# DCU-D-20 守卫加固：函数定义 allowlist（改名绕过修复）

- 基线：`main@a7fcd689`
- 分支：`guard/d20-slave-allowlist`（worktree `/tmp/edgec-d20-guard/wt`）
- 触发：auditor 实测 `check_slave_engine_no_write_acl.py` 可被改名绕过（D-20-guard NOT VERIFIED）。

## 1. 绕过复现（修复前守卫）

把 auditor 的三个变体分别加到夹具中的 `slave_engine.c` 后，旧守卫（`HEAD` 版本）全部 rc=0：

```text
$ git show HEAD:ci/scripts/check_slave_engine_no_write_acl.py > old_guard.py
$ PYTHONPATH=ci/scripts python3 old_guard.py --root tests/guards/fixtures/bad_slave_engine_no_write_acl_renamed
rc=0   # static int _renamed_gate(uint32_t x)
$ … bad_slave_engine_no_write_acl_inline_ptr
rc=0   # static bool _inline_gate(void *p, uint32_t x)
$ … bad_slave_engine_no_write_acl_inline
rc=0   # static inline bool _inline_gate2(uint32_t x)
```

原因：旧守卫只匹配名字里的 `write_allowed/can_write/...` 和单行 `static bool fn(uint32_t`；改名、`void *` 前置参数、`static inline` 都能绕过。

## 2. 修复：函数定义 allowlist

`ci/scripts/check_slave_engine_no_write_acl.py`：

- `FUNCTION_ALLOWLIST`（:40-50）登记 `slave_engine.c` 当前 9 个顶层函数：
  `_slave_io_cb`、`_slave_on_timer`、`_slave_attach`、`_slave_close_cb`、`_slave_detach`、
  `_slave_run_command`、`_slave_set_source`、`engine_create_slave`、`engine_slave_add_protocol`。
- `function_definitions()`（:53-90）：剥离注释与预处理行后，按顶层花括号深度提取所有函数定义名；`static`/`static inline`/任意返回类型/参数形态、多行签名都覆盖；`=` 初始化与 struct/union/enum 体不算函数。
- 检查（:113-125）：
  - 任何未登记的函数定义 → rc=1，错误串点出函数名（:116）；
  - allowlist 中多出的名字（函数被删/改名）→ rc=1，防陈旧（:120-123）。
- 保留原有 AUTH_IDENT 与 `static bool fn(uint32_t)` 单行检查，旧夹具仍按原错误路径失败。

## 3. 验收结果

### 3.1 live 真实树

```text
$ python3 ci/scripts/check_slave_engine_no_write_acl.py --root .
✅ [SLAVE_ENGINE_WRITE_ACL] slave engine is transport-only
live_rc=0
```

当前 `slave_engine.c` 的 9 个定义全部已登记。

### 3.2 旧坏夹具

```text
$ … --root tests/guards/fixtures/bad_slave_engine_no_write_acl
❌ [SLAVE_ENGINE_WRITE_ACL] 11 violation(s):
  - … `_slave_is_write_allowed` in the slave engine; … (D-20)
  - … unregistered function definition `_slave_is_write_allowed`; …
rc=1
```

### 3.3 auditor 三个变体（逐一）

```text
$ … --root tests/guards/fixtures/bad_slave_engine_no_write_acl_renamed
❌ … unregistered function definition `_renamed_gate`; … (D-20)
rc=1

$ … --root tests/guards/fixtures/bad_slave_engine_no_write_acl_inline_ptr
❌ … unregistered function definition `_inline_gate`; … (D-20)
rc=1

$ … --root tests/guards/fixtures/bad_slave_engine_no_write_acl_inline
❌ … unregistered function definition `_inline_gate2`; … (D-20)
rc=1
```

### 3.4 好夹具与 selftest

- 好夹具更新为恰好包含 9 个 allowlist 函数的 transport-only stub。
- `run_guard_selftest.py`：原 1 组 + 新增 3 组正反断言（:864-899 的 4 个条目）。

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [PASS] check_slave_engine_no_write_acl.py (Positive …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (Refutation …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (renamed gate) (Positive …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (renamed gate) (Refutation …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (inline gate with pointer arg) (Positive …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (inline gate with pointer arg) (Refutation …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (static inline gate) (Positive …)
  ✅ [PASS] check_slave_engine_no_write_acl.py (static inline gate) (Refutation …)
  ✅ [LIVE_PASS] check_slave_engine_no_write_acl.py
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_rc=0
```

`git status` 提交后为空。

## 4. 残余与使用约束

1. 新增 transport-only 函数必须显式登记 `FUNCTION_ALLOWLIST`；这是刻意的防绕过摩擦，不是遗漏。
2. 解析器覆盖仓库现有 C 风格（`{` 函数体、无 K&R）；若未来出现宏生成函数或非常规声明，需要扩展解析器并在 selftest 加夹具。
3. 守卫只检查目标文件 `modules/edge_io/src/engines/slave_engine.c`；移动文件需同步更新 `TARGET` 与 allowlist。
