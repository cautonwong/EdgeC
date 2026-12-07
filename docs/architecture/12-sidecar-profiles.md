# 12 Sidecar 执行档位与端态演示

状态：2026-12-07，基线 `main@d4405c7a`（分支 `feat/sidecar-formal`）。A 与 B 都走产品安装、启动与 launcher 路径；C 仍未实现。`test_sidecar_guardrail` 是 A/B 的可重复 ctest 门禁。

## 1. 三档执行模型

应用清单用 `execution_profile` 声明档位，由宿主策略准入；语言、运行时引擎与档位是三个独立字段。产品进程不属于任何档位，永远不加载应用代码（设计依据：[04-isolation-and-faults.md](../design/app-platform/04-isolation-and-faults.md)）。

| 档位 | 隔离单元 | 保证 | 残余风险 | 当前状态 |
| --- | --- | --- | --- | --- |
| A `wasm` | 一个 WASM 实例，运行在专用 `app-host` 进程 | 实例间线性内存不可见；单实例 trap 不影响兄弟实例；CPU 可被 epoch/fuel 中断 | `app-host` 崩溃带走该进程内全部实例 | 已实现：`targets/app-host/main.c`，链接 WAMR；产品经 launcher 拉起 |
| B `sidecar` | 一个操作系统进程 | 崩溃、泄漏、死循环只影响自己；可用 cgroup 限制资源 | 进程数与内存上限必须显式配置；逐应用 uid/cgroup/seccomp 由 launcher 统一施加 | 已实现：`.eapp` payload 为单文件入口（ELF 或 `#!` 脚本），app-manager 保存 `execution_profile`，`app_host_runtime` 按档位启动，launcher 从签名包解出 payload 并校验哈希后 fexecve |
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
| 产品 ↔ sidecar (B) | 同一 socketpair/帧协议；应用为独立原生进程 | 已实现：产品 runtime 直接 spawn 或经 launcher spawn |
| edge-webd → 产品 | HTTP/1.1 over `AF_UNIX SOCK_STREAM` | 已实现 |
| app-host / sidecar → edge-webd | 无直连 | 应用数据与控制全部经产品中转 |

产品侧由 `app-manager` 安装并持久化签名包，`app_host_runtime_start_ex` 按 manifest 的 `execution_profile` 选择启动方式；launcher 读取签名 manifest，wasm 档执行固定的 app-host，sidecar 档执行签名包里的 payload。C 档 `shared` 仍未实现，安装与启动都拒绝。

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

`instance_token` 每次启动重新生成，只存在内存中，不写文件、不打日志；本演示的进程表与 trace 都不打印完整令牌。产品 runtime 在 sidecar 子进程启动前发送同一 `hello` 请求，`id` 固定为 0，避免与后续事件 ack 的 id 相撞；应用回执由 ABI server 按未知无 `fn` 帧忽略。设计文档中的首帧 2 秒超时与 `hello_ack` 命名见 `docs/design/app-platform/11-process-topology.md`；本演示沿用同一握手语义，超时取 5 秒以便观察。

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

应用记录停止日志、回 ack、关闭 fd 并以 0 退出。产品 runtime 等待 ack 与进程退出，`APP_HOST_STOP_GRACE_MS`（2 秒）后释放 launcher 控制 fd / SIGTERM，再由 launcher 的兜底 deadline SIGKILL；演示宿主把同一语义放宽到 5 秒以便观察。

## 4. 生命周期与进程拓扑

| 阶段 | 产品实现 |
| --- | --- |
| 构建 | `.eapp` payload 为 wasm（A）或单文件入口（B：ELF 或 `#!` 脚本）；manifest 的 `execution_profile` 决定语义；签名覆盖 manifest 与 payload |
| 安装 | app-manager 校验 `.eapp`（sidecar 跳过 wasm import 白名单，要求 payload 非空且可执行），把 `execution_profile` 写入注册表，入口写到 `<apps_root>/<app_id>/` 并置为可执行；签名包留在 `package.eapp` |
| 拉起 | runtime 生成启动描述；wasm 档 launcher 执行固定 app-host；sidecar 档 launcher 从签名包解出 payload 到 root 属主的 `app.payload`，校验 SHA-256 后 fexecve；同一 cgroup/uid/seccomp/mount 沙箱 |
| 握手 | 首帧 `hello`，等 `abi` 回执；失败按启动失败计数 |
| 运行 | 0.5 秒 tick（由 manifest `tick_ms` 决定），应用可同步调 host；事件投递与 Host 调用 deadline 由共享 ABI server 处理 |
| 停止 | `app_will_stop`，等 ack 与 exit 0，超时后 TERM/KILL；launcher 控制 fd 关闭即兜底终止 |
| 异常 | launcher 报 `launch_exit`；产品按 1/2/4/8/16 秒退避重试，最多 5 次 |

sidecar 进程数上限、Python 计 2 槽、内存与 CPU 配额是目标态数字，见 `docs/design/app-platform/04-isolation-and-faults.md`，本演示未验证。

## 5. 隔离与状态

sidecar 与 wasm 共用 launcher 的隔离边界，均已接入：

- 每应用独立 uid/gid，从 20000–29999 按 app_id 哈希分配；payload 以 root 属主、无 suid 的副本执行，路径经 `realpath` 校验必须在 apps root 内。
- cgroup v2：`memory.high` / `memory.max` / `memory.oom.group` / `cpu.max` / `pids.max` / `nofile`；无 cgroup v2 时退化 `setrlimit` 并在 `platform` 元组公布 `isolation_level`。
- seccomp 白名单默认拒绝文件写入、`ptrace`、`mount` 与网络 socket；只读根与 tmpfs home。
- 身份同时由继承 fd 与独立 uid 保证；外部拉起场景用 `SO_PEERCRED` 校验对端。
- 令牌只在内存；没有共享内存或 eventfd；应用状态经 Host ABI 与产品端口读写。
- QuickJS 目标态需要内存上限、栈上限与中断；当前 C 宿主只实现同步调用与事件分发，不是安全沙箱，安全边界由 launcher 提供。

## 6. 运行与验证

```bash
# 产品路径门禁：A 与 B 都走真实 app-host/runtime/ABI server（root 时包含 launcher）
ctest --test-dir /tmp/edgec-build/sidecar-formal -R '^test_sidecar_guardrail$' --output-on-failure

# 端态演示（独立于产品路径，方便观察进程表与 trace）
python3 examples/sidecar/run_demo.py

# SDK conformance（改了 SDK 的 hello 处理，需重跑）
python3 sdk/python/test_conformance.py
( cd sdk/go && go test ./... )
node sdk/js/test_conformance.mjs

# 文档引用与图
python3 ci/scripts/check_doc_references.py --root .
python3 -c 'import xml.etree.ElementTree as ET; ET.parse("docs/architecture/diagrams/edgec_sidecar_profiles_editable.svg")'
```

`run_demo.py` 的 QuickJS 库路径按 x86_64 写出；aarch64 主机需换成 `.local/linux-aarch64`。

`test_sidecar_guardrail` 的档位覆盖：| ctest 用例 | 档位 | 真实组件 | 断言 |
| --- | --- | --- | --- |
| `test_wasm_profile_guardrail` | A | `edge_eapp_build/validate`、真实 `app-host`、`app_host_runtime_start_ex`、ABI server | 包校验、ABI resolve/read/publish/log、PID 存活、`app_will_stop` ack 与干净退出 |
| `test_sidecar_go_guardrail` | B | app-manager + SQLite、`.eapp` 校验、runtime 直接 spawn、ABI server | Go 入口常驻，profile=sidecar，3 tick、log/now、ack 与退出 |
| `test_sidecar_python_guardrail` | B | 同上 | Python 单文件入口同上 |
| `test_sidecar_quickjs_guardrail` | B | 同上 | QuickJS 单文件入口同上 |
| `test_sidecar_launcher_guardrail` | B | 额外经 `edgeos-launcher`：签名包、payload 解包/哈希、fexecve | root 下 Python 入口常驻、`app.payload` 可执行、3 tick、ack 与退出 |

测试失败时 cmocka 用例名直接指向档位与入口。`test_sidecar_launcher_guardrail` 在非 root 环境 `skip()`，其余用例在普通 ctest 下运行。

## 7. 已证明与未证明

已证明（产品路径由 `test_sidecar_guardrail` 重复验证）：

- A：`.eapp` wasm 包通过真实 app-host 启动，ABI resolve/read/publish/log 完成，进程存在且 `app_will_stop` 后干净退出。
- B：Go、Python、QuickJS 三个单文件入口经 `.eapp` 校验、app-manager 安装、runtime 启动后常驻，完成 hello、3 个 tick、log/now 与优雅退出；注册表回读 `execution_profile=sidecar`。
- B（launcher）：root 环境下 launcher 从签名包解出 payload，写入 root 属主的 `app.payload`，SHA-256 与签名 payload 一致后 fexecve；同一 cgroup/uid/seccomp/mount 沙箱。
- 三语言 SDK/宿主共享同一握手语义；加入 `hello` 后 Python、Go、JS 的原有 conformance 仍全部通过。
- 进程表能量出真实 VmRSS（Python 明显高于 Go/QuickJS），trace 能看到每个请求/响应。

未证明：

- 每应用 uid/gid 的持久分配与卸载后不复用；cgroup 控制器在真实 systemd 部署下的可用性。
- seccomp 白名单对任意第三方解释器/运行时的完备性；QuickJS 自身的内存/栈/执行时间限制。
- 心跳失联判定、重启退避、故障注入、崩溃恢复与资源耗尽行为。
- 跨运行时一致性矩阵的完整填充、性能与延迟预算；C 档 shared 未实现。
- DCU 的 package.eapp 持久化与 systemd 打包缺口（见 07 D-33）。

## 8. 代码落点

| 文件 | 作用 |
| --- | --- |
| `components/edge_mgmt/src/edge_eapp.c` | `.eapp` 校验/构建：按 `execution_profile` 分支，sidecar 跳过 wasm import 白名单并要求 ELF/`#!` payload |
| `components/edge_mgmt/src/edge_app_mgr.c` | 安装/升级保存 `execution_profile`，sidecar 入口落盘后置为可执行 |
| `components/edge_app_host/src/app_host_runtime.c` | `app_host_runtime_start_ex` 的 profile 分支：wasm 参数或 sidecar `--fd 3`；直接 spawn 与 launcher spawn |
| `targets/edgeos-launcher/eapp_verify.c` | 从签名包读 manifest profile 与 payload；sidecar 解出 root 属主副本并校验 SHA-256 |
| `tests/test_sidecar_guardrail.c` | A/B ctest guardrail（本文件 §6 的五个用例） |
| `examples/sidecar/run_demo.py` | 产品侧端态演示宿主：构建、socketpair/fd 3、hello、tick、host 调用、进程表、trace、停止与退出检查 |
| `examples/sidecar/go/main.go` | Go 应用：SDK dispatch、每 tick `now` + `log`、首 tick `point_resolve`/`point_read` |
| `examples/sidecar/python/app.py` | Python 单文件入口：内联 4B + JSON 协议，无仓库内 import |
| `examples/sidecar/quickjs/host.c` | QuickJS 单文件入口：app.js 已嵌入 C 字符串，实现 framing、hello、事件分发与 `edgeos` 同步调用 |
| `docs/architecture/diagrams/edgec_sidecar_profiles_editable.svg` | 整体与局部两块面板 |
