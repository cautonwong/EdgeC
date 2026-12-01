# IEMS-ARCH-D60c 验证记录：每次 IPC 鉴权同步 SQLite 的主循环阻塞测量

- 单元：IEMS-ARCH-D60c（D-60 三项拆分中的鉴权项）
- ticket：`/home/edge/migration/iems-arch-d60c-ipc-auth-measure-2026-11-30.md`
- 分支：`worktree-IEMS-ARCH-D60c`
- 基线：`fde6558e`
- worktree：`/tmp/iems-arch-d60c/wt`
- 探针 SHA：`66f1816f`（`test(iems): measure app host authz on the main loop`）
- 生产代码：未改。authz 模型、schema、公共 ABI、app host 协议均未动。

## 结论

VERIFIED（测量后不改）。`authz_check` 确实运行在主事件循环上，但一次同步检查的 p50 为 0.040 ms，无抢占样本的 p99 为 0.16–0.44 ms（最终探针 5 次运行），低于 1 ms 预算。因此不加缓存、不加异步路径。拒绝路径仍返回 `denied_revoked` / `denied_not_granted`。探针保留为回归守卫。

否决变化的依据是测量，不是读代码：把 2 ms `nanosleep` 放进生产 `authz_check` 后，同一探针的 clean p99 升到 16.99 ms 并转红（M4）。探针对超过预算的阻塞有感度。

## 主循环判断

源码调用链只有一条，全部在 `uv_default_loop()` 的线程上：

| 位置 | 事实 |
| --- | --- |
| `cmd/iems/main.c:43` | `uv_loop_t* loop = uv_default_loop();` |
| `cmd/iems/iems_app.c:537` | `iems_app_runtime_create(loop, &runtime_cfg)` 把主循环交给 app runtime |
| `cmd/iems/iems_app_runtime.c:515` | `app_host_server_create_ex(rt->loop, fds[0], &app->ports, ...)` |
| `modules/edge_app_host/src/app_host_server.c:1140` | `uv_read_start(..., on_read)` 把 IPC 管道挂到同一循环 |
| `modules/edge_app_host/src/app_host_server.c:1020,1060` | `on_read` 循环解析帧并调用 `handle_frame` |
| `modules/edge_app_host/src/app_host_server.c:702,710` | `handle_read` 调 `ports->read` |
| `cmd/iems/iems_app_host_ports.c:134,142` | `host_read` 调 `authz_check` |
| `cmd/iems/iems_app_host_ports.c:27-34` | `authz_check` 每次新建 repo/engine，再 `edge_authz_check` |
| `adapters/sqlite_adapters/src/edge_authz_sqlite.c:18-107` | 每条路径执行 `app_grant`、`point_profile`、`publisher_trust` 三个同步 SELECT |

`host_publish` 在 `cmd/iems/iems_app_host_ports.c:264` 调同一个 `authz_check`；`host_allow`（订阅投递前复核）在 `:163` 调同一个函数。三处都在 loop 线程。

运行时佐证：探针把 `ports.read` 的 vtable 包装一层，在真实 IPC 读回调内比较 `pthread_self()` 与 loop 线程。5 次运行都是 1000/1000 次调用在同一线程，日志行为 `MEASURE port read ran on loop thread: 1000/1000 calls`。

## 测量方法

`tests/test_iems_app_host_ports.c` 新增 `test_host_ports_authz_loop_measure`：

1. 用真实 `app_host_server_create` 把一个 socketpair 的服务端挂到 `uv_loop`。测试线程写 4 字节大端长度加 JSON 的 `point_read` 帧，走真实 `on_read -> handle_frame -> handle_read -> ports->read -> host_read -> authz_check`。
2. 包装 `ports.read` 一项，在回调内部用 `uv_hrtime()` 计时。这段墙钟就是该次调用占用 loop 的时间，其它回调在这段时间内无法运行。
3. `app_grant`、`point_profile`、`publisher_trust` 三张表各插一行，让检查走满三个 SELECT，而不是提前短路。
4. 100 次预热后记录 1000 次端口调用。另用同一 `edge_authz_sqlite` repo 直接跑 2000 次 `edge_authz_check`，隔离管道与 cJSON 开销，得到纯鉴权耗时。
5. 每次采样用 `getrusage(RUSAGE_THREAD).ru_nivcsw` 判断线程是否被非自愿抢占。clean 样本是未被抢占的样本；clean p99 是验收数。全部样本的 wall p99/max 与线程 CPU 时间同时打印，用来识别宿主机负载。
6. 断言：clean p99 < 1 ms；拒绝码精确匹配；运行线程等于 loop 线程。

为什么用 clean p99：测量时宿主机 load 5–16（多个并发构建）。被抢占样本的墙钟测的是调度器，不是鉴权代码。M4 的 `nanosleep` 带零 CPU、且不含非自愿切换，clean p99 仍转红，说明过滤不会放过真实阻塞。

## 命令与原始输出

配置与构建（worktree 内）：

```
$ cd /tmp/iems-arch-d60c/wt/build
$ cmake .. -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON   # rc=0
$ cmake --build . --target test_iems_app_host_ports -j4                            # rc=0
```

Focused ctest：

```
$ cd /tmp/iems-arch-d60c/wt
$ ctest --test-dir build -R '^test_iems_app_host_ports$' --output-on-failure
    Start 91: test_iems_app_host_ports
1/1 Test #91: test_iems_app_host_ports .........   Passed    2.36 sec

100% tests passed, 0 tests failed out of 1
Total Test time (real) =   2.37 sec                                              # rc=0
```

直接运行，本次最干净的一次（load 5.61）：

```
$ ./build/tests/test_iems_app_host_ports
MEASURE port read (IPC callback) n=1000 preempted=0 wall p50=0.0352 p99=0.1601 max=0.8897 ms; cpu p50=0.0356 p99=0.1616 max=0.8915 ms; clean p99=0.1601 ms
MEASURE authz_check (3 SELECTs)  n=2000 preempted=1 wall p50=0.0347 p99=0.1070 max=1.0004 ms; cpu p50=0.0351 p99=0.1118 max=1.0010 ms; clean p99=0.1112 ms
MEASURE port read ran on loop thread: 1000/1000 calls
MEASURE denied read after revoke: denied_revoked
MEASURE denied read without grant: denied_not_granted
MEASURE denied publish after revoke: denied_revoked
[  PASSED  ] 5 test(s).                                                          # rc=0
```

高负载的一次（load 5.23，21% 样本被抢占），同一探针仍绿：

```
MEASURE port read (IPC callback) n=1000 preempted=134 wall p50=0.0677 p99=4.8845 max=23.4419 ms; cpu p50=0.0675 p99=2.0749 max=6.3807 ms; clean p99=0.4430 ms
MEASURE authz_check (3 SELECTs)  n=2000 preempted=385 wall p50=0.0528 p99=0.9236 max=8.2758 ms; cpu p50=0.0529 p99=0.5211 max=3.1022 ms; clean p99=0.2230 ms
[  PASSED  ] 5 test(s).
```

## p50 / p99（最终探针 `66f1816f`，5 次运行）

`n=1000`（端口调用）与 `n=2000`（直接鉴权）。单位 ms。

| # | load | port p50 | port clean p99 | authz p50 | authz clean p99 | preempted port/authz |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 5.23 | 0.0677 | 0.4430 | 0.0528 | 0.2230 | 134 / 385 |
| 2 | 5.61 | 0.0352 | 0.1601 | 0.0347 | 0.1112 | 0 / 1 |
| 3 | 5.61 | 0.0395 | 0.2122 | 0.0407 | 0.2194 | 1 / 2 |
| 4 | 5.59 | 0.0400 | 0.2398 | 0.0540 | 0.2485 | 160 / 264 |
| 5 | 5.59 | 0.0522 | 0.1783 | 0.0417 | 0.2016 | 212 / 237 |

- port p50 中位数 0.0400，范围 0.0352–0.0677。
- port clean p99 中位数 0.2122，范围 0.1601–0.4430，预算 1.0。
- authz p50 中位数 0.0417，范围 0.0347–0.0540。
- authz clean p99 中位数 0.2194，范围 0.1112–0.2485，预算 1.0。
- 上限来源：clean 样本里是 SQLite 三个 prepared SELECT 加 cJSON scope 解析，运行在单核 CPU 上；被抢占样本的墙钟上限是宿主机调度，不是代码。CPU p99 在 0.16–2.07 ms 之间随并发构建波动，clean 墙钟始终 < 0.45 ms。

## 拒绝用例

同一次运行直接调端口，结果精确匹配：

| 场景 | 结果 |
| --- | --- |
| `demo` 的 `tags.read` 被撤销后读 `U_A` | `-1`，`denied_revoked` |
| `stranger` 无 `tags.read` 授权读 `U_A` | `-1`，`denied_not_granted` |
| `demo` 的 `points.publish` 被撤销后发布 `app.demo.value` | `-1`，`denied_revoked` |

允许路径断言 1000 条 IPC 响应都是 `"ok":true` 且值为 220.5。鉴权拒绝没有被缓存或绕过。

## 变异（每条都改工作树、重建、跑 focused、记录后 `git checkout --` 恢复）

日志：`/tmp/iems-d60c-mut/`。

| # | 变异 | 结果 | 关键输出 | 恢复 |
| --- | --- | --- | --- | --- |
| M1 | 把端口调用移到 worker 线程（测量点离开主循环） | 红 rc=1 | `[ ERROR ] --- call.off_loop is not false`；线程相等检查抓住 | 复绿 rc=0 |
| M2 | `edge_authz_sqlite.c` 三处读库改为硬编码允许/空操作 | 红 rc=3 | port p50 0.036 → 0.0007 ms，authz p50 0.036 → 0.0004 ms；`stranger` 拒绝变成允许（`0 != -1`） | 复绿 rc=0 |
| M3 | 生产 `authz_check` 设 `edge_authz_engine_set_enforcement(&engine, false)`（拒绝当允许） | 红 rc=1 | port p50 0.0001 ms；撤销后的读返回 0（`0 != -1`） | 复绿 rc=0 |
| M4 | 生产 `authz_check` 开头加 `nanosleep(2 ms)` | 红 rc=1 | clean p99 16.99 ms；`port_clean_p99 < 1000000ULL` 不成立 | 复绿 rc=0 |

M2 与 M3 同时证明了两件事：计时对 SQLite 工作有感度，拒绝用例对授权绕过有感度。M4 是正的对照：真的阻塞超过 1 ms 时探针会红。M1 的变异代码只在临时工作树里，未提交。

## 守卫（改动文件相关六项）

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .    rc=0  No new violations
$ python3 ci/scripts/check_stack_usage.py --root .          rc=0  No new violations
$ python3 ci/scripts/check_alloc_null.py --root .           rc=0  No violations
$ python3 ci/scripts/check_component_boundary.py --root .   rc=0  clean
$ python3 ci/scripts/check_plane_isolation.py --root .      rc=0  No new violations
$ python3 ci/scripts/check_open_closed_plugins.py --root .  rc=0  No new violations
```

## 偏离与残余

1. **负载噪声**：开发机 load 5–16，部分运行里 0–21% 的采样被非自愿抢占。clean p99 过滤了这些样本，全部样本墙钟 p99 最高到 4.88 ms，是调度器造成的，不是鉴权。目标机没有这种 4 核超卖；即便按最坏 clean p99 0.44 ms 算，仍有 2.2 倍余量。
2. **冷启动**：100 次预热把 SQLite 页缓存和 schema 页拉热。设备刚启动后的第一次鉴权可能触发磁盘读，理论上可能超过 1 ms。本测量不覆盖冷启动，属残余风险；如需覆盖，应在真实 eMMC 上单独测第一次 IPC。
3. **存储介质**：测试库在 WSL2 的 overlay 文件系统上，命中页缓存。生产 eMMC 的冷读更慢，热读同样在页缓存；结论只覆盖热路径。
4. **publish 路径**：本次计时覆盖读路径。`host_publish` 在鉴权前还查一次 `app_points_find_slot`（`cmd/iems/iems_app_host_ports.c:256`），是高频率发布时的另一处同步 SQLite。拒绝用例覆盖了 publish 鉴权正确性，但没有单独计时；若发布 IPC 占比高，需要补测。
5. **authz 时间口径**：`authz_check (3 SELECTs)` 包含 `edge_authz_check` 的 cJSON scope 解析和三个 prepared SELECT，不是单条裸 SELECT。
6. **测试副作用**：断言失败时 cmocka 跳过后面的清理，会在 `/dev/shm` 留下 8.6 MB 的 `edgeos_shadow_test_host_authz_measure_*` 段。本次变异留下的段已按 pid 确认进程已死后逐个删除，没有动其它会话的文件。现有测试文件都用同一模式，属测试 fixture 的既有行为。
7. 只跑 `test_iems_app_host_ports` 与上述六守卫。按指令未跑全量 ctest、ASAN/UBSAN/TSAN、fanalyzer、架构门禁。
8. 未 push、未 merge；仅本地提交 `66f1816f` 与本证据提交。
