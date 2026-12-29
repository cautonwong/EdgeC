# EdgeC

**标准嵌入式 Linux 用户态工业语义与扩展引擎**

[![CI](https://github.com/cautonwong/EdgeC/actions/workflows/ci.yml/badge.svg)](https://github.com/cautonwong/EdgeC/actions/workflows/ci.yml)
[![CodeQL](https://github.com/cautonwong/EdgeC/actions/workflows/codeql.yml/badge.svg)](https://github.com/cautonwong/EdgeC/actions/workflows/codeql.yml)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Language](https://img.shields.io/badge/language-C11-informational.svg)](#技术构成)
[![Platform](https://img.shields.io/badge/platform-Embedded%20Linux-informational.svg)](#定位)

EdgeC 是面向工业边缘设备的 C11 运行时与产品装配平台：一个产品进程把现场总线采集、数据通道、计算管线、北向上送和管理接口装配在一起。仓库内含两个产品线（DCU、IEMS）、可选的 WASM 应用宿主、Vue 前端与跨语言 SDK。

EdgeC 不自研 Linux 发行版、不改内核。它寄生于 Yocto / Buildroot / OpenWrt 等标准嵌入式 Linux 之上，把可复用的部分收敛为三样资产：**工业语义**（协议对象字典与点表映射）、**组合根装配**（静态组合根 + 消费者端口）、**证据**（守卫、验收向量与 CI 门禁）。新产品靠配置与装配交付，而不是靠分叉主干。

> 仓库里的代码能说明实现边界，不能说明交付状态。功能是否可用以 `acceptance/` 的验收结果与 CI 为准；本文只陈述已落地事实，未落地项在 [Roadmap](#roadmap) 中明确标注。

## 核心指标

| 指标 | 现状（已落地） |
| --- | --- |
| 首个产品线 | **DCU**（配电终端 / 集中器方向），DL/T 698.45 适用对象覆盖 **96.8%**（150/155），39 条验收向量索引到源码测试符号 |
| 语义字典 | **765 条**已核验条目（DL/T 698.45、DL/T 645、DLMS/COSEM），DLMS 条目按 Blue Book Ed.14 原文逐批核验 |
| 产品线 | DCU、IEMS（储能 / 能源管理，Release 二进制 4,048 KiB，预算 4,096 KiB） |
| 架构决策 | 27 份 ADR（`docs/adr/`），含 ADR-0031「标准嵌入式 Linux 用户态引擎」定位 |
| 质量门禁 | 86 个 `check_*.py` 守卫脚本（正反夹具 + 活树检查）、CTest 全量、ASan/TSan/UBSan、arm64、形式化验证、WebUI 验收 |
| 双生态工具链 | [hx](https://github.com/cautonwong/eureka)（包管理器 + schema 工具）已接入 CI；[module-registry](https://github.com/cautonwong/module-registry) 登记 7 个 CBB 并以联合 BOM + `hx cbb resolve` 做真账本求解验证 |
| 许可 | Apache-2.0（商标单独保留，见 [NOTICE](NOTICE)；贡献需签署 [CLA](CLA.md)） |

## 定位

| 层 | EdgeC 的选择 |
| --- | --- |
| 操作系统 | 标准嵌入式 Linux（Yocto / Buildroot / OpenWrt 寄生），不自研发行版、不改内核 |
| 实时性 | PREEMPT_RT 为底座，EdgeC 提供 RT 基础件与证据骨架（E0–E4 分级）；安全岛归 MCU 侧 |
| 中间件 | 引入成熟开源件（SQLite、libuv、open62541 等，许可台账随 SBOM 发布），不重复造轮子 |
| 自研范围 | 只自研组合根、消费者端口、配置 schema、健康/OTA 契约与工业语义字典 |
| 扩展模型 | WASM `.eapp` 应用（WAMR 宿主、进程隔离、熔断与资源计量）+ YAML Profile 配置二开 |
| 二开纪律 | 永远单主干：差异靠配置与装配；新产品加东西、不改老东西；共享层变更由变更者负责全部回归 |

## 已落地里程碑（Stage 0–4）

| Stage | 主题 | 落地内容 |
| --- | --- | --- |
| 0 | 止血 | Apache-2.0 + NOTICE + CLA、ADR-0031 定位、产品预算门禁、可分发产物（strip / RPATH / 版本）、SPDX + CycloneDX SBOM |
| 1 | 做硬 | 六个 P0 ADR：eMMC 写放大与 TSDB 压缩、毒丸隔离、异常淘汰与重试预算、WASM 切片 ABI 与熔断、failsafe 格、黑匣子与虚拟时钟回放 |
| 2 | 二开 | `targets/common` 共享骨架、脚手架 `tools/nd.py new target/profile`、affected CI、厂商 YAML Profile、配置 schema 版本迁移 |
| 3 | 夺位格 | 语义字典 v1、网关装配清单与一键检查、RT 证据骨架、种子目录（catalog） |
| 4 | 目录渠道 | 外部目录导入器（OpenWrt / Home Assistant / Zigbee2MQTT / evcc）、免费工具（字典检索、Profile 检查）、SoC 预认证清单与证据模板、目录治理草案 |

Stage 之后继续落地：DCU 产品线覆盖账与验收向量、hx 全链（`sync` 产锁 / `build` 实编双产物 / `cbb resolve` 求解）接入 CI、DLMS 字典多批原文核验、iems 体积压至预算内。

## 系统边界与数据流

```mermaid
flowchart TD
    meters[表计 / PLC / BMS / PCS]
    drivers[协议驱动<br/>infra/drivers/io_drivers]
    hub[DataHub<br/>进程内 API + SHM]
    stream[Stream Engine<br/>components/data_plane/stream_ring]
    north[北向<br/>components/edge_north]
    db[(SQLite)]
    rest[REST / UDS<br/>infra/uds_rpc]
    apphost[app-host<br/>独立进程，可选]
    web[Web 静态资源]
    browser[浏览器]
    cloud[SCADA / 云平台]

    meters <-->|工业协议| drivers
    drivers -->|采集值| hub
    hub -->|消息与唤醒| stream
    stream -->|结果与控制| hub
    hub --> north
    north <-->|MQTT / IEC104 等| cloud
    hub --> db
    rest --> hub
    browser --> web
    browser -->|HTTP| rest
    apphost -->|Host ABI，经产品代理| hub
```

| 单元 | 实际形态 | 说明 |
| --- | --- | --- |
| 产品进程 | `build/products/<product>/` 下的单个二进制 | 每台设备运行一个产品。产品决定启用哪些模块和驱动。 |
| DataHub | 产品进程内 API 加 POSIX 共享内存 | 消息环与影子数据。它不是独立服务，也没有监听端口。 |
| app-host | 独立进程，WAMR 运行时 | 只在启用 WASM 应用时启动。与产品进程之间用 socketpair 通信。 |
| Web 前端 | Vue/Vite 构建出的静态资源 | 由部署方式决定托管在哪，产品进程不强制提供它。 |
| Go 代码 | 工具与服务 | 只在与对应工具或部署组合一起使用时参与运行。 |

## 语义字典与点表（Scheme B）

- 语义字典（`catalog/semantic-dict/`）只管**对象语义**：698.45 / 645 / DLMS 对象 ID、名称、单位与核验等级。DLMS 条目按 Blue Book Ed.14 原文逐批核验，`scale_exp` 无据时保持 `null`，不硬抄 698 的 scaler。
- 点表统一走 **hx + `edge_point_mapping`**：映射文件经 hx `validate` / `gen` / `verify` 生成固件头，CI 校验字典 ID 存在性。本仓库不维护平行点表生成器。

## 双生态：hx 与 module-registry

EdgeC 是双生态的 Linux 侧（非 Linux 侧为 modular-001，当前冻结）：

| 组件 | 仓库 | 角色 |
| --- | --- | --- |
| hx | [cautonwong/eureka](https://github.com/cautonwong/eureka) | west 式包管理器 + schema 工具：`hx sync` 产 `hx.lock`、`hx build` 驱动真实构建并记录产物 sha256、`hx cbb resolve` 做版本约束求解（菱形依赖硬阻断、overrides 过期红） |
| module-registry | [cautonwong/module-registry](https://github.com/cautonwong/module-registry) | CBB 账本 + 联合 BOM（不含业务源码）：登记组件、pin、兼容矩阵，CI 以真账本跑 `hx cbb resolve` 验证 |

EdgeC CI 中 hx 为钉版构建（40 位 commit），对 iems mapping 与 Profile 做 validate/gen/verify、sync 产锁、build 实编 `dcu` + `iems` 双产物并校验记录；hx 缺失时 fail-closed。

## 快速开始

需要 CMake、Ninja、C11 编译器、Python 3，以及 `CMakeLists.txt` 中查找的依赖：libuv、cJSON、SQLite、ZLIB、zlog、Paho MQTT、CURL、QuickJS、iwasm、cmocka、OpenSSL。依赖安装与目标平台有关；交叉编译用 `cmake/toolchains/` 下对应的工具链文件。

```bash
# 配置并构建 C 核心，关闭前端可跳过 Web 构建
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
cmake --build build -j"$(nproc)"

# 全部 CTest 用例（ctest -N 可查）
ctest --test-dir build --output-on-failure

# 架构与卫生守卫，正反夹具加活树检查
python3 ci/scripts/run_guard_selftest.py
```

产品二进制落在 `build/products/<product>/`。`./test.sh` 是已配置 `build/` 的 C 单元测试入口。产品验收由独立的 `test-platform` 按 `acceptance/testplatform.sha` 固定版本驱动：

```bash
./test.sh
TESTPLATFORM=/path/to/test-platform ./acceptance/run.sh
```

前端单独构建：

```bash
cd web
npm ci
npm run test:unit
npm run build:all
```

新产品二开入口：`tools/nd.py new target/profile` 脚手架生成组合根骨架，配置走 YAML Profile；同域新产品只开新组合根 + 配置，不改共享层。

## 目录结构

| 路径 | 用途 |
| --- | --- |
| `targets/` | 产品与程序入口：`iems`、`dcu`、`dist_terminal`，以及 `app-host`、`edgeos-launcher`、共享装配 `common/` |
| `components/` | 可复用运行时组件，例如 `edge_core`、`edge_io`、`data_plane/stream_ring`、`edge_north`、`edge_app_host` |
| `infra/` | 基础设施与适配层：平台、驱动、SQLite、REST/UDS、MQTT、流桥接、传输等 |
| `domain/` | 领域逻辑：`app_governance`、`dcu_grid`、`iems_ess`、`dist_terminal`、`common` |
| `foundation/` | 基础类型、算法、协议编解码与缓冲池，不含 IO 与全局状态 |
| `products/` | 产品清单与部署目录：`iems`、`dcu`、`dtu`、`ftu`（含 `product.yaml` 预算与 Profile） |
| `catalog/` | 语义字典（`semantic-dict/`）与种子目录 |
| `sdk/` | WASM ABI/WIT 与 C、C++、Python、Go、JavaScript、Rust SDK |
| `web/` | Vue/Vite 前端、共享 Core 与前端测试 |
| `tests/`、`fuzz/`、`acceptance/` | 单元与集成测试、模糊测试、产品验收台架 |
| `ci/` | 守卫脚本、预算基线与 CI 门禁 |
| `docs/` | 设计、ADR、开发手册与协议资料 |
| `go/` | Go 工具与服务代码 |

关键代码位置：

| 你要找的东西 | 起点 |
| --- | --- |
| 产品入口 | `targets/iems/app/main.c`、`targets/dcu/app/main.c`，装配在 `targets/<product>/app/assembly.c` |
| 产品组合根 | `targets/<product>/`，每个产品各有一份 |
| 端口定义 | `foundation/include/` 下的 `*_port.h` 与类型头 |
| DataHub | `components/edge_core/include/datahub.h` |
| 驱动与总线 | `infra/drivers/io_drivers/`，编排在 `components/edge_io/` |
| 北向 | `components/edge_north/`，传输实现见 `infra/drivers/mqtt_transport/`、`infra/iec104_transport/` |
| REST 与 UDS | `infra/uds_rpc/` |
| WASM 宿主与应用 ABI | `components/edge_app_host/`、`targets/app-host/`、`sdk/wit/` |
| 本地存储 | `infra/storage/sqlite_adapters/` |
| SDK | `sdk/c/`、`sdk/cpp/`、`sdk/python/`、`sdk/go/`、`sdk/js/`、`sdk/rust/`，一致性测试在 `sdk/conformance/` |

## 架构约定

- 产品组合根位于 `targets/<product>/`，只做装配与生命周期。产品领域逻辑归产品目录自己维护。
- 模块之间通过消费者定义的端口通信，实现放在 `infra/` 或产品目录。依赖方向由 `check_plane_isolation.py`、`check_component_boundary.py` 强制。
- ADR-0010 已决定废除全局中心化契约编译器和全局数字 TagID。`contracts/` 不是新的全局产品点表来源，见 [`docs/adr/0010-eliminate-global-contracts-and-tagid.md`](docs/adr/0010-eliminate-global-contracts-and-tagid.md)。
- WASM ABI 的当前约定与已知限制见 [`sdk/README.md`](sdk/README.md) 和 [`docs/wasm_micro_app_guide.md`](docs/wasm_micro_app_guide.md)。设计目标不等于已交付能力。

## 运行时要注意的行为

- **WASM 应用默认经 `edgeos-launcher` 启动，launcher 拒绝非 root 调用方。** 本地以普通用户调试应用时不会启动成功。设 `EDGEC_LAUNCHER=0` 可以绕过 launcher 直接拉起 app-host，同时失去 uid、cgroup 与 seccomp 隔离。launcher 降权为已知跟踪项（#652），纯软件请求校验切片已落地，执行体降权待真机。
- **产品 stdout 是行缓冲。** 入口调用 `setvbuf(stdout, NULL, _IOLBF, 0)`，状态行接管道也能及时出现。验收台架不允许用 `stdbuf` 掩盖缓冲问题，`check_iems_stdout_line_buffered.py` 会拦。
- **构建不改写已跟踪文件。** `cmake/WebBuild.cmake` 用 `npm ci`，干净工作树构建后 `git status` 应为空。
- **控制写必须带解析出的从站地址。** 地址来自 `poll_tasks`/`inventory`，写死会打在共享 RS485 总线上的错误表计。`check_iems_control_slave.py` 会拦。

## Roadmap

以下为未落地项，不构成已交付能力宣称：

- **等硬件**：DCU 7 项 `HW_GATED` 真机/HIL 消项与端到端 698.45 真机验收证据；DLMS 等级 3 真机对账（真实表计读回 `scaler_unit`）。
- **等双生态解冻**：hx 固件点表导出后端（定点 + `scale_exp`、禁用 `double`）；modular-001 MCU 侧接入 module-registry 与跨生态联合 BOM；双端可复现构建与互通验证。
- **持续推进**：DLMS 字典剩余条目原文核验；iems waiver（coverage 口径）清零，期限 2027-03-31；目录治理与 SoC 预认证证据（当前为草案/清单，未对外发布）。

## 技术构成

C11 核心（CMake + Ninja）、SQLite（WAL）、libuv、WAMR（WASM 宿主）、open62541（OPC UA）、Paho MQTT、Vue/Vite 前端、Go 工具链、Rust 工具 hx（eureka 仓库）。第三方组件与许可见 SBOM（SPDX / CycloneDX，随 CI 产出）与 [NOTICE](NOTICE)。

## 进一步阅读

- [开发手册](docs/EDGEOS_DEV_HANDBOOK.md)
- [设计决策（ADR）](docs/adr/)，定位见 [ADR-0031](docs/adr/0031-standard-linux-userspace-engine.md)
- [DCU 覆盖审计](docs/design/DCU_698_COVERAGE_AUDIT.md) 与 [DCU 发布清单](docs/design/DCU_RELEASE_CHECKLIST.md)
- [语义字典](catalog/semantic-dict/README.md) 与 [DLMS 核验记录](catalog/semantic-dict/DLMS_VERIFICATION.md)
- [IEMS 上下文](targets/iems/CONTEXT.md)
- [Web 前端说明](web/README.md)
- [SDK ABI 与一致性测试](sdk/README.md)

## 贡献与许可

贡献流程见 [CONTRIBUTING.md](CONTRIBUTING.md)，贡献需签署 [CLA](CLA.md)。本项目以 [Apache License 2.0](LICENSE) 发布；EdgeC 商标单独保留，第三方与 vendor 代码的许可边界见 [NOTICE](NOTICE)。商业语义层与 LTS 服务不在本仓库范围内。
