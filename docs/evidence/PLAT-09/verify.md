# PLAT-09 / D-58 验证证据：SBOM 部分 re-pin（cmocka + cyclonedds）

- 基线：`main@5f0eade4`
- 分支：`plat/plat-09-sbom-repin`（worktree `/tmp/edgec-plat-09/wt`）
- 范围：只改 cmocka 与 cyclonedds 的 version + commit_sha；cjson、zlog、libuv、QuickJS 不动。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 已解析到上游 tag commit 的两项（cmocka 2.0.1、cyclonedds 11.0.1）把清单版本与 SHA 更新为 artifact 实际值。 |
| 不变量 | 其余三项版本/SHA 与其 artifacts 字段不变；`check_dependencies.py` 的 40 字符 SHA 约束保持；SBOM 组件数仍为 12；链接集声明不变。 |
| 可观测输出 | `check_dependencies.py` rc；`check_sbom.py` 组件数与 cmocka/cyclonedds 版本；`check_sbom_links.py` rc；`run_guard_selftest.py` 末行。 |
| 验收判据 | `check_dependencies.py --file ci/dependencies.json` rc=0；`check_sbom.py --root .` rc=0 且输出 cmocka 2.0.1 / cyclonedds 11.0.1；`check_sbom_links.py` rc=0；完整 selftest rc=0。 |
| 非目标 | 不处理 cjson（tag SHA 未解析）、zlog（版本宏矛盾）、libuv（dev 快照）、QuickJS（unversioned）；不改代码/构建产物。 |

## 2. 变更（file:line）

`ci/dependencies.json`：

```diff
@@ cmocka (line 32-34)
-      "version": "1.1.7",
-      "commit_sha": "e9fbdf35d1f88efcb15e5111b15112cb9547d065",
+      "version": "2.0.1",
+      "commit_sha": "944dacb80f276e5816eddc6eb79ab86d48f0b3de",
@@ cyclonedds (line 41-43)
-      "version": "0.10.4",
-      "commit_sha": "f1b14285848bb4ee6b60e6e73f3248354c0e6241",
+      "version": "11.0.1",
+      "commit_sha": "e54e991f75a3e67f8e628da3171122e36ea5b872",
```

依据：
- cmocka：`.local/linux-x86_64/include/cmocka_version.h:90,98,105` = 2.0.1；tag `cmocka-2.0.1^{}` = `944dacb8…`（GitLab 可解析，verifier 复核确认）。
- cyclonedds：`.local/linux-x86_64/lib/cmake/CycloneDDS/CycloneDDSConfigVersion.cmake:12` = 11.0.1；`libddsc.so.11.0.1`；tag `11.0.1` = `e54e991f…`（lightweight tag，无 `^{}` 行，verifier 提供）。

## 3. 命令与原始输出

```text
$ python3 ci/scripts/check_dependencies.py --file ci/dependencies.json
✅ [DEPENDENCY_GUARD] All third-party dependencies are strictly locked with 40-char commit SHAs.
dep_rc=0

$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 12 third-party component(s) have license entries.
sbom_rc=0
```

sbom.json 中相关版本：

```text
cjson 1.7.18
libuv 1.48.0
zlog 1.2.16
cmocka 2.0.1
cyclonedds 11.0.1
```

```text
$ python3 ci/scripts/check_sbom_links.py --root . --linked-libs /tmp/edgec-plat-07/linked-libs.txt
✅ [SBOM_LINKS] 10 linked artifact(s) are declared in the SBOM manifests.
links_rc=0
```

完整 guard selftest：

```text
$ python3 ci/scripts/run_guard_selftest.py; echo exit=$?
…（见第 3.1 节原始输出）
exit=0
```

### 3.1 selftest 原始输出摘录

```text
  ✅ [PASS] check_sbom.py (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_sbom.py (Refutation / Bad Fixture correctly caught and rejected)
  ✅ [PASS] check_sbom_links.py (Positive Assertion / Good Fixture passed as expected)
  ✅ [PASS] check_sbom_links.py (Refutation / Bad Fixture correctly caught and rejected)
  ...
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
exit=0
```

## 4. 本分支未处理的项（按 verifier 决定 hold）

| 组件 | 现状 | hold 原因 |
| --- | --- | --- |
| cjson | 清单 1.7.18 / 实际 1.7.19 | tag `v1.7.19` SHA 未解析（GitHub 443 拒绝） |
| zlog | 清单 1.2.16 / 构建路径 1.2.18 / `zlog_version()` 1.2.12 | 版本宏矛盾未解，先 hold |
| libuv | 清单 1.48.0 / artifact 1.51.1-dev | 无 release tag 对应物，按 PLAT-08 方案 A 等重建 |
| quickjs | unversioned | artifact 无版本串，按 PLAT-07 保持 |

## 5. 残余

1. SBOM 目前两项准确、三项仍漂移（cjson/zlog/libuv），QuickJS 无版本；待 SHA 解析与重建后再补。
2. 本次仅改元数据，不涉及构建；全量构建/ctest 未运行（PLAT-06 全量验收仍等 CPU 信号）。
3. cyclonedds 的源码树 `third-party/cyclonedds` 不在当前仓库；清单 SHA 可追溯 tag，但 artifact 重建来源仍需补。

## 6. 复现

```bash
cd /tmp/edgec-plat-09/wt
python3 ci/scripts/check_dependencies.py --file ci/dependencies.json
python3 ci/scripts/check_sbom.py --root .
python3 ci/scripts/check_sbom.py --root . --out /tmp/edgec-plat-09/sbom-out
python3 ci/scripts/check_sbom_links.py --root . --linked-libs /tmp/edgec-plat-07/linked-libs.txt
python3 ci/scripts/run_guard_selftest.py
```
