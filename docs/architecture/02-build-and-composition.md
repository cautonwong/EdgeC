# 02 构建与组合

状态：2026-11-30，基线 `main@ef387aa1`。本文描述当前实现。

## 1. 构建目标与产物

根 `CMakeLists.txt` 无条件加入全部产品（`CMakeLists.txt:271-273`），一次构建产生全部目标。辅助可执行文件在 `:274-277`。

| 目标 | 产物 | 使用者 |
|---|---|---|
| `dcu` | `build/products/dcu/bin/dcu` | DCU |
| `iems` | `build/products/iems/bin/iems` | IEMS |
| `iems-cli` | `build/products/iems/bin/iems-cli` | IEMS 与 MCP CLI |
| `smart_box` | `build/products/smart_box/bin/smart_box` | SmartBox |
| `app-host` | `libexec/edgeos/app-host` | IEMS 应用 |
| `edgeos-launcher` | `libexec/edgeos/edgeos-launcher` | IEMS 应用 |
| `edge-mcp-server` | `bin/edge-mcp-server` | 独立 MCP 守护进程 |
| `nexus_lab` | `bin/nexus_lab` | 算法演示 |
| `appctl`、`edgeos-pack`、`edgeos-backup` | `bin/` | 运维 |
| `web_ui_dcu`、`web_ui_iems`、`web_ui_smart_box` | `products/<p>/www` | Web UI |

### 库分层

`foundation/` 产生六个库：

| 库 | 内容 | 外部依赖 |
|---|---|---|
| `edge_foundation` | 值类型、端口类型、TLV、契约注册表、线程端口 | 无 |
| `edge_log` | zlog 日志实现 | zlog（`foundation/CMakeLists.txt:17-21`） |
| `edge_math` | 矩阵、DSP、控制算法 | GSL，可选 |
| `edge_netbuf` | `net_buf` 缓冲池 | libuv（`foundation/CMakeLists.txt:65-69`） |
| `edge_crypto` | 消费者定义的 crypto ops 注册表 | 无后端 |
| `edge_codec` | 纯字节协议编解码器 | 无 |

`foundation/CMakeLists.txt:1` 声称 foundation 只用标准库。`edge_log` 与 `edge_netbuf` 已违反这条声明，见 00 债务登记 D-08。

`modules/` 是组件与 infra，`adapters/` 是端口实现，`cmd/` 是产品组合根。三个产品共同链接 `edge_core`、`edge_io`、`edge_north`、`edge_stream`、`edge_ai`、`edge_battery`、`edge_health`、`edge_power`、`edge_runtime`、`edge_io_drivers`、`edge_linux_platform`。`edge_bootstrap` 再链接九个运行时模块，形成第二个聚合器（`modules/edge_bootstrap/CMakeLists.txt:22-33`）。

产品还各自链接一份 per-product 静态库：`dcu_app_lib`（`cmd/dcu/CMakeLists.txt:6`）、`iems_app_lib`、`iems_vendor`、`iems_points`（`cmd/iems/CMakeLists.txt:6`、`:15`、`:20`）、`smartbox_app_lib`（`cmd/smart_box/CMakeLists.txt:3`）。

### 组件清单

`modules/*` 与 `adapters/*` 共 27 个组件，每个有 `component.meta`。当前全部是 `incubating`，样本里的 `backup_owner` 为 `unassigned`（`modules/edge_core/component.meta`）。RAM 预算是声明值，由 `check_component_budgets.py` 对构建产物核对。

| 组件 | 子域 | 成熟度 | 必需端口 | RAM 预算（字节） |
|---|---|---|---|---|
| `datahub_bridges` | supporting | incubating | - | 6144 |
| `edge_ports` | supporting | incubating | - | 10240 |
| `io_drivers` | supporting | incubating | - | 221184 |
| `linux_platform` | supporting | incubating | - | 15360 |
| `mcp_industry` | supporting | incubating | - | 1024 |
| `mqtt_transport` | supporting | incubating | - | 10240 |
| `rest_api` | supporting | incubating | - | 24576 |
| `sqlite_adapters` | supporting | incubating | - | 62464 |
| `stream_algo` | supporting | incubating | - | 1024 |
| `edge_ai` | core | incubating | - | 1024 |
| `edge_api` | supporting | incubating | - | 2048 |
| `edge_app_host` | supporting | incubating | app_host_ports | 1024 |
| `edge_battery` | core | incubating | - | 1024 |
| `edge_bootstrap` | supporting | incubating | - | 3072 |
| `edge_core` | core | incubating | - | 94208 |
| `edge_health` | core | incubating | - | 1024 |
| `edge_infra` | supporting | incubating | - | 53248 |
| `edge_infra_security` | supporting | incubating | - | 45056 |
| `edge_io` | supporting | incubating | - | 45056 |
| `edge_mcp` | supporting | incubating | tool | 1024 |
| `edge_mgmt` | supporting | incubating | app_repo | 1302528 |
| `edge_north` | supporting | incubating | nb_source,snf_store | 14336 |
| `edge_power` | core | incubating | - | 1024 |
| `edge_runtime` | core | incubating | - | 1024 |
| `edge_security_policy` | supporting | incubating | - | 1024 |
| `edge_session` | supporting | incubating | - | 1024 |
| `edge_stream` | core | incubating | stream_bus | 1740800 |

生成命令：

```bash
for f in $(find modules adapters -name component.meta | sort); do
  name=$(grep -m1 '^name=' "$f" | cut -d= -f2-)
  sub=$(grep -m1 '^subdomain=' "$f" | cut -d= -f2-)
  mat=$(grep -m1 '^maturity=' "$f" | cut -d= -f2-)
  ram=$(grep -m1 '^ram_bytes_max=' "$f" | cut -d= -f2-)
  ports=$(grep -m1 '^ports_required=' "$f" | cut -d= -f2-)
  [ -z "$ports" ] && ports='-'
  printf '| `%s` | %s | %s | %s | %s |\n' "$name" "$sub" "$mat" "$ports" "$ram"
done
```

## 2. 组合根

三个产品的装配方式不同。

### DCU

`cmd/dcu/main.c` 先创建节点，再在 `main` 里补齐总线、执行器与 API：

1. 创建节点 `_create_dcu_node`（`cmd/dcu/main.c:122`），进入 `dcu_node_create_in`（`cmd/dcu/dcu_node.c:327`）。
2. `dcu_node_create_in` 内部创建 DataHub、SQLite、事件对象、轮询器、698 路由（`cmd/dcu/dcu_node.c:327-491`）。
3. `main` 继续注入驱动表、总线源、仲裁器、驱动运行时、总线编排器、IO 池与 `edge_api`（`cmd/dcu/main.c:142-176`）。
4. 启动 `dcu_node`、心跳与自退出定时器，再运行总线与 `edge_service`（`cmd/dcu/main.c:199-211`）。

### IEMS

IEMS 把装配放进 `iems_app_assemble`（`cmd/iems/main.c:90`，`cmd/iems/iems_app.c:390`）。`iems_node_create_in` 创建节点与 DataHub（`cmd/iems/iems_node.c:49`、`:78-97`），随后组装 WAL、快照、仲裁器、驱动运行时、编排器、SQLite、轮询、流引擎、北向、应用管理与 REST（`cmd/iems/iems_app.c:446-585`）。启动由 `iems_app_lifecycle.c:82` 负责。

### SmartBox

SmartBox 直接调用共享组合根 `edge_composition_root_create_in`（`cmd/smart_box/main.c:42-43`），再挂北向、硬件 IO、WASM 调度器与外围轮询（`cmd/smart_box/main.c:50-66`）。它没有独立的节点抽象。

共享组合根在 `modules/edge_bootstrap/src/edge_composition_root.c:107-227`。它注册 DataHub 后端、DMA 池、防腐层与端口适配器。DCU、IEMS、SmartBox 都经过它，但各自又补了一层装配。

## 3. 配置

构建配置来自 Kconfig。根 `CMakeLists.txt:54-56` 在未指定 `CONF_FILE` 时固定使用 `cmd/iems/prj.conf`。各产品目录下有自己的 `prj.conf`，但构建系统不会按产品自动选择。

运行配置来自环境变量。IEMS 读取 `EDGE_DB_PATH`、`EDGE_SHM_NAME`、`EDGE_WAL_PATH`、`EDGE_SNAP_PATH`、`MQTT_BROKER`、`EDGE_REST_PORT`、`IEMS_NORTH_SOCK`、`IEMS_UI_SOCK`、`EDGE_CONFIG_DIR`、`IEMS_IEC104_PORT`、`EDGEC_LAUNCHER` 与 `EDGEC_APPS_ROOT`（`cmd/iems/main.c:54-87`）。DCU 读取 `EDGE_DB_PATH` 或 `EDGEC_DATA_DIR`，并可打开孪生数据源（`cmd/dcu/main.c:88-116`）。

`cmd/iems/main.c:32-33` 丢弃 `argc` 与 `argv`，但 Docker 入口仍传 `--config`（`docker/Dockerfile.prod:72`）。这是当前不一致，见 D-09。

## 4. 构建、运行与部署

干净构建：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

脚本 `./build.sh` 使用 Debug，并传入 `-DENABLE_UI=ON`；真实选项是 `ENABLE_WEB_BUILD`，默认就是 ON，所以 Web 构建并没有被脚本关掉（`build.sh:54`、`CMakeLists.txt:16`）。脚本还会编译 `rehab_companion.wasm`，并运行部分架构门禁。

打包用 CPack，产物是 TGZ 与 DEB（`CMakeLists.txt:290-300`）。安装规则不统一：只有 DCU 调用 `install_edge_product`（`cmd/dcu/CMakeLists.txt:133`）；IEMS 直接安装二进制（`cmd/iems/CMakeLists.txt:173`、`:202`）；SmartBox 没有安装规则。

生产部署是 Docker 镜像（`docker/Dockerfile.prod:71-72`）。仓库内没有 systemd 单元。

## 5. 组合规则

`check_composition_root.py` 限定只有组合根可以同时认识组件与 infra。`check_composition_root_budget.py` 对组合根增长做只减不增的预算。`check_component_boundary.py` 阻止组件直接引用 `modules/edge_core/include/datahub.h`。

这些规则的方向正确。当前主要缺口是组合根职责过重：

- 共享组合根自己 `calloc` DataHub（`modules/edge_bootstrap/src/edge_composition_root.c:112`），同时声称运行时零分配（`:221`）。
- 产品各自复制链接列表（`cmd/iems/CMakeLists.txt:152-174`、`cmd/smart_box/CMakeLists.txt:47-67`）。
- DCU 在 `main` 里重复 IEMS 在 assembler 里做的编排器与 API 装配。

`python3 ci/scripts/component_scorecard.py --root .` 当前给出 `composition_root_lines=3681`、`getenv_calls=73`、`shared_module_links=11`。这三个数字是组合收敛阶段的基线，验收时应下降。

## 6. 已知问题

| 问题 | 证据 | 影响 |
|---|---|---|
| 产品配置不可达 | `CMakeLists.txt:54-56` | 所有产品默认使用 IEMS 配置 |
| 不能只构建一个产品 | `CMakeLists.txt:271-273` | 构建时间与二开隔离变差 |
| `build.sh` 选项错误 | `build.sh:54`、`CMakeLists.txt:16` | 守护进程构建仍依赖 npm |
| 生产配置要求 cmocka | `CMakeLists.txt:37` | 生产环境多一个测试依赖 |
| 安装规则不一致 | `cmd/dcu/CMakeLists.txt:133`、`cmd/iems/CMakeLists.txt:173`、`cmd/smart_box/CMakeLists.txt` 末尾 | 打包产物不一致 |
| 设备路径硬编码 | `cmd/dcu/main.c:96`、`cmd/iems/iems_app_runtime.c:160`、`:171-174` | 部署不可移植 |
| 演示程序进入安装 | `cmd/nexus_lab/CMakeLists.txt:16` | 交付面混入演示物 |
| 死目标 | `adapters/stream_algo/CMakeLists.txt`、`modules/edge_security_policy/CMakeLists.txt` | 生产无链接消费者，见 D-07 |
| 强制依赖不可裁剪 | `CMakeLists.txt:29-38`、`:46` | 11 个 `find_package(... REQUIRED)`，其中 10 个第三方库，另有 Python3；最小构建也被 QuickJS、WAMR、CURL、SQLite 等绑死 |
| 仓库卫生与构建副作用 | `.local` 49 MB、1660 个受跟踪文件；`build.sh:35-37` 构建时写 `/data/apps` | 供应链不可审计，构建越权写系统目录，见 D-58 |
| 仓库提交签名私钥 | `keys/edgec_signing_private.pem:1`；`build.sh:21-27` 生成该密钥对 | 发布签名前必须轮换；测试密钥也不应入库，见 D-49 |

## 7. 验证命令

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
python3 ci/scripts/check_build_freshness.py --root . --build build
```

产品冒烟：

```bash
EDGE_DB_PATH=/tmp/edgec-dcu.db build/products/dcu/bin/dcu
EDGE_DB_PATH=/tmp/edgec-iems.db build/products/iems/bin/iems
```

## 8. 相关文档

- 分层与边界：[AGENTS.md](../../AGENTS.md)
- 组件分类：[docs/design/COMPONENT_CLASSIFICATION.md](../design/COMPONENT_CLASSIFICATION.md)
- 组合根规则：`ci/scripts/check_composition_root.py`
- 构建与部署债务：00 债务登记 D-01、D-02、D-09
