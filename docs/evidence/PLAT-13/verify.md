# PLAT-13 / D-55 验证证据：`io_executor_create` 启动路径去阻塞（方案 B'）

- 基线：`main@29fef778`（已合入 PLAT-11/12），分支先 merge main 得到 `cfda2339`
- 分支：`plat/plat-13-io-executor`（worktree `/tmp/edgec-plat-13/wt`）
- 结论：TCP 同步 create 不再做 `getaddrinfo` 与 1 秒 `poll`；只接受数字 IPv4，非阻塞 connect 后单次 `poll(0)`，未瞬时完成的对端返回 NULL（`errno=EINPROGRESS`），改用已有异步端口。create/destroy 所有权语义不变。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | `io_executor_create` 的 TCP 分支只接受数字 IPv4；不做 DNS；不等待 connect；瞬时完成（loopback/同机）返回已连通句柄，否则返回 NULL 并提示改用 `io_executor_tcp_connect_async`。 |
| 不变量 | 返回的句柄语义不变（已连通、destroy 由调用方负责）；keepalive 仍应用；产品异步路径（slots）不受影响；无生命周期/所有权变化。 |
| 可观测输出 | `io_executor_create_tcp` 调用耗时；loop 线程上 10ms timer 的实际触发时间；hostname 的 errno；远端不可达的返回值；focused/全量 ctest。 |
| 验收判据 | baseline create/loop 阻塞 ~1001ms；treatment create <50ms、timer <150ms；hostname errno=EINVAL；loopback 成功；focused 4/4；全量 Release 构建与 441 项 ctest 全绿。 |
| 非目标 | 不支持 hostname（必须先解析为数字 IPv4；async 也不解析域名）；不改变同步 create 支持慢/远端对端的旧行为（明确改为 fail-fast）。 |

## 2. 变更（file:line）

- `adapters/linux_platform/src/io_executor_linux.c:688-735`：重写 `_tcp_connect_fd`：
  - `inet_pton` 数字 IPv4；hostname 打 `LOG_ERROR` 并 `errno=EINVAL`；
  - 非阻塞 `connect`；`EINPROGRESS` 时单次 `poll(...,0)`；
  - 未完成/失败：关闭 fd，`errno=EINPROGRESS`（或 SO_ERROR），返回 -1；
  - 成功后应用 keepalive。
- 同文件：删除不再使用的 `#include <netdb.h>`。
- `adapters/linux_platform/include/io_executor_linux.h:12-16`：新增契约注释（数字 IPv4、hostname=EINVAL、慢对端=EINPROGRESS→异步端口）。
- `modules/edge_io/include/io_executor.h:105-107`：`io_executor_create` 的 TCP 行为注释。
- `tests/test_io_executor.c:999-1056`：新增 3 个测试并注册（:1070-1072）：
  - `test_io_tcp_create_does_not_block_loop`：10ms timer 下 create 黑hole，断言 create <50ms、timer <150ms；
  - `test_io_tcp_create_remote_fails_fast`：远端未瞬时完成返回 NULL 且 <50ms；
  - `test_io_tcp_create_rejects_hostname`：`example.com` 返回 NULL，`errno=EINVAL`。

## 3. 启动阻塞探针（baseline vs treatment，真实函数）

同一探针程序（`/tmp/edgec-plat-13/startup_probe.c`，链接各自构建的库）在 loop 线程上：

1. 启动 10ms `uv_timer`；
2. 调用 `io_executor_create_tcp(loop, "192.0.2.1", 65000, pool)`；
3. 记录 create 耗时与 timer 实际触发时间。

```text
# baseline：/tmp/edgec-plat-13/baseline（detached @ 29fef778，未含本改动）
create=1001.42ms timer_fired_after=1001.42ms handle=null

# treatment：/tmp/edgec-plat-13/wt（本分支）
create=0.29ms timer_fired_after=10.38ms handle=null
```

结论：baseline 在 loop 线程阻塞约 1 秒（timer 从 10ms 被拖到 1001ms）；treatment 调用 <1ms、timer 10.38ms，事件循环不被卡。

探针链接方式：从各自 `ninja -t commands test_io_executor` 提取编译/链接命令，替换测试对象为探针对象；未修改仓库构建。

## 4. 测试结果

### 4.1 focused

```text
$ cd build-verify && ctest -R 'test_io_executor|test_iems_modbus_tcp_loopback|test_iems_tcp_link|test_iems_app_teardown' --output-on-failure
100% tests passed, 0 tests failed out of 4
（test_io_executor 20/20，含新加 3 项；test_iems_tcp_link 0.74s）
ctest=0
```

### 4.2 全量 Release 构建 + ctest（worktree 内 `build-release`）

```text
$ cmake -S . -B build-release -GNinja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
-- Configuring done (2.2s)
$ ninja -C build-release -j4
[1486/1486] Linking C executable tools/edgeos-backup/edgeos-backup
release_exit=0

$ cd build-release && ctest --output-on-failure -E '^app_platform_e2e$'
108/441 Test #108: test_io_executor .....................   Passed    0.32 sec
100% tests passed, 0 tests failed out of 441
Total Test time (real) = 296.12 sec
ctest_exit=0
```

构建后 `git status --porcelain` 仅本改动的 4 个文件（构建目录在 `.gitignore` 内）。

## 5. 行为与残余

1. **hostname 不再支持**：`io_executor_create*` TCP 只接受数字 IPv4；域名必须先解析为数字 IPv4，再走同步或异步端口；async 不解析域名。仓库内 `tcp://` 全部为数字 IPv4。
2. **慢/远端对端 fail-fast**：同步 create 对未在 `poll(0)` 内完成的对端返回 NULL（`errno=EINPROGRESS`），不再等 1 秒。产品正常路径（`iems_app.c:165` → slots → `iems_tcp_link.c:144`）已走异步端口，不受影响；`iems_southbound_connect` 旧入口与外部调用方若需要远端连接，应迁移到异步端口。
3. 探针使用 `192.0.2.1`（TEST-NET）模拟不可达；在个别网络环境下 connect 可能立即返回 `ENETUNREACH`，同样满足 <50ms/NULL 断言；若出现实际可达的 TEST-NET 监听（不应发生），handle 断言会失败。
4. 无生命周期/所有权变化：create 仍返回“已连通”句柄或 NULL；destroy 责任不变。

## 6. 复现

```bash
cd /tmp/edgec-plat-13/wt
cmake -S . -B build-release -GNinja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
ninja -C build-release -j4
cd build-release && ctest --output-on-failure -E '^app_platform_e2e$'
# baseline 探针：在 /tmp/edgec-plat-13/baseline（detached @ 29fef778）构建后运行同名探针
```
