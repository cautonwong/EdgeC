# PLAT-17 / D-58 验证证据：SBOM artifact 存在性守卫

- 基线：`main@e39d3494`（发送前合并了前进后的 main，见 §5）
- 分支：`plat/plat-17-sbom-artifacts`（worktree `/tmp/edgec-plat-17/wt`）
- 结论：新增 `check_sbom_artifacts.py` 守卫并通过真实树/夹具/selftest；A 段 cJSON/zlog re-pin 因 GitHub 不可达按指示跳过清单修改，探测原始输出见 §2。

## 1. 五栏规格

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 两份 SBOM 清单中声明的每个 `.local` artifact 必须在 `linux-x86_64` 与 `linux-aarch64` 前缀的 `lib/` 或 `bin/` 下真实存在；`source: system` 的组件显式跳过并计数；带 `path` 的条目按仓库相对路径解析。 |
| 不变量 | 不修改 `.local`、不重建 artifact、不改 CI workflow；系统组件不被静默当成已校验；artifact 名不允许路径分隔符/绝对路径。 |
| 可观测输出 | 守卫 rc 与成功计数（真实树 10 个 artifact + 2 个 system 跳过）；坏夹具错误串（含组件名与 artifact 名）；selftest 正反断言。 |
| 验收判据 | 真实树 rc=0；好夹具 rc=0；坏夹具 rc=1 且错误串含 `libmissing.a`；`run_guard_selftest.py` rc=0；提交后 `git status` 空。 |
| 非目标 | 不验证 artifact 内容/哈希；不验证链接集（由 `check_sbom_links.py` 负责）；不联网更新 cJSON/zlog 版本。 |

## 2. A 段：cJSON/zlog re-pin 探测（跳过清单修改）

探测命令与原始输出（timeout 25s）：

```text
$ git ls-remote --tags https://github.com/DaveGamble/cJSON 'refs/tags/v1.7.19*'
fatal: unable to access 'https://github.com/DaveGamble/cJSON/': Failed to connect to github.com port 443 after 21047 ms: Connection refused
cjson_rc=128

$ git ls-remote --tags https://github.com/HardySimpson/zlog 'refs/tags/1.2.18*'
fatal: unable to access 'https://github.com/HardySimpson/zlog/': Failed to connect to github.com port 443 after 21034 ms: Connection refused
zlog_rc=128
```

按指示：**不猜 SHA，不修改 `ci/dependencies.json`**。cJSON 保持 1.7.18、zlog 保持 1.2.16；libuv 仍按 `plat-07-sbom-repin-proposal-2026-11-30.md` 方案 A（按已钉 1.48.0 SHA 重建 `.local`）待办。

基线门禁（未改动清单）：

```text
$ python3 ci/scripts/check_dependencies.py --file ci/dependencies.json
✅ [DEPENDENCY_GUARD] All third-party dependencies are strictly locked with 40-char commit SHAs.
dep_rc=0
$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 12 third-party component(s) have license entries.
sbom_rc=0
```

## 3. B 段：`check_sbom_artifacts.py`

### 3.1 规则（`ci/scripts/check_sbom_artifacts.py`）

- 读取 `ci/dependencies.json` 的 `dependencies[].artifacts` 与 `ci/local-components.json` 的 `components[].artifacts`。
- `source == "system"`（OpenSSL）：显式跳过并计数（:67），不当作已校验。
- 条目带 `path`：按 `<root>/<path>/<artifact>` 解析（:39-43）。
- 默认：artifact 必须同时存在于 `.local/linux-x86_64/{lib,bin}/` 与 `.local/linux-aarch64/{lib,bin}/`（:22、:39-48）。
- 含 `/`、空、`.`/`..` 的 artifact 名直接判失败，防止路径穿越。
- 未知 `source` 报错（:71）。

### 3.2 夹具与 selftest

- 好夹具：`tests/guards/fixtures/good_sbom_artifacts`（libfoo.a、libbar.so 两 arch + system 组件）。
- 坏夹具：`tests/guards/fixtures/bad_sbom_artifacts_missing`（声明 `libmissing.a`）。
- 注册：`ci/scripts/run_guard_selftest.py:502-509`。

```text
$ python3 ci/scripts/check_sbom_artifacts.py --root .
✅ [SBOM_ARTIFACTS] 10 artifact(s) exist in both prefixes (2 system artifact(s) skipped).
real_rc=0

$ … --root tests/guards/fixtures/good_sbom_artifacts
✅ [SBOM_ARTIFACTS] 2 artifact(s) exist in both prefixes (1 system artifact(s) skipped).
good_rc=0

$ … --root tests/guards/fixtures/bad_sbom_artifacts_missing
❌ [SBOM_ARTIFACTS] 1 violation(s):
  - broken: artifact `libmissing.a` missing (expected .local/<arch>/{lib|bin}/libmissing.a)
bad_rc=1
```

### 3.3 guard selftest

```text
$ python3 ci/scripts/run_guard_selftest.py
  ✅ [PASS] check_sbom_artifacts.py (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_sbom_artifacts.py (Refutation / Bad Fixture correctly caught and rejected)
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
selftest_exit=0
```

## 4. 残余

1. cJSON 1.7.19 / zlog 1.2.18 的 tag SHA 仍未解析（GitHub 443 拒绝）；清单保持旧值，待网络可达时按 PLAT-08 提案更新。
2. 守卫只校验清单声明的 artifact 是否存在，不校验内容哈希或实际链接（后者由 `check_sbom_links.py` 负责）。
3. `source: system` 的 artifact（OpenSSL）不检查本机是否存在；这是显式规则并在输出中计数。
4. 未跑全量构建/ctest；本单元不改 C 代码与构建逻辑。

## 5. main 前进处理

发送前 main 从 `e39d3494` 前进到 `efc4d698`；按要求先 `git merge main` 到本分支（merge commit `b6af3bf7`）。合并后复跑：`check_sbom_artifacts` rc=0（10 artifact / 2 system 跳过）、`check_dependencies` rc=0、`check_sbom` 12 组件 rc=0、`run_guard_selftest` rc=0、`git status` 空。

## 6. 复现

```bash
cd /tmp/edgec-plat-17/wt
python3 ci/scripts/check_sbom_artifacts.py --root .
python3 ci/scripts/check_sbom_artifacts.py --root tests/guards/fixtures/good_sbom_artifacts
python3 ci/scripts/check_sbom_artifacts.py --root tests/guards/fixtures/bad_sbom_artifacts_missing
python3 ci/scripts/run_guard_selftest.py
```
