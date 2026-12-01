# PLAT-13 / D-55 设计分析：`io_executor_create` 启动路径去阻塞

- 基线：`main@7a24cba4`
- 分支：`plat/plat-13-io-executor`（worktree `/tmp/edgec-plat-13/wt`）
- 状态：方案 B' 已实现并通过验收，结果见 `docs/evidence/PLAT-13/verify.md`。

## 1. 现状与证据

### 1.1 阻塞点

`adapters/linux_platform/src/io_executor_linux.c`：

- `_tcp_connect_fd`（:687-736）：
  - :696 `getaddrinfo(host, port, …)` —— 同步 DNS，无超时上界；
  - :709 非阻塞 `connect`，:716-720 `poll(POLLOUT, 1000)` —— 每个地址最多同步等待 1 秒；
  - :731 keepalive，成功后返回 fd。
- `io_executor_create` TCP 分支（:789-809）：调用 `_tcp_connect_fd`，失败返回 NULL。调用发生在的事件循环线程上时，整个 libuv 循环被卡。

### 1.2 现有异步路径（可复用/已是产品主路径）

- `io_executor_tcp_connect_async`（:1001-1062）：`inet_pton` 数字 IPv4、非阻塞 `connect`、`uv_poll UV_WRITABLE` 完成回调、成功后 keepalive、失败经回调上报；始终异步。
- 产品装配：`cmd/iems/iems_app.c:165` → `iems_southbound_connect_in(..., app->wiring.link, ...)`；`cmd/iems/iems_tcp_link.c:144` 用 `io_executor_tcp_connect_async`，`:200` 明确拒绝非数字 IPv4；成功后经 `io_executor_create_from_fd` 接管 fd。
- 因此产品正常路径（slots 非 NULL）已经不阻塞；阻塞路径只剩：
  - `io_executor_create` 的 TCP 分支 / `io_executor_create_tcp` 公共 API；
  - `iems_southbound_connect_in` 的旧入口（`link_slots == NULL`，`cmd/iems/iems_southbound_adapter.c:130-134` 回退到 `open_io`）。

### 1.3 阻塞路径的调用者

| 调用者 | 说明 |
| --- | --- |
| `tests/test_io_executor.c:216,311,363,696` | 同步创建 loopback/closed-port/keepalive 测试；:363 断言连接失败返回 NULL |
| `tests/test_iems_modbus_tcp_loopback.c:817` | 用 `io_executor_create_tcp` 连接本地 loopback |
| `cmd/iems/iems_southbound_adapter.c:133` | 仅 `link_slots == NULL` 的旧一次性路径；产品装配传了 slots（见 1.2） |
| 其它产品（dcu/smart_box） | 只用 `io_executor_create_from_fd`，不走同步 TCP create |

`tcp://` 地址在仓库内全部是数字 IPv4（tests/acceptance 证据）；无仓库内调用者依赖 hostname。

### 1.4 baseline 阻塞实测（独立形状复现，未链接仓库函数）

复现 `_tcp_connect_fd` 的 exactly 序列（`inet_pton` + 非阻塞 connect + `poll(1000)`）：

```text
blackhole 192.0.2.1:65000 → create 阻塞 1001.6ms
loopback closed port      → 0.6ms（立即 ECONNREFUSED）
```

事件循环实验（10ms uv_timer，先启动 timer，再在 loop 线程执行上述阻塞序列）：

```text
timer due=10.0ms fired_after=1000.6ms  → 事件循环被卡 ~990.6ms
```

复现程序：`/tmp/edgec-plat-13/probe.c`、`probe4.c`（未提交；形状复现，非仓库函数）。

## 2. 方案对比

| 方案 | 做法 | 阻塞上界 | 生命周期/所有权 | 风险 |
| --- | --- | --- | --- | --- |
| A 内部异步完成 | create 返回“连接中”句柄，`uv_poll UV_WRITABLE` 完成后切读/写，失败经 `link_cb` 上报 | ~0 | **改变**：create 返回不再代表已连通；失败异步化；调用方需处理 pending 句柄与 destroy 竞态 | 高（语义/生命周期变化） |
| B 仅收敛 DNS | `inet_pton` 数字地址 + 保留 `poll(1000)` | DNS 无界消除，但仍 ≤1s | 无 | 仍会卡 loop 1s，不满足“事件循环不被卡” |
| **B' 数字地址 + 不等待（推荐）** | `inet_pton`；非阻塞 connect；单次 `poll(0)` 判完成；未完成则关闭 fd、返回 NULL（errno=EINPROGRESS） | ~0（µs 级） | 无 | **行为变化**：非瞬时完成的对端在同步 create 上立即失败，必须走异步端口（产品已如此）；hostname 不再支持 |
| C 迁移调用者并删除同步 TCP | 旧入口/tests 改用 async+adopt；TCP 分支从 create 移除 | ~0 | 调用方生命周期改变（但复用现有 async 机制） | 中高（API/测试 churn） |

## 3. 推荐：方案 B'（最小、无生命周期变化）

### 3.1 代码变更（预计 ~25 行）

把 `_tcp_connect_fd`（:687-736）替换为：

```c
/* 只接受数字 IPv4；非阻塞 connect 不等待。未在 poll(0) 内完成的对端
 * 必须走 io_executor_tcp_connect_async，create 不再冻结事件循环。 */
static int _tcp_connect_fd(const char* host, uint16_t port) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        errno = EINVAL;
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        int err = errno; close(fd); errno = err; return -1;
    }
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        if (errno != EINPROGRESS) { int err = errno; close(fd); errno = err; return -1; }
        struct pollfd pfd = {.fd = fd, .events = POLLOUT};
        int prc = poll(&pfd, 1, 0);
        int soerr = 0; socklen_t len = sizeof(soerr);
        if (prc <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) != 0 || soerr != 0) {
            int err = (soerr != 0) ? soerr : (prc == 0 ? EINPROGRESS : errno);
            close(fd); errno = err; return -1;
        }
    }
    _tcp_apply_keepalive(fd, 0, 0, 0);
    return fd;
}
```

同步头注释同步更新 `io_executor_linux.h` / `io_executor.h`：数字 IPv4；非瞬时对端用 `io_executor_tcp_connect_async`。

### 3.2 为什么可行

- loopback 非阻塞 connect 在 `poll(0)` 内完成：200/200 次实测成功（`/tmp/edgec-plat-13/probe3.c`）。
- 推荐形状对 blackhole：调用 0.09ms，10ms timer 在 10.2ms 触发（`probe5.c`）——事件循环不被卡。
- 产品远端链路已走异步端口，不依赖同步 create 的 1s 等待；旧入口只剩测试/外溢用法。
- 无所有权变化：create 仍返回“已连通”句柄或 NULL；destroy 语义不变。

### 3.3 风险与缓解

1. **行为变化**：非瞬时完成的对端（绝大多数远端 TCP）在同步 create 上立即返回 NULL（errno=EINPROGRESS），不再等 1s。产品路径已用异步端口；`iems_southbound_connect` 旧入口在仓库内仅被 UART 测试使用，不涉及 TCP。外溢调用方需迁移。
2. **hostname 不再支持**：仓库内 `tcp://` 全部数字 IPv4；异步端口本就只接受数字 IPv4。若未来要支持域名，应使用 `uv_getaddrinfo` 的异步方案（新工作，不在本单元）。
3. **测试期望**：`test_io_executor.c:363`（closed port → NULL）仍成立；loopback/keepalive 测试预期通过（poll(0) 200/200）；`test_iems_modbus_tcp_loopback` 使用 loopback，预期通过。实现后需跑 focused + 全量 ctest 验证。

## 4. 验收设计（实现后执行）

### 4.1 启动路径阻塞探针（baseline vs treatment）

新增/临时探针（可用独立 C 程序链接仓库目标，或作为测试）：

1. 启动 10ms `uv_timer`；
2. 在 loop 线程调用 `io_executor_create_tcp(loop, "192.0.2.1", 65000, pool)`；
3. 记录 create 耗时与 timer 实际触发时间。

判据：
- baseline（当前代码）：create ≈1000ms、timer ≈1000ms（已用形状复现测得 1001.6ms / 990.6ms stall）；
- treatment（B'）：create < 50ms、timer < 100ms（形状复现 0.09ms / 10.2ms）。

### 4.2 focused 测试

- `test_io_executor`（TCP loopback、keepalive、closed-port 失败）
- `test_iems_modbus_tcp_loopback`
- `test_iems_tcp_link`（异步 connect/adopt 回归）
- `test_iems_app_teardown`（tcp:// 启动/销毁）

### 4.3 全量

干净 Release 构建 + 全量 ctest（worktree 内 build 目录，按 CI 排除 `app_platform_e2e`）——等 verifier CPU 信号。

## 5. 需要确认的问题

- 是否接受 B' 的语义：**同步 create 只服务瞬时完成的数字 IPv4 对端；远端/慢对端必须走 `io_executor_tcp_connect_async`**。产品路径已如此，仓库内同步 create 仅测试与旧入口使用。
- 若要求同步 create 也支持远端（保持 1s 内建链），则必须选 A（改变生命周期/返回语义）或 C（迁移调用方并删除同步 API）；这两者都需要更大改动，按约定先停。
