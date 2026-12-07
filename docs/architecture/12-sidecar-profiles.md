# 12 Sidecar 执行档位与端态演示

状态：2026-12-07，基线 `main@2c1393b6`（分支 `feat/sidecar-profiles`）。本切片只实现 sidecar 执行侧与端态演示，不改产品 C 代码、launcher 与 app-manager。

## 1. 三档执行模型

应用清单用 `execution_profile` 声明档位，由宿主策略准入；语言、运行时引擎与档位是三个独立字段。产品进程不属于任何档位，永远不加载应用代码（设计依据：[04-isolation-and-faults.md](../design/app-platform/04-isolation-and-faults.md)）。

| 档位 | 隔离单元 | 保证 | 残余风险 | 当前状态 |
| --- | --- | --- | --- | --- |
| A `wasm` | 一个 WASM 实例，运行在专用 `app-host` 进程 | 实例间线性内存不可见；单实例 trap 不影响兄弟实例；CPU 可被 epoch/fuel 中断 | `app-host` 崩溃带走该进程内全部实例 | 已实现：`targets/app-host/main.c`，链接 WAMR；产品经 launcher 拉起 |
| B `sidecar` | 一个操作系统进程 | 崩溃、泄漏、死循环只影响自己；可用 cgroup 限制资源 | 进程数与内存上限必须显式配置；本演示未做每应用 uid/cgroup/seccomp 接入 | 执行侧演示已实现：Go / Python / QuickJS 三应用常驻、握手、tick、host 调用与优雅退出；产品 launcher/app-manager 接入未实现 |
| C `shared` | 一个进程内多个应用 | 均摊内存与启动成本 | 基本没有故障隔离，仅适合只读低价值应用 | 未实现，只有设计 |

## 2. 整体架构

```text
systemd (root)
 ├─ edgeos-launcher.service             root, 常驻
 ├─ edge-iems / edge-dcu               产品进程, 非 root
 │    ├─ app-host ×N                   A 档: 每应用一个进程, 进程内 WAMR
 │    ├─ sidecar ×N                    B 档: 每应用一个进程 (Go/Python/QuickJS)
 │    └─ app-manager                  注册表、授权、启动描述
 └─ edge-webd@<product>                 非 root, TCP/TLS 唯一网络入口

浏览器 ──TLS──> edge-webd ──HTTP/1.1 over UDS──> 产品进程
产品进程 <──fd 3: socketpair──> app-host / sidecar
```

| 通信边 | 通道 | 现状 |
| --- | --- | --- |
| 产品 ↔ launcher | `AF_UNIX SOCK_SEQPACKET` + `SCM_RIGHTS` | 产品侧由 `infra/platform/src/edge_launcher_client.c` 装配，launcher 在 `targets/edgeos-launcher/main.c` |
| 产品 ↔ app-host (A) | `socketpair(AF_UNIX, SOCK_STREAM)`，继承 fd 3，4B 大端长度 + JSON | 已实现 |
| 产品 ↔ sidecar (B) | 同一 socketpair/帧协议；应用为独立原生进程 | 本演示用宿主脚本扮演产品侧；产品内接入未实现 |
| edge-webd → 产品 | HTTP/1.1 over `AF_UNIX SOCK_STREAM` | 已实现 |
| app-host / sidecar → edge-webd | 无直连 | 应用数据与控制全部经产品中转 |

本演示只覆盖图 12 局部面板（sidecar 执行侧）。`edgeos-launcher`、app-manager、`.eapp` 包携带原生入口、安装路径与策略准入均为后续单元，本文标为未实现。

## 3. 局部协议：fd 3、帧与生命周期

### 3.1 传输

- 产品创建 `socketpair(AF_UNIX, SOCK_STREAM)`，把子端 dup 到 fd 3 后 `exec` 应用；应用只使用 `--fd 3`，看不到父端。
- 每帧是 4 字节大端长度加 UTF-8 JSON；单帧上限 1 MiB，与 `APP_HOST_MAX_FRAME`（`components/edge_app_host/include/edge_app_host.h:20`）一致。SDK 的编解码在 `sdk/c/edge_app_sdk.c`、`sdk/go/edge_app_sdk.go`、`sdk/python/edge_app_sdk.py` 与 `sdk/js/edge_app_sdk.mjs`。
- 请求为 `{id, fn, args}`；成功响应为 `{id, ok:true, result}`；错误响应为 `{id, ok:false, code}`。响应按 `id` 关联。`id` 在各自发起方内递增。

### 3.2 握手

宿主第一帧必须是 `hello`：

```json
{"id":1,"fn":"hello","args":{"instance_token":"<32 hex>","abi":"1.0.0","app_id":"<id>"}}
```

应用回：

```json
{"id":1,"ok":true,"result":{"abi":"1.0.0"}}
```

`instance_token` 每次启动重新生成，只存在内存中，不写文件、不打日志；本演示的进程表与 trace 都不打印完整令牌。设计文档中的首帧 2 秒超时与 `hello_ack` 命名见 `docs/design/app-platform/11-process-topology.md`；本演示沿用同一握手语义，超时取 5 秒以便观察。

### 3.3 事件与 host 调用

握手后，宿主每 0.5 秒发一次事件：

```json
{"id":N,"fn":"app_on_event","args":{"kind":"tick","now_ms":<int>}}
```

应用在事件处理中可反向调用宿主：

| 调用 | 请求 | 演示宿主的响应 |
| --- | --- | --- |
| `log` | `{"level":"info","message":"..."}` | `{ok:true,result:{}}` |
| `now` | `{}` | `{ok:true,result:{now_ms:<当前毫秒>}}` |
| `point_read` | `{"handle":7}` | `{ok:true,result:{value:{"float":220.5},quality:"good",source_ts:<当前毫秒>}}` |
| `point_resolve` | `{"name":"voltage"}` | `{ok:true,result:{handle:7,access:"read"}}` |

事件处理完成后应用回 ack。本演示的 tick/app_will_stop ack 是最小响应 `{"id":N}`；宿主只按 `id` 关联并继续下一条。标准成功 envelope 仍用于 hello 与 host 调用响应，SDK 的 dispatch 也支持 `app_init` / `app_on_event` / `app_stop`。

每个 tick 的固定行为：Go 与 Python 第一次 tick 先 `point_resolve` 再 `point_read`，之后每 tick 调一次 `now` 并写一条心跳 `log`；QuickJS 第一次 tick 调 `point_read`，之后每 tick 调 `now` 并写心跳 `log`。

### 3.4 停止

宿主发：

```json
{"id":N,"fn":"app_on_event","args":{"kind":"app_will_stop"}}
```

应用记录停止日志、回 ack、关闭 fd 并以 0 退出。宿主等 ack 与进程退出；5 秒超时后发 SIGTERM，再超时发 SIGKILL。产品内目标态沿用 07 与 01 描述的“`app_will_stop` → 2 秒 ack → 关闭控制 fd → SIGTERM → SIGKILL”链路。

## 4. 生命周期与进程拓扑

| 阶段 | 本演示 | 产品目标态 |
| --- | --- | --- |
| 构建 | `go build` 生成 Go 二进制；`cc` 链接 `.local/linux-x86_64/lib/libquickjs.a` 生成 QuickJS 宿主；Python 直接用 `python3` | `.eapp` 包携带 wasm 或原生入口，签名后安装 |
| 拉起 | 宿主脚本建 socketpair、dup 到 fd 3、`exec` 三个应用 | 产品 app-manager 生成启动描述，launcher 校验包、配置隔离后 `fexecve` |
| 握手 | 首帧 `hello`，等 `abi` 回执 | 同一语义；2 秒首帧超时，失败按启动失败计数 |
| 运行 | 0.5 秒 tick，应用可同步调 host | 事件投递、心跳 2 秒 / 3 次失联判定、Host 调用 deadline |
| 停止 | `app_will_stop`，等 ack 与 exit 0，5 秒后 TERM/KILL | 产品发停止事件，launcher 兜底 SIGTERM/SIGKILL |
| 异常 | 演示只报失败，不重启 | launcher 报 `launch_exit`；产品按 1/2/4/8/16 秒退避重试，最多 5 次 |

sidecar 进程数上限、Python 计 2 槽、内存与 CPU 配额是目标态数字，见 `docs/design/app-platform/04-isolation-and-faults.md`，本演示未验证。

## 5. 隔离与状态（目标态）

以下均为产品接入目标态，本演示未实现：

- 每应用独立 uid/gid，从 20000–29999 单调分配，卸载后不复用。
- cgroup v2：`memory.high` / `memory.max` / `memory.oom.group` / `cpu.max` / `pids.max` / `nofile`；无 cgroup v2 时退化 `setrlimit` 并在 `platform` 元组公布 `isolation_level`。
- seccomp 白名单默认拒绝文件写入、`ptrace`、`mount` 与网络 socket；只读根与 tmpfs home。
- 身份同时由继承 fd 与独立 uid 保证；外部拉起场景用 `SO_PEERCRED` 校验对端。
- 令牌只在内存；没有共享内存或 eventfd；应用状态经 Host ABI 与产品端口读写。
- QuickJS 目标态需要内存上限、栈上限与中断；本演示的 C 宿主只演示同步调用与事件分发，不是安全沙箱。

## 6. 运行与验证

```bash
# 端态演示：构建 Go/QuickJS，启动三个常驻应用，3 个 tick 后打印进程表与 trace
python3 examples/sidecar/run_demo.py

# SDK conformance（改了 SDK 的 hello 处理，需重跑）
python3 sdk/python/test_conformance.py
( cd sdk/go && go test ./... )
node sdk/js/test_conformance.mjs

# 文档引用与图
python3 ci/scripts/check_doc_references.py --root .
python3 -c 'import xml.etree.ElementTree as ET; ET.parse("docs/architecture/diagrams/edgec_sidecar_profiles_editable.svg")'
```

本演示尚未接入 ctest。命令里的 QuickJS 库路径按 x86_64 写出（`.local/linux-x86_64`）；aarch64 主机需要换成 `.local/linux-aarch64`。

演示的通过条件是：三个进程同时存活并各自完成 `hello`、3 个 tick 与优雅退出，退出码全为 0；任一应用失败时脚本退出非 0。

## 7. 本演示证明了什么、没证明什么

已证明：

- Go、Python、C + QuickJS 三种应用能在同一 4B + JSON 帧协议上互操作，各占一个常驻操作系统进程。
- fd 3 继承、`hello` ABI 回执、`tick` 事件循环、`log`/`now`/`point_read`/`point_resolve` 同步 host 调用、ack 与 `app_will_stop` 优雅退出可端到端运行。
- 三语言 SDK/宿主共享同一握手语义；加入 `hello` 后 Python、Go、JS 的原有 conformance 仍全部通过。
- 进程表能量出真实 VmRSS（Python 明显高于 Go/QuickJS），trace 能看到每个请求/响应。

未证明：

- 产品 launcher、app-manager、`.eapp` 原生入口与安装路径接入。
- 每应用 uid/gid、cgroup v2、seccomp、只读根、`SO_PEERCRED` 与令牌不落盘等隔离承诺。
- 心跳失联判定、重启退避、故障注入、崩溃恢复与资源耗尽行为。
- 跨运行时一致性矩阵的完整填充、性能与延迟预算；C 档 shared 未实现。
- QuickJS 沙箱强度；本演示没有内存、栈或执行时间限制。
- CI 覆盖：本演示只按本文命令手工验证，未接入 ctest 或 CI 工作流。

## 8. 代码落点

| 文件 | 作用 |
| --- | --- |
| `examples/sidecar/run_demo.py` | 产品侧演示宿主：构建、socketpair/fd 3、hello、tick、host 调用、进程表、trace、停止与退出检查 |
| `examples/sidecar/go/main.go` | Go 应用：SDK dispatch、每 tick `now` + `log`、首 tick `point_resolve`/`point_read` |
| `examples/sidecar/python/app.py` | Python 应用：同一协议与常驻行为 |
| `examples/sidecar/quickjs/host.c` | C 宿主：内嵌 QuickJS，加载 `app.js`，实现 framing、hello、事件分发与 `edgeos` 同步调用 |
| `examples/sidecar/quickjs/app.js` | QuickJS 应用：每 tick 心跳日志，`app_will_stop` 后返回并让宿主退出 |
| `docs/architecture/diagrams/edgec_sidecar_profiles_editable.svg` | 整体与局部两块面板 |
