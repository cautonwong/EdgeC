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

## 4. 追加：K&R 风格定义绕过（verifier 探测）

verifier 额外探测发现 K&R 定义可绕过 allowlist 解析器：

```c
static bool _gate_kr(tag)
uint32_t tag;
{ return tag != 0; }
```

原因：参数声明的 `;` 在顶层重置了 header 起点，`{` 前 header 为空，解析器看不到定义；旧正则也不匹配（非 `static bool fn(uint32_t`）。

修复：`ci/scripts/check_slave_engine_no_write_acl.py` 新增 `kr_definitions()`（:53-91）：

- header 允许任意缩进，要求「类型 + 函数名 + `(...)`」形状、以 `)` 结尾且不以 `;` 结尾；
- 其后允许空行，收集连续以 `;` 结尾的声明行（参数声明或 `__attribute__((unused));` 等属性行），至少 1 行；
- 再下一非空行以 `{` 开头；命中即 rc=1，错误串含 header 行号与函数名。
- ANSI 定义（header 后直接 `{`）不匹配，普通原型（`;` 结尾）不匹配。

新增夹具 `tests/guards/fixtures/bad_slave_engine_no_write_acl_knr`，并在 `run_guard_selftest.py` 增加第 5 组正反断言（K&R definition，expect `_gate_kr`）。

结果（修复后）：

```text
$ … --root tests/guards/fixtures/bad_slave_engine_no_write_acl_knr
❌ [SLAVE_ENGINE_WRITE_ACL] 1 violation(s):
  - modules/edge_io/src/engines/slave_engine.c:59: K&R-style function definition `_gate_kr`; the slave engine is transport-only and must use prototype-style definitions (D-20)
rc=1

$ … --root .                          # live rc=0
$ … --root good_slave_engine_no_write_acl        # rc=0
$ bad_slave_engine_no_write_acl                  # rc=1
$ bad_slave_engine_no_write_acl_renamed          # rc=1
$ bad_slave_engine_no_write_acl_inline_ptr       # rc=1
$ bad_slave_engine_no_write_acl_inline           # rc=1
$ bad_slave_engine_no_write_acl_knr              # rc=1
$ python3 ci/scripts/run_guard_selftest.py       # rc=0，5 组正反断言 + LIVE_PASS
```

### 4.1 追加：缩进参数声明与属性行变体（verifier 第二轮探测）

verifier 进一步探测到两个 K&R 变体在首版 `kr_definitions` 下仍 rc=0：

```c
static bool _gate_kr_i(tag)
    uint32_t tag;          /* 参数声明缩进 */
{ return tag != 0; }

static bool _gate_kr_attr(tag)
uint32_t tag;              /* 参数声明 + 属性行 */
__attribute__((unused));
{ return tag != 0; }
```

规则已按上文放宽（任意缩进 header、任意缩进的 `;` 声明/属性行、空行容忍）。新增夹具：

- `bad_slave_engine_no_write_acl_knr_indent` → rc=1，错误点出 `_gate_kr_i`（第 59 行）；
- `bad_slave_engine_no_write_acl_knr_attr` → rc=1，错误点出 `_gate_kr_attr`（第 59 行）；
- 双参数 K&R（`static bool _gate_kr_two(a,b)` + `uint32_t a, b;`）手工临时树 → rc=1，点出 `_gate_kr_two`。
- `run_guard_selftest.py:896-912` 增加两组正反断言（缩进声明、属性行），K&R 共 3 组。

回归结果：live rc=0、好夹具 rc=0、旧坏夹具与 auditor 三变体均 rc=1；selftest rc=0（6 组 slave-engine 正反断言 + LIVE_PASS）。

### 4.2 改为 token 级扫描：多行 header（verifier 第三轮探测）

verifier 又复现多行 K&R 定义在行正则版本下 rc=0：

```c
static bool
_kr_gate (tag)
    uint32_t tag;
{
    (void)tag;
    return true;
}
```

原因：类型与函数名不在同一行，行正则无法把 header 拼起来。

修复：删除按行/按形状的 `function_definitions`、`kr_definitions` 与 `TAG_BOOL_FN`，改为 token 级扫描：

- `_strip_preprocessor()`（:58）：剥离注释后清空预处理行（含 `\` 续行）。
- `_tokens()`（:75）：轻量词法（标识符/数字/标点，跳过字符串与字符字面量），保留行号。
- 顶层花括号深度扫描；遇到顶层 `{` 时向前找候选：
  - `{` 前必须是 `)`（ANSI）或 `;`（K&R 参数/属性行）；struct/union/enum 体与 `= { ... }` 初始化器的前导 token 不满足，直接忽略；
  - 候选为「声明符形状」的标识符 + `(`…`)`：标识符前一个 token 是标识符或 `*`，排除关键字/类型词与属性调用（`__attribute__(...)` 前是 `;`/`)`，不会被选中）；
  - 取段内**最后一个**候选；候选 `)` 与 `{` 之间不得有 `=`；header/参数可跨行、任意缩进。
- 产出定义列表与 `FUNCTION_ALLOWLIST` 双向比对：未登记/陈旧均 rc=1 并点出名字与行号；`AUTH_IDENT` 名称检查保留。

新增夹具 `bad_slave_engine_no_write_acl_knr_multiline`（auditor 样例），selftest 增加第 7 组正反断言（:912-919，expect `_kr_gate`）。

结果：

```text
$ … --root tests/guards/fixtures/bad_slave_engine_no_write_acl_knr_multiline
❌ … slave_engine.c:71: unregistered function definition `_kr_gate`; … (D-20)
rc=1
```

回归：

- live rc=0；好夹具（已加入 struct/enum/typedef、函数原型、`static int a[] = {1,2};`、函数指针变量初始化等 decoy）rc=0，且定义列表仍恰好 9 个 allowlist 函数。
- 旧坏夹具与 auditor 三变体、canonical/缩进/属性 K&R 共 8 个坏夹具全部 rc=1。
- 额外临时树：双参数 K&R（`_gate_kr_two`）、ANSI+`__attribute__((unused))`（`_gate_attr`）均 rc=1 且点出名字。
- `run_guard_selftest.py` rc=0（7 组 slave-engine 正反断言 + LIVE_PASS）。

非阻塞观察（按 verifier 结论不改）：

- `static bool (*_gate_fp(void))(uint32_t)`：token 扫描把定义名解析为 `_gate_fp`（不在 allowlist）→ rc=1，fail-closed，可接受。
- 带 `__attribute__((unused))` 的定义由 token 扫描的「`{` 前为 `)`/`;` + 候选声明符」规则捕获，rc=1（`TAG_BOOL_FN` 已随行正则版本删除）。

## 5. 残余与使用约束

1. 新增 transport-only 函数必须显式登记 `FUNCTION_ALLOWLIST`；这是刻意的防绕过摩擦，不是遗漏。
2. 解析器覆盖仓库现有 C 风格（`{` 函数体、无 K&R）；若未来出现宏生成函数或非常规声明，需要扩展解析器并在 selftest 加夹具。
3. 守卫只检查目标文件 `modules/edge_io/src/engines/slave_engine.c`；移动文件需同步更新 `TARGET` 与 allowlist。
