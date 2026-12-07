# 13 Shared 执行档位与共享故障域演示

状态：2026-12-07，基线 `main@d4405c7a`（分支 `feat/shared-tier`）。本切片只做 C 档 `shared` 的可实测执行侧演示与守卫脚本；不改产品 C 代码、launcher、app-manager 与 SDK。C 档 v1 未在产品实现，产品接入为未实现。

## 1. C 档定义

C 档 `shared` 在一个操作系统进程内承载多个应用，共享同一个运行时与堆。

- **均摊内存与启动成本。** 所有应用共用一个进程、一个运行时；每加一个应用主要付脚本与上下文的内存，不付一个进程的基线。
- **准入限制。** 只允许只读、非关键、无定时任务的应用；清单必须显式声明 `execution_profile: shared`，安装时由管理员额外确认（设计见 [04-isolation-and-faults.md](../design/app-platform/04-isolation-and-faults.md) 第 4 节）。
- **不承诺故障隔离。** 任一应用抛未捕获异常、触发 abort、死循环或崩溃，都会带走同进程内的全部应用。一个应用死循环会让兄弟应用一起卡住。
- **不承诺安全隔离。** 应用之间没有内存边界，可以互读运行时与堆；C 档只能用于低价值、只读、可整体重启的应用。
- **v1 未在产品实现。** 本仓当前只有 A 档 `app-host` 实现与 B 档执行侧演示；C 档只有设计文档与本演示。

C 档不是"轻量沙箱"。把共享进程当成故障隔离或安全隔离，是这类平台最常见的误判；若应用不可丢或不可互读，改用 B 档 `sidecar`。

## 2. 与 A/B 档对比

| 档位 | 隔离单元 | 单应用故障 | 内存 | 适用应用 | v1 状态 |
| --- | --- | --- | --- | --- | --- |
| A `wasm` | 每应用一个 `app-host` 进程，进程内一个 WASM 实例 | 实例 trap 只停自己；宿主崩溃带走该进程全部实例 | 每进程基线 + 线性内存上限 | 需要 CPU 中断与内存上限的应用 | 已实现 |
| B `sidecar` | 每应用一个操作系统进程 | 崩溃、泄漏、死循环只影响自己；可用 cgroup 限制 | 每进程基线，按槽位计 | Go / Python / 原生常驻应用 | 执行侧演示已实现，产品接入未实现 |
| C `shared` | 一个进程内多个应用 | **没有隔离**：任一应用故障杀死全部应用 | 均摊，最低 | 只读、低价值、无定时任务 | 未在产品实现，仅有本演示 |

A 档与 B 档的残余风险是各自进程的崩溃；C 档的残余风险是应用互为故障源。档位由清单的 `execution_profile` 声明，由宿主策略准入；语言、运行时引擎与档位是三个独立字段。

## 3. 类比 VS Code extension host

VS Code 默认把所有扩展放在同一个 extension host 进程里：扩展共享同一个 JS 运行时与事件循环，安装大量扩展时内存被均摊，启动只需拉起一个宿主。代价同样直接——一个扩展死循环或崩溃，整个 extension host 连同所有扩展一起失效，编辑器只能整体重启扩展宿主；这不是安全边界，扩展之间可以互读内存。VS Code 愿意接受，是因为它面向在场的开发者，重启代价低、用户能立即察觉。

EdgeC 的设备无人值守，重启会丢失应用状态并中断采集中转，所以 C 档的准入比 VS Code 严格得多：只读、低价值、无定时任务、管理员确认。相同点是均摊内存与共享运行时；不同点是故障代价落到现场设备上，因此 C 档只是可选的最低价档位，默认应选 A 或 B。

## 4. 本演示：一个进程承载两个应用

`examples/shared-tier/host.c` 是单个 C 进程，内嵌一个 QuickJS `JSRuntime` 和两个 `JSContext`：

```text
一个 OS 进程 (host.c)
 ├─ 一个 JSRuntime / 一个共享堆
 │    ├─ JSContext #1 ← app_a.js          ← fd 3 通道
 │    └─ JSContext #2 ← app_b.js          ← fd 4 通道
 └─ poll 事件循环：任一通道有帧就分发到对应 context
```

两条 fd 通道各自实现现有 app-host ABI 帧：4 字节大端长度加 UTF-8 JSON、`hello` 请求与 `abi` 回执、`app_on_event` 的 `tick` 事件、应用反向调用 `edgeos.log` / `edgeos.now`、`app_will_stop` 事件与 ack。`edgeos` 函数通过 context 的 opaque 指针找到所属通道，因此两个应用在同一进程内各用一条 fd、互不串帧，但仍共享运行时与堆。

演示脚本 `examples/shared-tier/run_demo.py` 建两个 `socketpair`，把子端分别 dup 到 fd 3 与 fd 4，只 spawn 一个 host 进程；每个通道一个读线程应答 `log` / `now`。两个应用都是只读、无定时任务的常驻心跳应用。

同步 host 调用在共享进程里是阻塞的：应用 A 调 `edgeos.now` 等待应答期间，整个进程不处理应用 B 的帧。这正是 C 档"没有故障与并发隔离"的直接体现，演示有意保留。

## 5. 实测证据

2026-12-07 在 WSL2 x86_64 上运行 `python3 examples/shared-tier/run_demo.py`（PID、RSS 与毫秒数每次运行会变）：

```text
=== phase 1: clean (one process, two apps) ===
hello: 2/2 apps acked abi=1.0.0
ticks: 3 rounds x 2 apps

--- process table (after 3 ticks) ---
PID    APPS          CHANNELS    ALIVE  THREADS  VmRSS
19774  app_a, app_b  fd 3, fd 4  yes    1        3032 kB
one OS process -> both apps share PID 19774
host stdout: shared-tier-host: pid=19774 hosting app_a(fd 3) + app_b(fd 4) in one process
shared-tier-host: both apps stopped, exit 0
stop: both channels acked app_will_stop, host pid 19774 exit 0
clean phase PASS: 1 PID, 2 apps, hello + 3 ticks + graceful stop

=== phase 2: fault (app_a throws -> both apps die) ===
baseline: app_a and app_b completed hello + 1 tick

--- fault evidence ---
inject: app_a app_on_event(id=3, kind=fault) throws
host:   pid 19777 exited code 3 (nonzero)
channel fd 3  (app_a): closed=yes after 0.3 ms
channel fd 4  (app_b): closed=yes after 0.4 ms
note: app_b received no fault event; it died with the host
host stderr: shared-tier-host: uncaught exception in app_a: Error: app_a injected fault
shared-tier-host: fault in app_a kills the shared process (pid=19777)
both app channels closed within 0.1 ms of each other: 两个应用同生共死
fault phase PASS: shared fault domain observed

SHARED TIER SELFTEST PASS: one PID, two apps, shared fault domain
```

进程表只有一行：`app_a` 与 `app_b` 同属一个 PID，进程内只有 1 条线程；两路通道 `fd 3` / `fd 4` 都在同一行。故障段里应用 B 没有收到任何故障事件，却在应用 A 抛异常后与 A 的通道同时断开（相隔 0.1 ms），host 进程以退出码 3 结束。这是共享故障域的实测证据，不是手工判断：脚本对两段分别断言，任一不满足即返回非 0。

## 6. 运行与验证

```bash
# 默认 = --selftest：先跑 clean 再跑 fault，两段都过才返回 0
python3 examples/shared-tier/run_demo.py

# 只跑故障注入段
python3 examples/shared-tier/run_demo.py --fault

# 编译守卫（脚本内部用同一命令构建）
cc -Wall -Wextra -Werror -Wno-unused-parameter -O2 \
  -I .local/linux-x86_64/include -o /tmp/edgec-build/shared-tier/shared-tier-host \
  examples/shared-tier/host.c .local/linux-x86_64/lib/libquickjs.a -lm -lpthread -ldl

# 文档引用与图
python3 ci/scripts/check_doc_references.py --root .
python3 -c 'import xml.etree.ElementTree as ET; ET.parse("docs/architecture/diagrams/edgec_shared_tier_editable.svg")'
```

QuickJS 与 include 路径按 x86_64 写出；aarch64 主机需换 `.local/linux-aarch64` 对应路径。演示尚未接入 `tests/CMakeLists.txt` 或 CI 工作流；脚本的退出码已按 ctest guardrail 设计，接入由后续切片完成（未实现）。

演示的通过条件：clean 段一个 PID 承载两个应用，两路都完成 `hello`、3 个 tick、心跳日志与优雅退出，退出码 0；fault 段应用 A 抛异常后整个 host 进程非 0 退出且两路通道同时关闭。两段任一失败脚本退出非 0。

## 7. 本演示证明了什么、没证明什么

已证明：

- 一个操作系统进程可以同时承载两个应用，两应用共享同一 PID、同一个 QuickJS runtime 与共享堆（进程内单线程）。
- 两条继承 fd 通道各自跑通现有 ABI：`hello`/`abi` 回执、3 个 `tick`、`edgeos.log` / `edgeos.now` 同步调用、`app_will_stop` 优雅退出。
- 共享故障域可实测：应用 A 抛异常后整个进程退出，未收到故障事件的应用 B 同时断开，二者同生共死。
- clean 与 fault 两段都由脚本断言，输出可直接作为 ctest guardrail 依据。

未证明：

- 产品 launcher、app-manager、清单 `execution_profile: shared` 准入、管理员确认界面与审计未在产品实现。
- 安全隔离未实现：应用之间可互读内存，没有每应用内存上限、CPU 中断或时间预算。
- 只读权限、Host 调用预算、事件队列背压、故障归因、重启与熔断策略在本演示中均未实现（C 档本就不承诺故障隔离）。
- 死循环导致全体卡住未注入：异常路径已实测，但演示没有 epoch/fuel 之类的中断机制。
- aarch64 目标板与真实设备的内存数据未测。

## 8. 代码落点

| 文件 | 作用 |
| --- | --- |
| `examples/shared-tier/host.c` | 单个 C 进程：一个 QuickJS runtime、两个 context、poll 双通道分发、ABI framing、同步 `log`/`now`、异常即退出整个进程 |
| `examples/shared-tier/app_a.js` | 只读常驻应用 A：每 tick 心跳日志；收到 `fault` 事件时抛异常（故障注入点） |
| `examples/shared-tier/app_b.js` | 只读常驻应用 B：每 tick 心跳日志；无故障注入分支 |
| `examples/shared-tier/run_demo.py` | 产品侧演示：构建、两个 socketpair 与 fd 3/4、单进程 spawn、hello/tick/stop、进程表、故障注入与两段断言 |
| `docs/architecture/diagrams/edgec_shared_tier_editable.svg` | 共享宿主进程、两条 fd 通道与故障域；对比 A/B 每应用进程 |

图 13：[共享宿主进程与故障域](diagrams/edgec_shared_tier_editable.svg)。
