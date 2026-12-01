# GS-01 验证证据：可写全局/静态状态只能位于 cmd/

- 基线：`main@d498abd9`，评审时按要求 merge `09cb2384`（merge 提交 `bd4feaa5`，合并树 5841 路径）
- 分支：`guard/global-state-placement`（worktree `/home/power/worktrees/global-state-guard`）
- 结论：新增 `check_global_state_placement.py`，用编译产物段权限判定 `modules/`、`foundation/`、`adapters/` 的可写全局、静态变量与 TLS；现有 79 个登记为带理由豁免，陈旧条目即红。守卫 `--selftest` rc=0；D-43 构建上 live rc=0（296 对象、163 符号、79 个已知违规）；真实 `cc` 编译对象端到端拦截（TLS、`.rodata evil`、`__g_state` 均 rc=1，`.rodata` 与 `.data.rel.ro.local` 放行，`cmd/` 与 `tests/` 放行）；LTO 对象与重复对象充数均 rc=1；删一条豁免或加一条假豁免均 rc=1；CI parity rc=0。未跑全量构建。

## 1. 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 组合根 `cmd/` 分配一切长寿命资源。`modules/`、`foundation/`、`adapters/` 的编译产物中，位于可写段且大小大于 0 的 `OBJECT` 或 `TLS` 符号即违规。可写段指段头带 `W` 标志，且不是链接器识别的 `.data.rel.ro` 或 `.data.rel.ro.*`。 |
| 不变量 | 判定读编译产物而不是源码文本；宏与生成代码无法隐藏定义；`cmd/` 允许，`tests/`、`third-party/`、`.local/`、`build/` 不扫描；符号范围同时看编译命令路径与真实路径，符号链接不能把模块代码伪装成 `cmd/`；每行豁免必须带理由，条目指向已消失的符号时失败；对象数按唯一路径计数，低于 100 或符号为 0 时失败；LTO 对象单独报错，不静默跳过。 |
| 可观测输出 | 守卫 rc；每条违规的源文件、符号、段名与字节数；扫描对象数、符号数、已登记数、被排除源文件数；`--selftest` 的 4 组 PASS/FAIL；豁免更新与陈旧报错。 |
| 验收判据 | 完整非 LTO 构建上 live rc=0；`--selftest` rc=0；真实 ELF 里的新全局、静态变量、TLS 均 rc=1；`.rodata` 与 `.data.rel.ro.local` 常量表放行；LTO 与重复对象充数 rc=1；删一条豁免 rc=1；假豁免 rc=1；`check_ci_gate_parity.py` rc=0；全量 `run_guard_selftest.py` rc=0。 |
| 非目标 | 不覆盖堆分配（`check_no_dynamic_memory.py` 等已有分工）；不检查 `cmd/` 内部；不给源码行号；不迁移现有 79 个违规；不扫描测试与第三方代码；不做源码级 C 解析。 |

## 2. 变更（file:line）

- `ci/scripts/check_global_state_placement.py`（新增）：
  - `COMPILER_SYMBOL_PREFIXES`（:29）：只跳过 `__gcov`、`__asan`、`__tsan`、`__ubsan`、`__llvm`、`__gnu_lto`、`__sanitizer`，不再放过所有 `__` 前缀；
  - `LTO_SECTION_PREFIXES`（:31）：`.gnu.lto*`、`.llvmbc*`、`.llvm.lto*` 与 `__gnu_lto_slim` 判定 LTO；
  - `SECTION_LINE_RE`（:38）与 `_sections()`（:72）：按固定列解析段头，能处理段名中的空格与空标志列；
  - `_writable_section()`（:44）：只有 `W` 标志且不是 `.data.rel.ro` 或 `.data.rel.ro.*` 才算可写，`.rodata evil` 之类不再按前缀放过；
  - `_violations()`（:52）：接受 LOCAL/GLOBAL/WEAK/UNIQUE，包含 TLS 符号；
  - `_symbols()`（:82）：解析 `OBJECT` 与 `TLS`；
  - `_relative()` / `_checked_source()`（:96、:103）：编译命令路径与 realpath 两侧判定范围；
  - `_collect()`（:116）：唯一对象计数、LTO 报错、排除源文件计数；LTO 判定在 :148；
  - `_load_allowlist()` / `_write_allowlist()`（:161、:183）：三列 TSV，理由必填；
  - `_vacuity()`（:191）：唯一对象少于 100 或符号为 0 时失败；
  - `_selftest()`（:195）：用真实 readelf 行覆盖段名空格、空标志列、TLS 与 `__g_state`。
- `ci/baseline/global_state_allowlist.tsv`（新增，79 行）：76 个 `.bss`/`.data` 违规加 3 个 `.tbss`（TLS）违规，每条带理由。
- `ci/scripts/run_guard_selftest.py:2318-2326`：`--selftest` 复放；live 需要构建，故不进 cheap live 列表。
- `ci/scripts/run_arch_gates.sh:18` 与 `.github/workflows/ci.yml:188`：构建后门禁，两处同步。
- `AGENTS.md:183`：规则到执行者表新增一行。
- `docs/architecture/00-debt-register.md:31` 与 `ci/baseline/doc_ref_content.tsv`：CI 行插入使 D-02 引用从 `ci.yml:328` 移到 `:336`（本单 +1 行，PLAT-21 合并 +7 行），机械修正并重生成基线，哈希不变。

## 3. 判定口径与实测

在既有 D-43 构建 `/var/tmp/edgec-build/dcu-AUDIT-07/build` 上实测，排除 `cmd/`、`tests/`、第三方对象。

| 口径 | 命中数 | 说明 |
| --- | --- | --- |
| `nm` 的 B/b/D/d/G/C | 533 | 按符号类型判定会误报 |
| 其中 `.data.rel.ro*` | 457 | 重定位后只读，例如 `dlms_driver`、`g_datahub_mqtt_ops` |
| 段权限判定后的真违规 | 76 | `.bss` 64、`.data` 3、`.data.rel.local` 7、`.data.rel` 2 |
| TLS 违规（对抗复核补充） | 3 | `.tbss`：`s_axdr_buf` 10,240 B、`g_dlt698_item_pool` 5,632 B、`t_frame` 2,048 B |

独立对抗复核发现的缺口与修复：

| 缺口 | 复现 | 修复 |
| --- | --- | --- |
| TLS 符号被类型过滤漏掉 | `__thread int tls_state` 不在计数内 | `_symbols` 接受 `TLS`，实测拦下 3 个项目内 TLS |
| 段名前缀冒充只读 | `section(".rodata evil")` 带 `WA` 被放过 | 只豁免 `.data.rel.ro` 与 `.data.rel.ro.*` |
| 所有 `__` 前缀被跳过 | `int __g_state` 被放过 | 收窄到已知编译器前缀 |
| LTO 对象空心 | `-flto` 目标只剩 `__gnu_lto_slim` | 按 `.gnu.lto*` 等段与符号判定，直接红 |
| 重复对象充数 | 同一对象 100 条记录满足对象数 | 按唯一对象 realpath 计数 |
| 段名含空格解析错位 | asm `.section ".rodata evil"` | 固定列正则解析 |
| 符号链接伪装范围 | `cmd/` 链接指向模块源码 | 编译路径与 realpath 两侧判定 |

## 4. 命令与原始输出

### 4.1 守卫自测

```text
$ python3 ci/scripts/check_global_state_placement.py --selftest
  ✅ [SELFTEST_PASS] parser: space in section name, empty flag column and TLS symbols
  ✅ [SELFTEST_PASS] writable .rodata-like, TLS and __-prefixed globals are flagged; RELRO and gcov pass
  ✅ [SELFTEST_PASS] cmd/, tests/ and third-party/ sources are not checked
  ✅ [SELFTEST_PASS] vacuity: no objects or no symbols fails, a full scan passes
selftest_rc=0
```

### 4.2 live（D-43 构建）

该构建的目标未全部产出对象，为生成与验证初始豁免，使用只保留已存在对象的 `compile_commands.json` 副本 `/var/tmp/edgec-build/global-state-probe/compile_commands.json`（548 条）。守卫本身对缺失对象报错，真实门禁在完整构建上运行。

```text
$ python3 ci/scripts/check_global_state_placement.py \
    --root /home/power/worktrees/dcu-AUDIT-07 \
    --build /var/tmp/edgec-build/global-state-probe \
    --allowlist ci/baseline/global_state_allowlist.tsv
✅ [GLOBAL_STATE] 296 object(s) scanned, 163 symbol(s); 79 known writable global(s) are registered, none new; 252 source(s) outside the checked trees.
live_rc=0
```

对抗复核另外用记录下来的编译命令重编了探针构建缺少的 16 个受检对象（sdk 6、services 1、tools 4、fuzz 3、examples 2），全部 0 违规，所以完整构建不应因这些源文件新增红旗。

### 4.3 豁免反例

删除一条豁免后：

```text
❌ [GLOBAL_STATE] 1 violation(s):
  - modules/edge_stream/src/wasm_runtime/wasm_mgr.c: `native_symbols` is a writable .data.rel.local object (160 bytes) outside cmd/; ...
drop_rc=1
```

追加一条假豁免后：

```text
❌ [GLOBAL_STATE] 1 violation(s):
  - …/allow-stale2.tsv: stale entry for `modules/fake.c` `g_fake` (the violation no longer exists)
stale_rc=1
```

### 4.4 真实 ELF 端到端拦截

用系统 `cc -O2 -fno-common` 编译一个真实目标文件，同时包含 TLS、`__` 前缀全局和名为 `.rodata evil` 的可写段。

```c
__thread int tls_state;
int __g_state = 3;
asm(".section \".rodata evil\",\"aw\" ... g_space_state: .long 5 ...");
```

`readelf` 确认 `g_space_state` 落在带 `WA` 的 `.rodata evil`，`tls_state` 是 `TLS` 类型且落在 `.tbss`（`WAT`），`__g_state` 在 `.data`。把它作为 `compile_commands.json` 的一条记录，源文件映射到 `modules/edge_core/src/attack.c`，其余条目照旧：

```text
❌ [GLOBAL_STATE] 3 violation(s):
  - modules/edge_core/src/attack.c: `__g_state` is a writable .data object (4 bytes) outside cmd/; ...
  - modules/edge_core/src/attack.c: `g_space_state` is a writable .rodata evil object (4 bytes) outside cmd/; ...
  - modules/edge_core/src/attack.c: `tls_state` is a writable .tbss object (4 bytes) outside cmd/; ...
attack_rc=1
```

同一类真实对象里，`const` 表（`.rodata`）与函数指针常量表（`.data.rel.ro.local`）从未报出；映射到 `cmd/` 或 `tests/` 源路径时放行。

### 4.5 LTO 与重复对象

```text
$ cc -flto -c … ; 守卫
❌ [GLOBAL_STATE] 2 violation(s):
  - `modules/edge_core/src/lto_probe.c` is an LTO object; run the guard on a non-LTO build
  - vacuous scan: 0 object(s), 0 symbol(s); need a complete non-LTO build with compile_commands.json
lto_rc=1

$ 同一无害对象重复 100 条记录
❌ [GLOBAL_STATE] 1 violation(s):
  - vacuous scan: 1 object(s), 100 symbol(s); need a complete non-LTO build with compile_commands.json
dup_rc=1
```

### 4.6 接线与相邻门禁

```text
$ python3 ci/scripts/check_ci_gate_parity.py --root .
✅ [CI_GATE_PARITY] local runner matches CI (23 arch gates, 4 formal gates)
$ python3 ci/scripts/check_script_permissions.py --root .
[SCRIPT_PERMISSIONS] clean.
$ python3 ci/scripts/check_baseline_caps.py --root .
✅ [BASELINE_CAPS] All 6 caps match their ledgers.
```

### 4.7 全量 guard selftest

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [LIVE_SELFTEST_PASS] check_global_state_placement.py --selftest
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_rc=0（411 条 [PASS]/LIVE_PASS）
```

### 4.8 合并 `09cb2384` 后

```text
$ git log --oneline -1
bd4feaa5 Merge commit '09cb2384' into guard/global-state-placement
$ git ls-tree -r HEAD --name-only | wc -l
5841
$ python3 ci/scripts/check_head_tree_completeness.py --root .
✅ [HEAD_TREE] HEAD tree has 5841 path(s); AGENTS.md and all required directories are present.
$ python3 ci/scripts/check_ci_gate_parity.py --root .
✅ [CI_GATE_PARITY] local runner matches CI (24 arch gates, 4 formal gates)
$ python3 ci/scripts/check_doc_ref_content.py --root .
✅ [DOC_REF_CONTENT] 466 reference(s) match the baseline content
```

合并后 `ENABLE_WEB_BUILD` 位于 `ci.yml:336`（PLAT-21 的 7 行加本单的 1 行）。D-02 引用与基线按实际行号 336 对齐，哈希不变。

合并后按 operator 要求不重跑全量套件（太慢）。合并只做两边条目的并集，聚焦检查全部通过：

```text
$ python3 ci/scripts/check_global_state_placement.py --selftest   # rc=0
$ python3 ci/scripts/check_head_tree_completeness.py --selftest   # rc=0
$ python3 ci/scripts/check_head_tree_completeness.py --root .     # rc=0（5841 路径）
$ python3 ci/scripts/check_ci_gate_parity.py --root .             # rc=0（24 arch gates）
$ python3 ci/scripts/check_doc_references.py --root .             # rc=0
$ python3 ci/scripts/check_doc_ref_content.py --root .            # rc=0（466 条）
```

全量套件的 411 条 PASS 来自合并前 tip `4cf10787`（4.7）。按 AGENTS.md 的合入门禁，全量 `run_guard_selftest.py` 由 verifier 在合入后的 main 上跑。

## 5. 残余与限制

1. 初始 79 条豁免的理由统一为“pre-existing writable global; inject it from the composition root, then remove this entry”。每条应在所属 owner 迁移时改成具体去向，清单只许收缩。
2. 初始豁免由 D-43 工作树的构建生成，不是本分支的完整构建。对象集或符号集若有差异，首次完整构建会以 stale 条目报出。
3. `compile_commands.json` 的 source 映射来自构建系统。恶意构建文件可以把模块对象登记在 `cmd/` 路径下；真实路径判定挡住符号链接，但挡不住构建文件本身撒谎。构建文件不在本守卫的信任边界内。
4. 没有 `.type ... @object` 的汇编全局（`NOTYPE`）与大小为 0 的声明仍不覆盖。当前树没有 `.s`/`.S` 文件。
5. `__` 前缀只豁免已知编译器符号，产品代码里真的叫 `__cache` 的全局会被拦。
6. 守卫依赖完整非 LTO 构建；部分构建、LTO、strip 都会红，这是设计选择。
7. 仓库内没有提交真实 ELF 夹具；真实对象拦截证据是本次运行记录，可复跑但依赖 `/var/tmp/edgec-build/audit-gs/` 下的探针文件。
