# 01 系统上下文

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。目标态内容按行标记。

## 1. 系统定位

EdgeC（产品名 EdgeOS）是运行在嵌入式 Linux 上的工业边缘计算平台。它面向长生命周期（10 到 15 年）的电力、储能与配电场景，把南向工业设备接入、北向主站通信、本地流计算、存储和应用托管放在一个进程或一组进程里。

平台有三个已进入构建的产品：

| 产品 | 角色 | 入口 |
|---|---|---|
| DCU | 配网智能融合终端。DL/T 698.45 从站、四遥、台区线损、停电与 SOE | `cmd/dcu/main.c:79` |
| IEMS | 工商业储能与微电网。PCS、BMS、防逆流、峰谷套利、应用托管 | `cmd/iems/main.c:27` |
| SmartBox | 智能配电箱与边缘网关。微断监控、漏电与温度保护 | `cmd/smart_box/main.c:18` |

另外有一组辅助交付物：

| 交付物 | 作用 | 入口 |
|---|---|---|
| `app-host` | 每个 WASM 应用一个 WAMR 客户进程 | `cmd/app-host/main.c:294` |
| `edgeos-launcher` | 拉起 app-host，设置 cgroup、uid、seccomp 与只读挂载 | `cmd/edgeos-launcher/main.c:433` |
| `edge-mcp-server` | 独立 MCP 守护进程，stdio、UDS 或 WebSocket | `cmd/edge_mcp_server/main.c:50` |
| `nexus_lab` | 算法演示程序 | `cmd/nexus_lab/main.c:142` |
| `appctl`、`edgeos-pack`、`edgeos-backup` | 运维工具 | `cmd/` 与 `tools/` |
| `web_ui_<product>` | 产品的静态 Web UI | `cmake/WebBuild.cmake:41`、`:85` |

根目录还有 15 个 `*_PRD.md`，覆盖机器人、雷达、医疗、HMI 等方向。它们目前是产品愿景，不是已交付产品；架构文档只在 06 中区分已落地与未落地。

## 2. 进程与部署形态

当前生产形态是一个 C 产品进程。Docker 镜像的入口是 IEMS 可执行文件（`docker/Dockerfile.prod:71-72`）。DCU 和 SmartBox 走同样的单进程模型。

IEMS 额外有一个应用进程模型：

1. 产品进程内的 app-manager 维护注册表与授权。
2. 产品进程通过 `edge_launcher_spawn` 创建 socketpair，再 fork 出 launcher（`cmd/iems/iems_app_runtime.c:454`，`adapters/linux_platform/src/edge_launcher_client.c:87`）。
3. launcher 校验应用根目录、设置 cgroup 与 uid/gid、降权、可选 seccomp，最后 `fexecve` 进入 app-host（`cmd/edgeos-launcher/main.c:181-195`、`:249-258`、`:283`、`:527`）。
4. app-host 通过继承的 fd 与产品进程通信（`cmd/app-host/main.c:205`、`:272-275`）。

DCU 与 SmartBox 没有接入这条应用链路。

Web UI 是静态资源，由产品安装到 `www/`。设备侧 HTTP 服务是手写的 libuv HTTP/1.1（`adapters/rest_api/src/rest_server.c:1104`、`:1187`）。开发态由 Vite 启动，并代理到 Node mock-server（`web/products/dcu/vite.config.ts:30-40`）。仓库内没有 systemd 单元；`docs/design/app-platform/11-process-topology.md:32-100` 描述的 systemd 监督属于目标态。

Go 代码是辅助面：

- `go/cmd/edge-api-core` 读取 C DataHub 的共享内存，暴露 :8080 JSON API（`go/cmd/edge-api-core/main.go:623-629`）。
- `go/cmd/smart-box-gateway` 是 SmartBox 专用网关，自带登录与 RBAC（`go/cmd/smart-box-gateway/main.go:134`、`:1191-1218`）。
- `go/cmd/edge-gateway` 是开发态反向代理，注册接口没有认证（`go/cmd/edge-gateway/main.go:44-53`、`:128`、`:320`）。

## 3. 运行时数据流

整体数据流是南向采集、影子缓存、多路消费。

```mermaid
flowchart LR
    DEV[现场设备] --> DRV[驱动与总线引擎]
    DRV --> HUB[DataHub 影子表]
    HUB --> SVC["服务型北向 698 / 104 / 645 / Modbus"]
    HUB --> PUSH["推送型北向 MQTT / SparkplugB"]
    HUB --> STORE[SQLite 存储]
    HUB --> API[REST / Web / Go sidecar]
    ROOT[产品组合根] -.装配.-> DRV
    ROOT -.装配.-> HUB
    ROOT -.装配.-> SVC
    ROOT -.装配.-> PUSH
```

```text
现场设备
  -> 驱动（adapters/io_drivers）
  -> 总线引擎与仲裁器（modules/edge_io、modules/edge_core）
  -> DataHub 影子表（modules/edge_core，infra 所有）
  -> 北向服务型（698/104/645 从站）
  -> 北向推送型（MQTT/SparkplugB）
  -> SQLite 存储与流计算
  -> Web REST、Go sidecar
```

两条关键规则：

1. 北向读影子，不触发南向读。DCU 698 的读路径经 `dcu_north_resolve_scalar`（`cmd/dcu/dcu_north_adapter.c:36`）调用 `dcu_698_value_for_oad`（`:42`），再到 `datahub_read_shadow_device`（`cmd/dcu/dcu_698_var.c:332`、`:121-125`）。
2. 控制写入必须经领域聚合根。DCU 698 ACTION 经对象表方法进入控制 sink（`cmd/dcu/dcu_698_object_model.c:921`、`cmd/dcu/dcu_698_class_control.c:11`），再由产品决定如何下发。

这两条规则在实现上有例外与缺口，见 00 债务登记的 D-07 与 D-18。

## 4. 架构约束

这些约束来自 `AGENTS.md`、ADR 和门禁脚本，是理解全部子系统前提：

- 依赖方向：外层依赖内层，domain 不依赖框架、数据库和 UI。由 `check_plane_isolation.py`、`check_component_boundary.py`、`check_architecture_graph.py` 强制。
- 限界上下文通过消费者定义的端口交互。端口头在 `foundation/include/`，实现放 `adapters/`。
- `modules/edge_core` 与受保护 foundation 头文件只读。改动登记在 `contracts/schema/core_readonly_whitelist.txt`。
- 协议 ID（698 OI/OAD、Modbus 寄存器、104 IOA、645 DI）只能出现在 `cmd/`。由 `check_protocol_id_isolation.py` 强制，但当前只做语法级检查，见 D-06。
- 实时路径禁止动态内存。由 `check_no_dynamic_memory.py` 与 `check_caller_allocated_storage.py` 强制。
- `pipe_msg_t` 是 64 字节跨进程 ABI（`foundation/include/pipe_msg.h:43`）。修改要单独评审。
- 本进程的实时等级是监督计算机，时间尺度 10 到 100 ms。电流环、FOC 与伺服留在 PCS 和 MCU 固件。
- 跨进程字节契约只包含 POD，指针不出进程。标量与事件是唯一跨进程承诺。
- 测点寻址不使用全局数字 TagID。ADR-0010 已废除全局契约编译器，产品使用行业原生标识。实际数据面仍有一个数字槽位回退路径，见 D-05。

## 5. 关键入口

| 主题 | 从这里开始 |
|---|---|
| 构建目标与产品启动 | 02 构建与组合 |
| DataHub、槽位、存储 | 03 数据面 |
| 驱动、仲裁、编解码 | 04 南向 |
| 698/104/645/MQTT 北向 | 05 北向 |
| 产品聚合与差异 | 06 产品域 |
| 应用宿主、REST、Web | 07 应用平台与 Web |
| 测试与门禁 | 08 质量门禁 |
| 结构债务与重构 | 00 债务登记，09 重构方案 |

## 6. 已知边界

- 本文集不覆盖硬件、BSP 与内核驱动。
- 部署与监督方式在仓库内没有生产级实现，只有 CPack 包与 Docker 镜像（`CMakeLists.txt:290-300`）。
- 根目录 PRD 描述的方向可能没有代码。判断一个方向是否落地，以 CMake 目标、`component.meta` 和测试为准。
