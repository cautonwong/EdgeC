# 01 系统上下文

状态：2026-12-30 复核（基线 `ec7050f6`）。本文描述当前实现。目标态内容按行标记。

## 1. 系统定位与产品
EdgeC（产品名 EdgeOS）运行在嵌入式 Linux 上，面向电力、储能与配电场景。它负责南向设备接入、北向主站通信、本地数据面、存储与应用托管。
每个产品由 `products/<p>/product.yaml` 声明依赖闭包，`-DEDGEC_PRODUCT=<p>` 只构建该闭包。

| 产品 | 角色 | 入口 | 运行时形态 |
|---|---|---|---|
| DCU | 配网智能融合终端。DL/T 698.45 从站、四遥、停电与 SOE | `targets/dcu/app/main.c:11` | 非 root 常驻进程；`products/dcu/product.yaml` 声明 `features.app_platform: true`（部署缺口见下） |
| IEMS | 工商业储能与微电网。PCS、BMS、防逆流、峰谷套利 | `targets/iems/app/main.c:16` | 非 root 常驻进程；`products/iems/product.yaml` 声明 `features.app_platform: true`（部署缺口见下） |
| FTU | 馈线终端。IEC 104 多主站、定值区、SOE | `targets/dist_terminal/app/main.c:75` | 单二进制；当前非 selftest 路径打印 `[DIST-READY]` 后退出；`features.app_platform: false` |
| DTU | 站所终端。多间隔、多开关、辅助 IO | `targets/dist_terminal/app/main.c:75` | 与 FTU 同二进制，角色由 `EDGEC_DIST_ROLE` 选择；`features.app_platform: false` |
辅助交付物：

| 交付物 | 作用 | 入口 |
|---|---|---|
| `app-host` | 每个 WASM 应用一个独立进程，进程内链接 WAMR | `targets/app-host/main.c:308` |
| `edgeos-launcher` | 非 root 监督服务：UDS 管理面、SO_PEERCRED、`.eapp` 验签/清单/策略、配额记账、经 helper 拉起与监督 app-host | `targets/edgeos-launcher/main.c` |
| `edgeos-launcher-helper` | 极小 root helper：唯一持权边界，仅 SPAWN 时做 setuid/setgid、mount namespace、chown、cgroup/kill 与 sidecar 物化 | `targets/edgeos-launcher/helper_main.c` |
| `edge-webd` | 唯一 Go 二进制：TLS、认证、RBAC、CSRF、静态 WebUI、WS | `go/cmd/edge-webd` |
| `appctl`、`edgeos-pack`、`edgeos-backup` | 运维工具 | `tools/appctl`、`tools/edgeos-pack`、`tools/edgeos-backup` |
| 静态 WebUI | 产品前端资源 | `cmake/WebBuild.cmake` |

## 2. 进程与部署形态
部署由 systemd 拉起。产品进程不拉起 `edge-webd`，也不拉起 `edgeos-launcher`。

| 单元 | 用户 | 作用 |
|---|---|---|
| `edgeos-launcher.service` | `edge-launcher`，附加组 `edgec`，空 capability | 常驻非 root 监督服务，监听 `/run/edgeos/launcher.sock`，经 `/run/edgeos-helper/helper.sock` 调用 helper |
| `edgeos-launcher-helper.service` | root，组 `edge-launcher` | 常驻极小特权 helper，仅接受 `edge-launcher` 的固定结构体请求 |
| `edge-iems.service` | `edge-iems`，附加组 `edge-launcher` | IEMS 产品进程，监听 `/run/edgec/iems.sock` |
| `edge-dcu.service` | `edge-dcu`，组 `edgec`（未加入 `edge-launcher`） | DCU 产品进程，监听 `/run/edgec/dcu.sock` |
| `edge-webd@<product>.service` | `edge-web` | 每个产品一个 Web 网关实例 |

| 部署 | 常驻进程 | 按需进程 | 稳态进程数 |
|---|---|---|---|
| IEMS | `iems`、`edgeos-launcher`、`edge-webd@iems` | 每个运行应用一个 `app-host` | 3 + N |
| DCU | `dcu`、`edgeos-launcher`、`edge-webd@dcu` | 每个运行应用一个 `app-host` | 3 + N |
| FTU/DTU | 无 | `edge-ftu` / `edge-dtu` 自检后退出 | 1（短命） |

`app-host` 最多 8 个（`components/edge_app_host/include/app_host_runtime.h:22`）。`edgeos-launcher` 最多托管 32 个应用（`targets/edgeos-launcher/main.c:32`）。

```text
systemd (root)
 ├─ edgeos-launcher.service        edge-launcher(非 root), 常驻   /run/edgeos/launcher.sock
 ├─ edgeos-launcher-helper.service root(极小), 常驻   /run/edgeos-helper/helper.sock
 ├─ edge-iems / edge-dcu            非 root, 常驻  /run/edgec/<product>.sock (UDS HTTP)
 │    └─ 启动请求 ──SEQPACKET + SCM_RIGHTS──> launcher
 │                                   └─ 固定协议 ──> helper ── fork/exec ──> app-host ×N（进程内链接 WAMR）
 └─ edge-webd@<product>             非 root, 常驻  TCP/TLS
浏览器 ──TLS──> edge-webd ──HTTP/1.1 over UDS──> 产品
app-host <──fd 3: 4B 大端长度 + JSON──> 产品
app-host 与 edge-webd 无直连；所有跨域数据经产品中转。
```

通信契约：

| 通信边 | 通道 | 关键细节 |
|---|---|---|
| 产品 → launcher | `AF_UNIX SOCK_SEQPACKET` + `SCM_RIGHTS` | 入 `launch_spec_t`，出 `launch_report_t`；请求携带 socketpair 子端 |
| 产品 ↔ app-host | `socketpair(AF_UNIX, SOCK_STREAM)` | app-host 继承 fd 3；4 字节大端长度 + JSON；单帧上限 1 MiB；无共享内存 |
| edge-webd → 产品 | HTTP/1.1 over `AF_UNIX SOCK_STREAM` | `/run/edgec/<product>.sock` 或 `EDGE_UDS_SOCK`；一连接一请求；标准 envelope |
| 浏览器 → edge-webd | HTTPS/TLS | 唯一网络入口；认证、RBAC、CSRF 在 edge-webd |
| app-host → edge-webd | 无 | 应用数据与控制全部经产品中转 |

生命周期：

- 启动：产品 app-manager 生成启动描述；非 root launcher 校验 `.eapp` 签名与路径并做策略/配额预检，再经固定结构体协议交给 root helper 设置 cgroup、只读挂载、专属 UID 与 seccomp，`fexecve` 进入 `app-host`。
- 停止：产品发 `app_will_stop`，等 2 秒 ack，关闭控制 fd；launcher 发 SIGTERM，2 秒后 SIGKILL。
- 异常退出：launcher 报 `launch_exit` 并给产品 SIGCHLD。IEMS 按 1/2/4/8/16 秒退避重试，最多 5 次；DCU 固定 100 ms。
- launcher 退出：产品轮询控制 fd，读到 EOF 即认定应用退出。
- WAMR 不是独立进程。`app-host` 链接 `iwasm::vmlib`，每个应用一个进程，应用代码不进入产品进程。

### 已知部署缺口
以下按 `ec7050f6` 的代码与 unit 文件复核，属于当前实现缺口，不是目标态。
- DCU 单元未加入 `edge-launcher` 组，也没有 `After=edgeos-launcher.service`；launcher 套接字为 `0660 root:edge-launcher`，`edge-dcu` 无法连接（`targets/dcu/systemd/edge-dcu.service:4,11`）。
- DCU 安装只验包，不保存 `<apps>/<app_id>/package.eapp`；launcher 每次 spawn 重新验包，会因包缺失失败。
- 单产品 DCU 构建不包含 launcher 与 app-host（`CMakeLists.txt:486-489` 只在 `EDGEC_PRODUCT=iems` 时加入）；默认 `use_launcher=true`，按当前打包拉不起应用。
- IEMS 的 launcher 要求 `<apps>/<id>/app-host` 归 root，产品以非 root 创建该目录，仓库内没有 chown 步骤。
- `edge-webd@.service` 传 `/run/edgec/%i-ctl.sock`，产品默认 `/run/edgec/<product>.sock`，需要外部 `EDGE_UDS_SOCK` 对齐；unit 未传 `--www`，静态 UI 不由该 unit 提供。
- FTU/DTU 的 `edge-ftu`/`edge-dtu` 当前不是常驻守护；验收由 `acceptance/dist_terminal/dist_terminal_product.py` 维持监听。

## 3. 运行时数据流
```text
现场设备 -> infra/drivers（io_drivers 等）-> 总线引擎与仲裁（components/edge_io）
        -> point_store（最新值真相，进程内）与 stream_ring（批量、事件、录波）
        -> 北向服务型（698/104/645/Modbus）与推送型（MQTT/Sparkplug）
        -> SQLite 单写者存储
        -> edge-webd 经产品 UDS 提供的 REST 视图
```
两条规则：
1. 北向读 `point_store` 的最新值，不触发南向读。
2. 控制写入经领域聚合根裁决，再交给驱动执行。
数据面、南向与北向的细节见 03、04、05。

## 4. 架构约束
这些约束由门禁脚本强制，是理解子系统的前提：
- 依赖方向：外层依赖内层；`domain/` 不依赖框架、数据库和 UI。由 `ci/scripts/check_plane_isolation.py`、`ci/scripts/check_component_boundary.py`、`ci/scripts/check_architecture_graph.py` 强制。
- 组件端口头归消费者自身的 `include/`；实现放 `infra/` 并依赖反转。
- `components/edge_core` 与受保护的 foundation 头文件只读；改动登记在 `contracts/schema/core_readonly_whitelist.txt`。
- 协议 ID（698 OI/OAD、Modbus 寄存器、104 IOA、645 DI）只能出现在 `targets/` 下，由 `ci/scripts/check_protocol_id_isolation.py` 强制。
- 实时路径禁止动态内存，由 `ci/scripts/check_no_dynamic_memory.py` 与 `ci/scripts/check_caller_allocated_storage.py` 强制。
- 跨进程字节契约只含 POD，指针不出进程。`pipe_msg_t` 是 64 字节消息值类型（`components/edge_core/include/pipe_msg.h`）。
- Linux 侧是监督实时级别（10 到 100 ms）。高频采样、1 ms SOE 与保护跳闸在独立 RT 协处理器平面，经 `rt_terminal_port_t` 交互。
- 测点寻址使用行业原生标识，不使用全局数字 TagID（ADR-0010）。

## 5. 关键入口
| 主题 | 从这里开始 |
|---|---|
| 构建目标与产品启动 | 02 构建与组合 |
| 数据面、槽位、存储 | 03 数据面 |
| 驱动、仲裁、编解码 | 04 南向 |
| 698/104/645/MQTT 北向 | 05 北向 |
| 产品聚合与差异 | 06 产品域 |
| 应用宿主、REST、Web | 07 应用平台与 Web |
| 测试与门禁 | 08 质量门禁 |
| 结构债务与重构 | 00 债务登记，09 重构方案 |

## 6. 已知边界
- 本文集不覆盖硬件、BSP 与内核驱动。
- FTU/DTU 的硬实时协处理器在仓库内只有模拟器（`infra/rt_coprocessor`）；真实 MCU/DSP/FPGA 链接与录波文件打包不在本仓库验证。
- 合成测试只能标记 `Tested (synthetic)`。真机与型式试验证据不在 CI 内。
- systemd 单元与默认 `/etc/edgeos/launcher-peers.conf` 已入库并随 CPack 包安装（`cmake/EdgePackaging.cmake`、`packaging/etc/edgeos/launcher-peers.conf`）；现场部署与密钥材料（如 `/etc/edgeos/launcher-ed25519.pub`）不在仓库内，本文只描述代码与 unit 文件的事实。
