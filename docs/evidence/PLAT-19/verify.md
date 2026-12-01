# PLAT-19 验证证据：三个守卫的对抗缺口加固

- 基线：`main@1a5bb3e4`
- 分支：`plat/plat-19-guard-hardening`（worktree `/tmp/edgec-plat-19/wt`）
- 结论：`check_sbom_artifacts.py` 拒绝逃逸 `path` 与非字符串 `artifacts`；`check_python_lock.py` 拒绝规范化重名与不以数字开头的版本；`check_sbom_links.py` 拒绝空列表与含路径分隔符的行。真实树三个守卫 rc=0，六组新坏夹具各 rc=1 且命中预期错误串，`run_guard_selftest.py` rc=0。未跑构建（CPU 轻任务）。

## 1. 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | SBOM 与锁文件守卫必须在清单畸形时失败，而不是把恶意/错误配置当成“正常但缺产物”。具体：`path` 必须是解析后仍位于仓库根内的相对路径；`artifacts` 必须是非空字符串列表；锁文件不得有规范化后重名包，版本必须以数字开头；linked-libs 列表不得为空，行内不得含 `/` 或 `\`。 |
| 不变量 | 正确清单仍通过；不改变各守卫对既有合法输入的行为（真实树 rc=0）；不改 manifest 内容；不放松既有断言；不跑构建。 |
| 可观测输出 | 守卫 rc 与错误串：路径逃逸/绝对路径、`artifacts` 类型、锁文件重复包与非法版本、空列表、含分隔符行；`expect_bad` 子串命中。 |
| 验收判据 | 真实树 `check_sbom_artifacts.py`、`check_python_lock.py`、`check_sbom_links.py`（good 夹具清单）各 rc=0；六组新坏夹具各 rc=1 且输出含预期原因；`run_guard_selftest.py` rc=0。 |
| 非目标 | 不改 SBOM manifest 与 requirements.lock；不改既有夹具与既有 selftest 条目；不做路径规范化重写或 basename 碰撞消解；不跑全量构建。 |

## 2. 变更（file:line）

- `ci/scripts/check_sbom_artifacts.py`
  - `_base_inside_root()`（:41）：拒绝绝对路径、空路径与 realpath 逃出仓库根的 `path`；
  - 条目循环（:82-88）：`artifacts` 必须是列表且元素为非空字符串，`path` 必须位于根内，否则报错并跳过该条目。
- `ci/scripts/check_python_lock.py`
  - `VERSION_RE`（:22）：版本需匹配 `^[0-9][0-9A-Za-z.+!_-]*$`；
  - `_parse_lock()`（:102-112）：版本校验并入 invalid pinned requirement；规范化重名（大小写/`_`/`.` 折叠后）报 `duplicate locked package` 并给首次行号。
- `ci/scripts/check_sbom_links.py`
  - 读取循环（:50-58）：逐行检查，含 `/` 或 `\` 的行报 `bare artifact name`；
  - :64-71：存在非法行时 rc=1；`linked` 为空时报 `linked-library list is empty` 并 rc=1。
- `ci/scripts/run_guard_selftest.py`：新增 6 组正反用例（:503、:511、:527、:535、:567、:575），沿用各自既有 good 夹具。
- 新夹具（均为负例）：
  - `tests/guards/fixtures/bad_sbom_artifacts_path_escape/`：`../../outside` 与 `/opt/vendor` 两个条目；
  - `tests/guards/fixtures/bad_sbom_artifacts_bad_type/`：`artifacts` 为字符串与含空字符串列表各一条；
  - `tests/guards/fixtures/bad_python_lock_duplicate/`：`Foo_Bar` 与 `foo-bar` 规范化重名；
  - `tests/guards/fixtures/bad_python_lock_version/`：`libfoo==beta1`；
  - `tests/guards/fixtures/bad_sbom_links_empty/`：空 linked-libs.txt；
  - `tests/guards/fixtures/bad_sbom_links_path/`：`lib/libfoo.a` 带路径分隔符。

## 3. 命令与原始输出

### 3.1 新坏夹具逐项

```text
$ python3 ci/scripts/check_sbom_artifacts.py --root tests/guards/fixtures/bad_sbom_artifacts_path_escape
❌ [SBOM_ARTIFACTS] 2 violation(s):
  - escape: `path` must be a repo-relative directory inside the root: '../../outside'
  - absolute: `path` must be a repo-relative directory inside the root: '/opt/vendor'
rc=1
$ python3 ci/scripts/check_sbom_artifacts.py --root tests/guards/fixtures/bad_sbom_artifacts_bad_type
❌ [SBOM_ARTIFACTS] 2 violation(s):
  - string-artifacts: `artifacts` must be a list of non-empty strings
  - empty-artifact: `artifacts` must be a list of non-empty strings
rc=1
$ python3 ci/scripts/check_python_lock.py --root tests/guards/fixtures/bad_python_lock_duplicate
❌ [PYTHON_LOCK] 1 violation(s):
  - …/requirements.lock:7: duplicate locked package `foo-bar` (first at line 4)
rc=1
$ python3 ci/scripts/check_python_lock.py --root tests/guards/fixtures/bad_python_lock_version
❌ [PYTHON_LOCK] 4 violation(s):
  - …/requirements.lock:1: invalid pinned requirement: libfoo==beta1
  - …（hash 行失去归属、顶层包缺失等连带问题）
rc=1
$ python3 ci/scripts/check_sbom_links.py --root tests/guards/fixtures/bad_sbom_links_empty
❌ [SBOM_LINKS] linked-library list is empty: …/linked-libs.txt
rc=1
$ python3 ci/scripts/check_sbom_links.py --root tests/guards/fixtures/bad_sbom_links_path
❌ [SBOM_LINKS] 1 invalid linked-library line(s):
  - …/linked-libs.txt:1: expected a bare artifact name, got 'lib/libfoo.a'
rc=1
```

### 3.2 真实树与 good 夹具

```text
$ python3 ci/scripts/check_sbom_artifacts.py --root .
✅ [SBOM_ARTIFACTS] 10 artifact(s) exist in both prefixes (2 system artifact(s) skipped).  # rc=0
$ python3 ci/scripts/check_python_lock.py --root .
✅ [PYTHON_LOCK] 15 top-level package(s) and 33 locked package(s) are pinned with sha256 hashes.  # rc=0
$ python3 ci/scripts/check_sbom_links.py --root tests/guards/fixtures/good_sbom_links
✅ [SBOM_LINKS] 2 linked artifact(s) are declared in the SBOM manifests.  # rc=0
```

### 3.3 guard selftest

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [PASS] check_sbom_links.py (empty list) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_sbom_links.py (empty list) (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_sbom_links.py (path separator) …（同两组）
  ✅ [PASS] check_sbom_artifacts.py (path escape) …（同两组）
  ✅ [PASS] check_sbom_artifacts.py (artifacts type) …（同两组）
  ✅ [PASS] check_python_lock.py (duplicate) …（同两组）
  ✅ [PASS] check_python_lock.py (version) …（同两组）
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_rc=0（339 条 [PASS]）
```

`git status` 提交前仅本单元文件；提交后为空。

## 4. 残余与限制

1. `check_sbom_links.py` 仍按 basename 比对：声明给 A 包的 `libfoo.a` 也能满足 B 包同名产物；已写入脚本 docstring，跨包同名需另立规则（例如 path+name 联合键）。
2. `check_sbom_artifacts.py` 对含 `/` 的 artifact 名仍以 `missing` 报出（既有行为），未新增单独的 unsafe 错误类型。
3. 版本规则是语法检查（以数字开头 + 允许 `+-!._` 与字母数字），不校验 PEP 440 全语法；`beta1` 之类被拒即目标。
4. 已由 P19-S1（§5）覆盖：产物文件及其路径中间目录的符号链接按 realpath 校验，必须仍位于仓库根内。

## 5. 追加：P19-S1 artifact 符号链接逃逸（2026-12-01）

- 基线：`main@6a11309b`；分支 `fix/p19s1-artifact-symlink`（worktree `/tmp/edgec-p19s1/wt`）。
- 缺口：两个 arch 的 `.local/.../lib/libevil.a` 均符号链接到 `/etc/passwd`，manifest 声明 `libevil.a` 时旧实现 rc=0（`os.path.isfile` 跟随链接）。
- 修法：新增 `_file_inside_root()`（`check_sbom_artifacts.py:55`），对 `realpath(root)` 与 `realpath(文件)` 做 commonpath；`_artifact_exists`（:71、:75）在 `isfile` 成立后再校验，不满足即视为不可用。内部版本化 symlink（`libversioned.so -> libversioned.so.1`，target 在根内）放行。
- 夹具：
  - 坏例 `tests/guards/fixtures/bad_sbom_artifacts_symlink/`：两个 arch 的 `libevil.a` → `/etc/passwd`；
  - 好例 `tests/guards/fixtures/good_sbom_artifacts/`：新增 `libversioned.so -> libversioned.so.1`（两 arch，target 为根内真实文件），manifest 增加 `versioned` 条目；
  - `run_guard_selftest.py:543` 新增正反断言（good 侧同时覆盖内部版本化 symlink）。
- 命令与输出：

```text
$ python3 ci/scripts/check_sbom_artifacts.py --root tests/guards/fixtures/bad_sbom_artifacts_symlink
❌ [SBOM_ARTIFACTS] 1 violation(s):
  - evil: artifact `libevil.a` missing (expected .local/<arch>/{lib|bin}/libevil.a)
bad_rc=1
$ python3 ci/scripts/check_sbom_artifacts.py --root tests/guards/fixtures/good_sbom_artifacts
✅ [SBOM_ARTIFACTS] 3 artifact(s) exist in both prefixes (1 system artifact(s) skipped).
good_rc=0
$ python3 ci/scripts/check_sbom_artifacts.py --root .
✅ [SBOM_ARTIFACTS] 10 artifact(s) exist in both prefixes (2 system artifact(s) skipped).
live_rc=0
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [PASS] check_sbom_artifacts.py (artifact symlink) (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_sbom_artifacts.py (artifact symlink) (Refutation / Bad Fixture correctly caught and rejected)
🎉 … PASSED successfully!
selftest_rc=0（347 条 [PASS]）
```

- 残余：逃逸仍以既有 `missing` 文案报出（未新增独立错误类型）；白名单式内部链接只按 realpath 判定，不校验链接目标是否为同一产物版本。
