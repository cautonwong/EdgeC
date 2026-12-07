# DCU-D-18 补测证据（2026-12-01，D-18-tests 轮）

审计输入：`D-18-tests NOT VERIFIED`（缺无 `req_prepare_control` 驱动的拒绝/不降级
测试、缺应答负例）、`D-18-trace NOT VERIFIED`（00:66 引 branch tip）。
本轮只改测试、mutation 清单、规格与 trace，不改生产代码。

- worktree：`/tmp/dcu-D18-tests`，分支 `dcu/D-18-tests`，基线 `2ddf00af`。
- 新增用例：`test_control_without_prepare_control_is_rejected`、
  `test_wrong_addr_9c_is_error`、`test_wrong_ctrl_code_is_error`、
  `test_bad_terminator_is_error`、`test_9c_with_data_is_error`；既有 4 例不变。
- 五栏规格：`docs/evidence/DCU-D-18/spec.md` 第 10 节。

## 1. 构建与 focused

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DENABLE_WEB_BUILD=OFF
-- Configuring done (3.7s)
-- Generating done (2.8s)
rc=0

$ cmake --build build --target test_dcu_control_path -j4
[557/557] Linking C executable tests/test_dcu_control_path
rc=0
```

```
$ ctest --test-dir build -R '^test_dcu_control_path$' --output-on-failure
Test project /tmp/dcu-D18-tests/build
    Start 27: test_dcu_control_path
1/1 Test #27: test_dcu_control_path ............   Passed    3.47 sec

100% tests passed, 0 tests failed out of 1
rc=0
```

直接运行二进制确认 9 例全部执行：

```
$ CMOCKA_MESSAGE_OUTPUT=STDOUT ./build/tests/test_dcu_control_path
[==========] dcu_control_path: Running 9 test(s).
[==========] dcu_control_path: 9 test(s) run.
[  PASSED  ] 9 test(s).
rc=0
```

主机负载说明：一次重跑在 load average ~8（4 核，其它 worktree 重活）时
`test_verified_9c_is_success` 以 `timed_out=1 cb=1/-3 frames=0` 失败；该用例 setup 的
5 s watchdog 与慢 setup 竞争，属既有测试装置在主机争用下的时序抖动，不是控制路径
行为变化。同一二进制紧接着重跑两次均 rc=0（3.47 s / 3.26 s），见
`/tmp/dcu-D18-tests-refocus-1.log`、`/tmp/dcu-D18-tests-refocus-2.log`。

## 2. 应答负例的独立预期

假表按 DL/T 645-2007 7.13 手工组帧；表地址由 `"563412"` 按低字节先 BCD 得
`12 34 56 00 00 00`，请求 N1=0x1A。四例期望均来自帧规则，不取自实现输出：

| 用例 | 假表回帧 | 失败点 |
| --- | --- | --- |
| `test_wrong_addr_9c_is_error` | `68 12 34 56 00 00 FF 68 9C 00 CS 16` | 表地址不符 |
| `test_wrong_ctrl_code_is_error` | `68 addr 68 94 00 CS 16` | 控制码不是 9C/DC |
| `test_bad_terminator_is_error` | `68 addr 68 9C 00 CS 17` | 末字节非 0x16 |
| `test_9c_with_data_is_error` | `68 addr 68 9C 01 00 CS 16` | 9C 的 L=1（正常应答 L=0） |

每例断言：回调恰好一次且 `status != 0`、PTY 请求帧 1 帧、`g_raw_io_calls == 0`。
原始运行记录见第 1 节（9/9 通过）。

## 3. Mutation guard（DCU-D18-control-capability-gate）

清单行：文件 `modules/edge_io/src/requests/req_driver_legacy.c`，变异把
“`req_prepare_control == NULL` 即拒绝”的控制分支门控去掉，使控制请求落入
`req_prepare`/`req_encode` 读/写路径；目标 `test_dcu_control_path`；过滤
`test_control_without_prepare_control_is_rejected`。

```
$ python3 ci/scripts/run_mutation_guards.py --build build --only DCU-D18-control-capability-gate
=== Mutation guards: 1 entries, build /tmp/dcu-D18-tests/build ===

[MUTATION] DCU-D18-control-capability-gate (modules/edge_io/src/requests/req_driver_legacy.c)
  [mutate] modules/edge_io/src/requests/req_driver_legacy.c: 1 occurrence replaced
  [mutated] build rc=0, test rc=8
  [restore] modules/edge_io/src/requests/req_driver_legacy.c: original bytes and hash verified
  [restored] build rc=0, test rc=0
✅ [MUTATION] DCU-D18-control-capability-gate: red under mutation (rc=8), green after restore

✅ [MUTATION_GUARDS] 1/1 guards sensitive, build refreshed
rc=0
```

变异下的失败详情（同一变异手工复现，随后按字节恢复并重建验证）：

```
$ CMOCKA_TEST_FILTER=test_control_without_prepare_control_is_rejected \
    ctest --test-dir build -R '^test_dcu_control_path$' --output-on-failure
1/1 Test #27: test_dcu_control_path ............***Failed    0.25 sec
[ RUN      ] test_control_without_prepare_control_is_rejected
[  ERROR   ] --- 1 != 0
[   LINE   ] --- /tmp/dcu-D18-tests/tests/test_dcu_control_path.c:488: error: Failure!
[  FAILED  ] test_control_without_prepare_control_is_rejected
test rc=8
[restore] original bytes and hash verified
restore build rc=0, restore test rc=0
```

`1 != 0` 是 `g_mock_prepare_calls` 断言：变异后控制请求确实降级调用了 mock 的
`req_prepare`，测试按预期变红。原始输出另存 `/tmp/dcu-D18-tests-mutation.log`、
`/tmp/dcu-D18-tests-mutated-detail.log`。

## 4. ASAN

```
$ cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DENABLE_ASAN=ON -DENABLE_WEB_BUILD=OFF
rc=0

$ cmake --build build-asan --target test_dcu_control_path -j4
[557/557] Linking C executable tests/test_dcu_control_path
rc=0

$ ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ctest --test-dir build-asan -R '^test_dcu_control_path$' --output-on-failure
1/1 Test #27: test_dcu_control_path ............   Passed    4.06 sec

100% tests passed, 0 tests failed out of 1
rc=0
```

无 sanitizer/leak 报告。原始输出 `/tmp/dcu-D18-tests-asan-config.log`、
`/tmp/dcu-D18-tests-asan-build.log`、`/tmp/dcu-D18-tests-asan.log`。

## 5. 范围与 trace

```
$ git diff --stat
 ci/mutation_guards.tsv                |   1 +
 docs/architecture/00-debt-register.md |   2 +-
 docs/evidence/DCU-D-18/spec.md        |  20 +++++
 tests/test_dcu_control_path.c         | 149 ++++++++++++++++++++++++++++++++++
 4 files changed, 171 insertions(+), 1 deletion(-)
```

本文件 `docs/evidence/DCU-D-18/tests.md` 为本轮新增证据，不在上面的提交前 diff 内。

生产控制路径 `modules/edge_io/src/requests/req_driver_legacy.c` 无 diff；
mutation 运行后源文件按字节恢复（runner 与手工复现均校验 sha256）。

`00-debt-register.md` D-18 行改为
`DCU-D-18 merge 2ddf00af（code 6590afe8，evidence docs/evidence/DCU-D-18/）`，
保留原 code 与 evidence 路径。
