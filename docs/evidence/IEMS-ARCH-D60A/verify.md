# IEMS-ARCH-D60a 验证记录：北向 accept 路径去 poll(20ms) 阻塞

- 单元：IEMS-ARCH-D60a（D-60 三项拆分中的 accept 项）
- ticket：`/home/edge/migration/iems-arch-d60a-accept-poll-2026-11-30.md`
- 分支：`worktree-IEMS-ARCH-D60a`
- 基线：`2753d7e8`
- worktree：`/tmp/iems-arch-d60a/wt`
- 红 SHA：`68a2d235`（探针 + ctest 注册）
- 绿 SHA：`a64a52c4`（实现）
- 证据日志：`/tmp/iems-d60a-mut/`

## 结论

VERIFIED。`_north_peer_closed` 不再调用任何带超时的 `poll`；旧客户端仍活时第二路仍被拒，accept 那轮事件循环 0.008–0.012 ms（预算 < 1 ms）；旧客户端 close 后立刻重连能接入。基线同一探针 20.107 / 20.205 ms，红。UDS 公共头与单客户端语义未变。

## 五栏规格到实现/用例的映射

| 规格栏目 | 实现 / 用例 |
| --- | --- |
| 业务规则：accept 回调不阻塞 20 ms；close 后可重连；旧连接活时拒绝第二路 | `cmd/iems/iems_north_listener.c` 的 `_north_peer_closed` 只做非阻塞 peek；用例 A（拒绝）、B（重连） |
| 不变量：accept 路径无带超时 `poll`；判断只依据非阻塞 `recv(MSG_PEEK\|MSG_DONTWAIT)` 或 libuv EOF | 生产 diff 删除 `<poll.h>` 与 `poll(...,20)`，保留 `MSG_PEEK\|MSG_DONTWAIT`；`grep -n "poll("` 为 0 |
| 可观测输出：accept 回调耗时、拒绝/接入、连接数 | 探针打印 `MEASURE live-old-client accept block` 与 `attach calls`；拒绝路径打日志，测试以 attach 计数与客户端 EOF 观测 |
| 验收判据：accept 路径 < 1 ms；close 后立刻重连接入；旧连接未 close 时第二路被拒 | 用例 A 断言 `< 1.0 ms` + attach 不变 + 第二路 EOF；用例 B 断言 attach 1→2；用例 C 断言重连后第三路仍被拒 |
| 非目标：多客户端、UDS 协议变更、D-60b/D-60c | diff 未改协议、未加连接；未触碰 destroy 与 IPC 鉴权路径 |

## 变更文件

```
cmd/iems/iems_north_listener.c        17  -/+
tests/test_iems_north_accept_block.c  253  新增（测试接缝 + 三用例）
tests/CMakeLists.txt                  +21  注册 focused 目标
```

`git diff --stat 2753d7e8..a64a52c4`：3 files changed, 279 insertions(+), 12 deletions(-)。

测试接缝：测试 TU 直接 `#include "../cmd/iems/iems_north_listener.c"`，用桩替换 `io_executor_*`、`bus_orchestrator_attach_io`、`datahub_get_io_pool`、`iems_get_connectivity`、`edge_log_out`，驱动真实 `_on_north_connect`。公共头 `iems_north_listener.h` 未改，无公共 ABI 变化。

## 独立预期推导（来自规格与内核语义，不来自实现输出）

1. **红侧 20 ms**：基线 `_north_peer_closed` 对仍活、无数据的旧 fd 调用 `poll(&pfd, 1, 20)`。`poll` 的超时参数是毫秒，无事件时至少等待 20 ms 才返回 0，因此 accept 回调所在那轮事件循环 >= 20 ms。该推导在跑之前成立，与实测 20.107/20.205 ms 一致。
2. **绿侧 < 1 ms**：验收判据给定预算 1 ms。修复后 accept 路径只有 `uv_accept`、`dup`、`fcntl`、桩 attach、`uv_close` 等本地系统调用，无等待原语，预期远小于 1 ms；实测 0.008–0.012 ms 与推导一致。
3. **重连必须接入**：AF_UNIX `SOCK_STREAM` 的 `close()` 同步在 peer 的接收队列置 EOF；随后 `recv(MSG_PEEK|MSG_DONTWAIT)` 返回 0，`_north_peer_closed` 为真，旧槽位置 stale，新连接 attach。预期 attach 计数 1→2，实测 2。
4. **第二路必须被拒**：旧客户端活且未发数据时 `recv(MSG_PEEK|MSG_DONTWAIT)` 返回 -1/EAGAIN，helper 为假，走拒绝分支；服务端 `uv_close` 已 accept 的 fd，客户端读到 EOF。预期 attach 保持 1 且第二路 EOF，实测一致。

## 红先（`68a2d235`，基线实现）

```
$ cmake --build build --target test_iems_north_accept_block -j4   # rc=0
$ timeout 10 stdbuf -oL ./build/tests/test_iems_north_accept_block
PASS: old client connected
PASS: old client attached
PASS: second client connected
MEASURE live-old-client accept block: 20.107 ms (budget 1.0 ms)
FAIL: accept path blocks < 1 ms
PASS: second client rejected while old client live
PASS: rejected second client sees EOF
PASS: reconnect client connected
MEASURE reconnect attach calls: 2
PASS: reconnect after old client close is accepted
PASS: third client connected
PASS: third client rejected while reconnected client live
PASS: rejected third client sees EOF
RESULT FAIL: 1 failure(s)
rc=1
```

行为用例在基线即绿（拒绝与重连本来就正确），唯一红的是 20 ms 阻塞；这正是本 ticket 要修的点。

## 绿（`a64a52c4`）

```
$ cmake --build build --target test_iems_north_accept_block -j4
[2/2] Linking C executable tests/test_iems_north_accept_block          # rc=0
$ ctest --test-dir build -R '^test_iems_north_accept_block$' --output-on-failure
    Start 428: test_iems_north_accept_block
1/1 Test #428: test_iems_north_accept_block .....   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1                              # rc=0
```

直接运行（三次）：

```
$ ./build/tests/test_iems_north_accept_block
PASS: old client connected
PASS: old client attached
PASS: second client connected
MEASURE live-old-client accept block: 0.012 ms (budget 1.0 ms)
PASS: accept path blocks < 1 ms
PASS: second client rejected while old client live
PASS: rejected second client sees EOF
PASS: reconnect client connected
MEASURE reconnect attach calls: 2
PASS: reconnect after old client close is accepted
PASS: third client connected
PASS: third client rejected while reconnected client live
PASS: rejected third client sees EOF
RESULT PASS: 0 failure(s)
rc=0
```

## 耗时与数字解释

| 状态 | 测点 | 值 | 说明 |
| --- | --- | --- | --- |
| 基线 `68a2d235` | accept 那轮事件循环 | 20.107 / 20.205 ms | 受 `poll` 的 20 ms 超时约束，两次都贴着超时上沿 |
| 修复 `a64a52c4` | 同一测点 | 0.012 / 0.012 / 0.012 ms | 三次独立运行同一二进制 |
| 修复后复跑 | 同一测点 | 0.010 / 0.008 ms | 恢复变异后的复绿运行 |

- 上限来源：基线是 `poll(&pfd,1,20)` 的超时；修复后是本地系统调用（`accept4`、`dup`、`fcntl`、`epoll`）加桩调用，无等待。两次基线值差 0.098 ms 是调度噪声，远小于 20 ms 效应；绿侧 0.008–0.012 ms 的 0.004 ms 抖动同样远小于 1 ms 预算。
- 测法：探针把第二路连接排入监听 backlog 后，逐轮 `uv_run(UV_RUN_NOWAIT)` 并计时；取到达第二路 EOF 前的最大单轮耗时。基线中 accept 回调内联 20 ms 等待，修复后该轮只剩系统调用。
- 排除的混淆项：探针 loop 内只有监听 fd（旧客户端句柄被桩接管，不注册 watcher），无定时器；耗时不可能来自其它 watcher。Debug 构建，数字反映阻塞性质而非优化水平。

## 变异记录（红后恢复）

每条：改工作树 → 重建 → focused 运行 → 记录 → `git checkout -- cmd/iems/iems_north_listener.c` → 重建复绿。日志 `/tmp/iems-d60a-mut/m*-{build,run}.log`。

| # | 变异 | 结果 | 关键输出 | 恢复 |
| --- | --- | --- | --- | --- |
| M0 | 恢复基线：`poll(...,20)` 后接 peek | 红 rc=1 | `MEASURE ... 20.205 ms`，`accept path blocks < 1 ms` FAIL | 复绿 rc=0 |
| M1 | 保留 `poll` 但超时 20→0（对照） | 绿 rc=0 | `MEASURE ... 0.012 ms`，RESULT PASS | 复绿 rc=0 |
| M2 | 删除旧连接关闭检测（helper 恒 false） | 红 rc=1 | `reconnect attach calls: 1`，`reconnect after old client close is accepted` FAIL（2 failures） | 复绿 rc=0 |
| M3 | 删除单客户端检查（第二路恒接入） | 红 rc=1 | `second client rejected while old client live` FAIL、`rejected second client sees EOF` FAIL（5 failures，attach 变 2） | 复绿 rc=0 |
| M4 | 仅去掉 `MSG_DONTWAIT`（ticket 字面变异） | 绿 rc=0 | RESULT PASS；见下方说明 | 复绿 rc=0 |
| M4b | 清 `O_NONBLOCK` 后改阻塞 `recv(MSG_PEEK)` | 红 rc=124 | `timeout 5` 终止；输出停在 `PASS: second client connected`，卡在 accept 回调 | 复绿 rc=0 |

M1 是对照：超时改成 0 后探针不红，证明它测的是“等待时长”而不是“代码里是否有 poll”。

M4 说明：ticket 字面要求“把非阻塞 recv 改成阻塞 recv”，但被接管 fd 在 accept 路径已由 libuv 与生产代码设为 `O_NONBLOCK`，单去掉 `MSG_DONTWAIT` 不会阻塞，探针保持绿。探针断言的是可观察的阻塞，不绑定实现细节；M4b 先清 `O_NONBLOCK` 再阻塞 recv，探针按预期红（挂起超时）。即不变量有两层：标志位与调用方式；任一层真正阻塞都会被探针抓住。

## 守卫（改动文件相关六项）

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .    rc=0  No new violations
$ python3 ci/scripts/check_stack_usage.py --root .          rc=0  No new violations
$ python3 ci/scripts/check_alloc_null.py --root .           rc=0  No violations
$ python3 ci/scripts/check_component_boundary.py --root .   rc=0  clean
$ python3 ci/scripts/check_plane_isolation.py --root .      rc=0  No new violations
$ python3 ci/scripts/check_open_closed_plugins.py --root .  rc=0  No new violations
```

`/dev/shm` 未使用；探针 socket 建在 `mkdtemp` 的 `/tmp/iems-d60a-XXXXXX` 下，`fixture_down` 关闭句柄后 `unlink`+`rmdir`。

## 偏离与残余

1. **跨线程 close/重连竞态**：若旧客户端 close 与新连接在真正并发（不同线程/进程）且 FIN 尚未到内核，非阻塞 peek 会把旧连接误判为活，拒绝这一路。代码以 `shortcut:` 注释记录；顺序 close→connect（同线程，本 ticket 验收场景）由用例 B 覆盖。这是去阻塞的必然取舍，ticket 不变量明确允许。
2. **M4 字面变异不红**（见上）：不是探针失效；M4b 证明实际阻塞会被抓住。
3. 只跑 focused 探针与上述六守卫；按指令未跑全量 ctest、ASAN/UBSAN/TSAN、fanalyzer、arch gates。
4. IEC104 北向路径（`iems_north_iec104.c`）未动，属非目标；UDS 协议与单客户端语义未变。
5. 探针以 include 实现 TU 的方式取得测试接缝；未新增生产符号、线程或动态内存（测试桩内的 `calloc` 仅测试使用，守卫 rc=0）。
6. 未 push、未 merge；仅本地提交 `68a2d235`、`a64a52c4` 与证据提交。
