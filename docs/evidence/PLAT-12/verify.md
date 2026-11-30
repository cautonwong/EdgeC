# PLAT-12 / D-02 验证证据：cmocka 只随测试查找 + CI 选项名收口

- 基线：`main@e27c6798`
- 分支：`plat/plat-12-cmocka-ci`（worktree `/tmp/edgec-plat-12/wt`）
- 变更：`find_package(cmocka REQUIRED)` 从顶层依赖列表移入“默认全产品（含 tests）”分支；`.github/workflows/ci.yml:327` 的 `-DENABLE_UI=ON` 改为 `-DENABLE_WEB_BUILD=ON`。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | `-DEDGEC_PRODUCT=<p>` 不要求 cmocka；默认全产品构建（add_subdirectory(tests)）仍要求 cmocka；CI 配置使用真实选项名。 |
| 不变量 | 单产品模式仍跳过 tests/fuzz；默认构建目标集合不变；`tests/CMakeLists.txt` 的 `cmocka::cmocka` 链接保持；其他 10 个 find_package 不动。 |
| 可观测输出 | `-DCMAKE_DISABLE_FIND_PACKAGE_cmocka=ON` 下 iems configure 退出码；默认 configure 的 CMake Error；iems build 退出码与 build.ninja 中 cmocka/test 引用数；parity guard 退出码。 |
| 验收判据 | iems + disable cmocka configure rc=0 且 build 成功；默认 + disable cmocka configure 明确报 cmocka REQUIRED 不可禁用；`check_ci_gate_parity.py` rc=0；默认全量 build/ctest 待 dcu 信号后补。 |
| 非目标 | 不删除 cmocka 依赖（默认构建仍需要）；不改 tests 链接逻辑；不改其他 CI 步骤。 |

## 2. 变更（file:line）

- `CMakeLists.txt`：删除顶层 `find_package(cmocka REQUIRED)`（原第 51 行）。
- `CMakeLists.txt:303-308`：在默认分支 `enable_testing()` 之后、`add_subdirectory(tests)` 之前加入：

```cmake
    enable_testing()
    # cmocka is linked only by tests/ (tests/CMakeLists.txt); keep it out of the
    # top-level dependency list so -DEDGEC_PRODUCT=<p> does not require the test
    # framework, while the default all-product build still does.
    find_package(cmocka REQUIRED)
    add_subdirectory(tests)
```

- `.github/workflows/ci.yml:327`：`-DENABLE_UI=ON` → `-DENABLE_WEB_BUILD=ON`。

## 3. 命令与原始输出

### 3.1 iems 单产品 + 禁用 cmocka（应成功）

```text
$ cmake -S . -B /tmp/edgec-plat-12/build-iems-nocmocka -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF \
        -DEDGEC_PRODUCT=iems -DCMAKE_DISABLE_FIND_PACKAGE_cmocka=ON
-- [Build] Single-product mode: iems (CONF_FILE=…/cmd/iems/prj.conf)
-- Configuring done (2.8s)
iems_nocmocka_exit=0

$ ninja -C /tmp/edgec-plat-12/build-iems-nocmocka -j4
[513/513] Linking C executable tools/appctl/appctl
iems_build_exit=0
```

单产品 build.ninja 中 cmocka/测试引用（排除目录名 `build-iems-nocmocka` 的字符串干扰，用 Python 统计）：

```text
cmocka::cmocka 0
cmocka_DIR 0
libcmocka 0
test_ 0
```

### 3.2 默认全产品 + 禁用 cmocka（应明确失败）

```text
$ cmake -S . -B /tmp/edgec-plat-12/build-default-nocmocka -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF \
        -DCMAKE_DISABLE_FIND_PACKAGE_cmocka=ON
CMake Error at CMakeLists.txt:307 (find_package):
  find_package for module cmocka called with REQUIRED, but
  CMAKE_DISABLE_FIND_PACKAGE_cmocka is enabled.  A REQUIRED package cannot be
  disabled.
-- Configuring incomplete, errors occurred!
default_nocmocka_exit=1
```

证明默认（含 tests）构建仍然要求 cmocka，且错误定位到新增的 find_package 行。

### 3.3 CI 门禁一致性

```text
$ python3 ci/scripts/check_ci_gate_parity.py
✅ [CI_GATE_PARITY] local runner matches CI (21 arch gates, 4 formal gates)
parity_rc=0
```

## 4. 待办（dcu 信号后）

1. 默认干净 Release 全产品构建（含 tests）与全量 ctest。
2. `run_guard_selftest.py` 复跑。
3. 通过后由 docs-only 变更把 `00-debt-register.md` 的 D-02 从“部分完成”改为“已修复”。

## 5. 残余

1. 默认全产品构建仍要求 cmocka（这是本单元刻意保留的行为）；单产品模式不再要求。
2. `tests/CMakeLists.txt` 仍直接链接 `cmocka::cmocka`（预期）；若未来 fuzz 需要 cmocka 需另行处理。
3. 本单元未跑全量构建/ctest，等 dcu SRP 批次结束。
