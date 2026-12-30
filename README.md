# EdgeC

**标准嵌入式 Linux 用户态工业语义与扩展引擎**

[![CI](https://github.com/cautonwong/EdgeC/actions/workflows/ci.yml/badge.svg)](https://github.com/cautonwong/EdgeC/actions/workflows/ci.yml)
[![CodeQL](https://github.com/cautonwong/EdgeC/actions/workflows/codeql.yml/badge.svg)](https://github.com/cautonwong/EdgeC/actions/workflows/codeql.yml)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Language](https://img.shields.io/badge/language-C11-informational.svg)](#技术构成)
[![Platform](https://img.shields.io/badge/platform-Embedded%20Linux-informational.svg)](#定位)

**一句话：让工业边缘产品靠配置与装配交付，而不是靠为每个客户分叉一份 C 代码。**

EdgeC 是面向工业边缘设备的 C11 运行时与产品装配平台：一个产品进程把现场总线采集、数据通道、计算管线、北向上送和管理接口装配在一起。`products/` 声明 DCU、IEMS、FTU、DTU 四个产品清单；当前交付重心为 DCU 与 IEMS（具备完整产品运行时），FTU/DTU 是共享 `domain/dist_terminal` 的薄剖面（当前非 selftest 路径打印 `[DIST-READY]` 后退出）。仓库另含 WASM 应用宿主、Vue 前端与跨语言 SDK。

EdgeC 不自研 Linux 发行版、不改内核。它寄生于 Yocto / Buildroot / OpenWrt 等标准嵌入式 Linux 之上，把可复用的部分收敛为三样资产：**工业语义**（协议对象字典与点表映射）、**组合根装配**（静态组合根 + 消费者端口）、**证据**（守卫、验收向量与 CI 门禁）。

## 行业痛点

做过工业网关 / 配电终端 / 储能 EMS 的团队，对下面四件事都不陌生：

| 痛点 | 典型表现 | 代价 |
| --- | --- | --- |
| **厂商 C 代码税** | 每接一家 PCS / BMS / 表计，就在产品代码里硬编码一套寄存器表、缩放系数与特殊分支 | 新厂商接入以周计；改一处怕碰坏另一家 |
| **协议语义碎片化** | 698.45 / 645 / DLMS / Modbus 各有一套点表、单位与 scaler，靠人肉对齐，错一位就是 1000 倍 | 联调才发现量纲错误；字典无核验等级，敢用不敢信 |
| **多产品线分支失控** | 每个客户、每条产品线拉一条分支，修复无法回流，主干与交付版渐行渐远 | 产品线越多，维护成本超线性增长；向后兼容无从谈起 |
| **证据缺失** | 「支持某协议」只有口头承诺，没有覆盖账、验收向量与可重跑的门禁 | 送检、验收、客户评审时拿不出证据；回归靠人肉 |

## EdgeC 的解决方案

| 痛点 | EdgeC 的解法 | 已落地形态 |
| --- | --- | --- |
| 厂商 C 代码税 | **YAML Profile 配置二开**：厂商差异写成声明式 Profile（地址、缩放、映射），不写 C；脚手架生成新产品组合根骨架 | 3 个厂商 Profile 示例 + 结构校验；3 份示例地址/倍率/单位均标注 `UNCHECKED` 占位（需按厂商手册核验后出货）；`tools/nd.py new target/profile` 脚手架 |
| 协议语义碎片化 | **语义字典单源（Scheme B）**：字典只管对象语义并标注核验等级，点表统一走 hx + `edge_point_mapping` 生成，CI 校验 ID 存在性；无据的 `scale_exp` 保持 `null`，不硬抄 | 793 条对象语义条目（698 514 / 645 15 / DLMS 264；DLMS 中 240 按 Blue Book Ed.14 原文核验、24 为仓内交叉核验，均非真机核验），未核 DLMS 8595 条按需生成、不入库；曾靠此查出并更正 1000 倍 scaler 错配 |
| 多产品线分支失控 | **静态组合根 + 消费者端口 + 永远单主干**：产品差异靠组合根装配与配置；新产品加东西、不改老东西，共享层变更由变更者负责全部回归 | DCU / IEMS 双产品线同主干；hx schema validate/gen/verify + sync + build 已接入 CI；module-registry 账本/联合 BOM/`hx cbb resolve` 当前不在本仓，本仓 CI 未验证 |
| 证据缺失 | **守卫 / 证据体系**：架构守卫带正反夹具、覆盖账与验收向量索引到源码符号、预算门禁、SBOM、sanitizer 与形式化验证全进 CI | 91 个 `check_*.py` 守卫脚本（另有 3 个 `check_*.sh`）、39 条 DCU 验收向量、SPDX + CycloneDX SBOM、全量 CI 矩阵 |

扩展侧同样走「装配而非分叉」：WASM `.eapp` 应用经独立宿主进程隔离运行（熔断、资源计量、切片 ABI），新功能以应用或 Profile 交付，不进产品主干打补丁。现状注意：`products/dcu/product.yaml` 与 `products/iems/product.yaml` 都声明 `app_platform: true`，`products/dtu/product.yaml` 与 `products/ftu/product.yaml` 声明 `app_platform: false`；单产品构建只在 `EDGEC_PRODUCT=iems` 时加入 `edgeos-launcher` 与 `app-host`（`CMakeLists.txt:486-489`）；`edge-dcu.service` 也尚未加入 `edge-launcher` 组或 `After=edgeos-launcher`。DCU 单产品构建与部署的应用平台限制详见 [架构文档 01](docs/architecture/01-system-context.md) 的“已知部署缺口”。

## 优势对比

诚实对比，不贬低任何一条路线——它们各有适用场景：

| 维度 | 自研网关（项目制） | 通用 IoT 平台 | 发行版方案（Yocto / Buildroot / OpenWrt） | **EdgeC** |
| --- | --- | --- | --- | --- |
| 定位 | 一单一项目 | 云端设备管理与数据平台 | 操作系统与镜像构建 | 寄生于发行版之上的**用户态工业语义与装配引擎** |
| 工业协议语义 | 每个项目重写点表 | 多为通用物模型，698/645/DLMS 语义需自建 | 不提供 | **793 条对象语义字典（含核验等级）+ 点表单源生成** |
| 新厂商 / 新产品 | 改 C 代码、拉分支 | 配置物模型，现场协议仍需自研适配 | 重做镜像与包 | **YAML Profile + 组合根装配，单主干** |
| 交付证据 | 靠项目文档 | 平台侧日志与报表 | 构建可复现（镜像层） | **覆盖账、验收向量、守卫、SBOM、预算门禁全进 CI** |
| 实时与隔离 | 视项目而定 | 云端为主，现场实时性不在其内 | PREEMPT_RT 等内核能力 | PREEMPT_RT 底座 + RT 证据骨架；WASM 应用进程隔离与熔断 |
| 适用场景 | 一次性定制、强硬件耦合 | 大规模设备上云、运营分析 | 定制镜像与系统裁剪 | **多产品线、多厂商、长周期维护的工业边缘产品族** |

EdgeC 不替代发行版（它跑在发行版之上），不替代云平台（北向以 MQTT / IEC104 等标准协议对接），也不承诺真机证据之外的能力——未落地项见 [Roadmap](#roadmap)。


> 仓库里的代码能说明实现边界，不能说明交付状态。功能是否可用以 `acceptance/` 的验收结果与 CI 为准；本文只陈述已落地事实，未落地项在 [Roadmap](#roadmap) 中明确标注。

## 已落地证据（数字）

| 指标 | 现状（已落地） |
| --- | --- |
| 首个产品线 | **DCU**（配电终端 / 集中器方向），DL/T 698.45 适用对象覆盖 **96.8%**（150/155），39 条验收向量索引到源码测试符号 |
| 语义字典 | **793 条**对象语义条目：DL/T 698.45 514（ACL 广告 150）+ DL/T 645-2007 15 + DLMS/COSEM 264（240 条 Blue Book Ed.14 原文核验 + 24 条仓内交叉核验，均非真机核验）；未核 DLMS 矩阵 8595 条按需生成、不入库 |
| 产品线 | DCU、IEMS（储能 / 能源管理）；IEMS Release 二进制 3,824 KiB（CI coverage 口径实测 4,524 KiB 仍超 4,096 KiB 预算，由 waiver 覆盖至 2027-03-31，ceiling 4,864 KiB） |
| 架构决策 | 26 份 ADR（`docs/adr/`），含 ADR-0031「标准嵌入式 Linux 用户态引擎」定位 |
| 质量门禁 | 91 个 `check_*.py` 守卫脚本（另有 3 个 `check_*.sh`；正反夹具 + 活树检查）、CTest 全量、ASan/TSan/UBSan、arm64、形式化验证、WebUI 验收；发布包由 `check_package_contents.py` 在 CI 发布矩阵校验 |
| 双生态工具链 | [hx](https://github.com/cautonwong/eureka)（包管理器 + schema 工具）以钉版源码构建并接入 CI：对 iems mapping 与 3 份 Profile 做 schema validate，gen 与仓内头逐字节比对并 verify，sync 产 `hx.lock`，build 实编 `dcu`+`iems` 并记录产物 sha256；本仓没有 module-registry 账本/联合 BOM 文件，CI 没有 `hx cbb resolve` 步骤，外部 module-registry 的 CBB 登记本仓无法核验 |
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

Stage 之后继续落地：DCU 产品线覆盖账与验收向量；hx 全链（`sync` 产锁 / `build` 实编 `dcu`+`iems` 双产物并记录 sha256）接入 CI；DLMS 字典多批原文核验；iems 体积按 Release 口径降至 3,824 KiB（CI coverage 口径 4,524 KiB 仍由 waiver 覆盖，尚未压至预算内）。

## 系统边界与数据流

```mermaid
flowchart TD
    meters[表计 / PLC / BMS / PCS]
    drivers[协议驱动<br/>infra/drivers/io_drivers]
    hub[DataHub<br/>进程内 memfd 环 + point_store]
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
    stream --> db
    rest --> hub
    browser --> web
    browser -->|HTTP| rest
    apphost -->|Host ABI，经产品代理| hub
```

| 单元 | 实际形态 | 说明 |
| --- | --- | --- |
| 产品进程 | `build/products/<product>/` 下的单个二进制 | 每台设备运行一个产品。产品决定启用哪些模块和驱动。 |
| DataHub | 产品进程内 API（`components/edge_core/include/datahub.h`） | 进程私有 memfd 事件环（POD-only `stream_event_t`）+ 进程内订阅；最新值在进程内 `point_store`，不跨进程共享影子表；不是独立服务，也没有监听端口。 |
| app-host | 独立进程，WAMR 运行时 | 只在启用 WASM 应用时启动。与产品进程之间用 socketpair 通信。 |
| Web 前端 | Vue/Vite 构建出的静态资源 | 由部署方式决定托管在哪，产品进程不强制提供它。 |
| Go 代码 | 唯一 Go 服务 `go/cmd/edge-webd` | 管理面经产品 UDS 代理；不再包含其他 Go 命令。 |

## 语义字典与点表（Scheme B）

- 语义字典（`catalog/semantic-dict/`）只管**对象语义**：698.45 / 645 / DLMS 对象 ID、名称、单位与核验等级。793 条 = 698 514 + 645 15 + DLMS 264；DLMS 里 240 条为 Blue Book Ed.14 原文核验、24 条为仓内交叉核验（均非真机核验），`scale_exp` 无据时保持 `null`，不硬抄 698 的 scaler。未核 DLMS 矩阵 8595 条仅按需生成，不入库。
- 点表统一走 **hx + `edge_point_mapping`**：映射文件经 hx `validate` / `gen` / `verify` 生成固件头，CI 校验字典 ID 存在性。本仓库不维护平行点表生成器。

## 双生态：hx 与 module-registry

EdgeC 是双生态的 Linux 侧（非 Linux 侧为 modular-001，当前冻结）：

| 组件 | 仓库 | 角色 |
| --- | --- | --- |
| hx | [cautonwong/eureka](https://github.com/cautonwong/eureka) | west 式包管理器 + schema 工具；当前 CI 实际使用 `hx schema validate`、`hx schema gen`、`hx schema verify`、`hx sync`（产 `hx.lock`）与 `hx build`（记录产物 sha256）。`hx cbb resolve` 未在本仓 CI 调用 |
| module-registry | [cautonwong/module-registry](https://github.com/cautonwong/module-registry) | 外部 CBB 账本/联合 BOM 仓库；本仓没有其账本、BOM 文件或克隆步骤，外部登记数量与兼容矩阵在本仓无法核验 |

EdgeC CI 中 hx 为钉版构建（eureka commit `bf83586b267122bbcd44a12e6b2084cb216667d2`）：`ci/scripts/check_hx_ci.py` 对 `targets/iems/mappings/iems_modbus_mapping.yaml` 与 3 份 Profile 做 `schema validate`，`schema gen` 输出与仓内 `targets/iems/generated/iems_modbus_mapping_gen.h` 逐字节比对并 `schema verify`；在临时 workspace 用 `hx sync` 写 `hx.lock`（须记录解析出的 HEAD 40 位 commit），再用 `hx build` 实编 `dcu` 与 `iems` 两个产品二进制并校验 `hx-build-record.yaml` 中 64 位 hex sha256。CI 设 `EDGEC_REQUIRE_HX=1`，hx 缺失时 fail-closed。本仓 CI 未运行 `hx cbb resolve`。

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
| `foundation/` | 基础类型、算法、协议编解码与缓冲池，不含 IO；当前有 3 个历史注册型可写全局（`edge_log` / `edge_thread_port` / `hal_crypto` 的注册 sink，登记在 `ci/baseline/global_state_allowlist.tsv`，由 `check_global_state_placement.py` 只减跟踪） |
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
| 端口定义 | 系统原语端口头在 `foundation/include/`（`edge_allocator_port.h`、`edge_clock_port.h`、`edge_log.h`、`hal_crypto.h`、`edge_thread_port.h`）；业务与组件端口头归属消费者 `include/`（如 `components/*/include/`） |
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

- **WASM 应用默认经 `edgeos-launcher` 启动，launcher 拒绝非 root 调用方。** 本地以普通用户调试应用时不会启动成功。`EDGEC_LAUNCHER=0` 绕过只在编译时开启 `-DEDGEC_ALLOW_UNPRIVILEGED_TEST_BYPASS=ON` 的测试/验收构建有效（该 option 默认 `OFF`；生产构建中 `edge_launcher_env_bypass_allowed()` 返回 false，产品忽略该变量），同时失去 uid、cgroup 与 seccomp 隔离。launcher 的 `drop_privileges()` 已实现 `setgroups`/`setgid`/`setuid` 并回读校验 uid/gid；真机环境下的完整隔离验证尚未在 CI 覆盖（#652 的真机验证部分）。
- **产品 stdout 是行缓冲。** 入口调用 `setvbuf(stdout, NULL, _IOLBF, 0)`，状态行接管道也能及时出现。验收台架不允许用 `stdbuf` 掩盖缓冲问题，`check_iems_stdout_line_buffered.py` 会拦。
- **构建不改写已跟踪文件。** `cmake/WebBuild.cmake` 用 `npm ci`，干净工作树构建后 `git status` 应为空。
- **控制写必须带解析出的从站地址。** 地址来自 `poll_tasks`/`inventory`，写死会打在共享 RS485 总线上的错误表计。`check_iems_control_slave.py` 会拦。
- **运行时 License 尚未实现验签。** `infra/crypto/src/license_engine.c` 仅在 `EDGEC_LICENSE_KEY` 为空时按 BASIC 放行；任何非空 key 因验签未接线被拒绝，IEMS 在 `targets/iems/app/assembly.c` 打印 FATAL 并中止启动。Tier（Basic/Professional/Enterprise）目前没有生产调用者，不应作为付费能力宣称。

## Roadmap

以下为未落地项，不构成已交付能力宣称：

- **等硬件**：DCU 7 项 `HW_GATED` 真机/HIL 消项与端到端 698.45 真机验收证据；DLMS 等级 3 真机对账（真实表计读回 `scaler_unit`）。
- **等双生态解冻**：hx 固件点表导出后端（定点 + `scale_exp`、禁用 `double`）；modular-001 MCU 侧接入 module-registry 与跨生态联合 BOM；双端可复现构建与互通验证。本仓当前没有 module-registry 账本/联合 BOM，CI 未跑 `hx cbb resolve`，外部 registry 的 CBB 登记状态需在外部仓核验。
- **持续推进**：DLMS 字典剩余条目原文核验；iems waiver（CI coverage 口径 4,524 KiB，超 4,096 KiB 预算）清零，期限 2027-03-31；目录治理与 SoC 预认证证据（当前为草案/清单，未对外发布）。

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
