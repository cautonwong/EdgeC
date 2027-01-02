# 02 构建与组合

状态：2026-12-30 复核（基线 `ec7050f6`）。本文描述当前实现。

## 1. 构建目标与产物

根 `CMakeLists.txt` 支持单产品与全产品两种模式：`-DEDGEC_PRODUCT=<p>` 只构建该产品闭包（`products/<p>/product.yaml` 驱动），默认（空）构建全部产品与测试/示例/工具（`CMakeLists.txt:14-24`、`:68-87`、`:477-505`）。单产品 DCU 当前不含 `edgeos-launcher`/`app-host`，只有 `EDGEC_PRODUCT=iems` 才加入这两项（`CMakeLists.txt:486-489`）。

| 目标 | 产物 | 使用者 |
|---|---|---|
| `dcu` | `build/products/dcu/bin/dcu` | DCU |
| `iems` | `build/products/iems/bin/iems` | IEMS |
| `iems-cli` | `build/products/iems/bin/iems-cli` | IEMS 与 MCP CLI |
| `app-host` | `libexec/edgeos/app-host` | IEMS（单产品）/ 全部（全产品构建）应用 |
| `edgeos-launcher` | `libexec/edgeos/edgeos-launcher` | IEMS（单产品）/ 全部（全产品构建）应用（非 root 监督面） |
| `edgeos-launcher-helper` | `libexec/edgeos/edgeos-launcher-helper` | 仅 `edgeos-launcher` 通过固定 UDS 协议调用（root 极小特权面） |
| `appctl`、`edgeos-pack`、`edgeos-backup` | `bin/` | 运维 |
| `web_ui_dcu`、`web_ui_iems` | `products/<p>/www` | Web UI |

### 库分层

`foundation/` 产生六个库：

| 库 | 内容 | 外部依赖 |
|---|---|---|
| `edge_foundation` | 值类型、端口类型、TLV、线程端口、安全清零等纯基础实现 | 无 |
| `edge_log` | 纯 C11 日志 sink 端口（实现由适配器绑定） | 无；zlog sink 在 `infra/platform/src/edge_log_zlog.c` |
| `edge_math` | 矩阵、DSP、控制算法 | GSL，可选 |
| `edge_netbuf` | `net_buf` 缓冲池 | 无 |
| `edge_crypto` | 消费者定义的 crypto ops 注册表 | 无后端 |
| `edge_codec` | 纯字节协议编解码器 | 无 |

`foundation/CMakeLists.txt:1` 声称 foundation 只用标准库，但历史注册型全局存在 3 个（`edge_log`/`edge_thread_port`/`hal_crypto` 的注册 sink，见 `ci/baseline/global_state_allowlist.tsv`）；D-08 的日志一半已由 W1-01（Decision A3）关闭：`edge_log` 只保留纯 C11 sink 端口，zlog 实现移到 `infra/platform/src/edge_log_zlog.c`，由 dcu/iems 组合根绑定。组合根 `calloc` DataHub 的一半仍见 00 债务登记 D-08。

当前六层目录是：`targets/` 产品组合根与装配，`components/` 通用技术组件，`domain/` 领域核心，`infra/` 基础设施实现与适配，`foundation/` 纯基础库，`products/` 声明式产品清单（`ENDSTATE.md` §2）。DCU/IEMS 共享闭包由各自 `products/<p>/product.yaml` 声明；`targets/common/assembly/` 提供共享组合根辅助（`edge_bootstrap` 组件元数据在 `targets/common/assembly/component.meta`）。

产品还各自链接一份 per-product 静态库：`dcu_app_lib`（`targets/dcu/CMakeLists.txt:6`）、`iems_app_lib`、`iems_vendor`、`iems_points`（`targets/iems/CMakeLists.txt:6`、`:15`、`:20`）。

### 组件清单

当前机器事实是 `components/**/component.meta`、`infra/**/component.meta` 与 `targets/common/assembly/component.meta` 共 **34** 个 component.meta（2026-12-30 实测；排除 `tests/guards/fixtures` 下 2 个夹具）。当前全部是 `incubating`，样本里的 `backup_owner` 为 `unassigned`（`components/edge_core/component.meta`）。RAM 预算是声明值，由 `check_component_budgets.py` 对构建产物核对。

| 组件 | 子域 | 成熟度 | 必需端口 | RAM 预算（字节） |
|---|---|---|---|---|
| `acq` | supporting | incubating | - | 4096 |
| `control` | supporting | incubating | - | 4096 |
| `core` | supporting | incubating | - | 53248 |
| `crypto` | supporting | incubating | - | 45056 |
| `datahub_bridges` | supporting | incubating | - | 6144 |
| `dlms_cosem_codec` | supporting | incubating | net_buf,hal_crypto | 4096 |
| `dlt698_codec` | supporting | incubating | net_buf | 4096 |
| `edge_api` | supporting | incubating | - | 2048 |
| `edge_app_host` | supporting | incubating | app_host_ports | 10240 |
| `edge_bootstrap` | supporting | incubating | - | 3072 |
| `edge_core` | core | incubating | - | 94208 |
| `edge_io` | supporting | incubating | - | 45056 |
| `edge_mcp` | supporting | incubating | tool | 1024 |
| `edge_mgmt` | supporting | incubating | app_repo | 1302528 |
| `edge_north` | supporting | incubating | nb_source,snf_store | 14336 |
| `edge_ports` | supporting | incubating | - | 10240 |
| `edge_runtime` | core | incubating | - | 1024 |
| `edge_session` | supporting | incubating | - | 1024 |
| `event` | supporting | incubating | - | 4096 |
| `iec104_transport` | supporting | incubating | - | 4096 |
| `io_drivers` | supporting | incubating | - | 221184 |
| `mcp_industry` | supporting | incubating | - | 1024 |
| `modbus_codec` | supporting | incubating | net_buf | 4096 |
| `mqtt_transport` | supporting | incubating | - | 10240 |
| `ota_state_machine` | supporting | incubating | ota_state_store | 512 |
| `paramset` | supporting | incubating | - | 4096 |
| `platform` | supporting | incubating | - | 20480 |
| `point_store` | core | incubating | - | 4096 |
| `rt_coprocessor` | supporting | incubating | - | 4096 |
| `sqlite_adapters` | supporting | incubating | - | 62464 |
| `stream_ring` | core | incubating | stream_bus | 1740800 |
| `time` | supporting | incubating | - | 4096 |
| `uds_rpc` | supporting | incubating | - | 24576 |
| `wal_ring_store` | supporting | incubating | wal_block | 512 |

生成命令（排除夹具目录）：

```bash
for f in $(find components infra targets -name component.meta \
           -not -path '*/tests/*' | sort); do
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

两个产品的装配方式不同。

### DCU

`targets/dcu/app/main.c` 先创建节点，再在 `main` 里补齐总线、执行器与 API：

1. 创建节点 `_create_dcu_node`（`targets/dcu/app/main.c:122`），进入 `dcu_node_create_in`（`targets/dcu/app/dcu_node.c:324`）。
2. `dcu_node_create_in` 内部创建 DataHub、SQLite、事件对象、轮询器、698 路由（`targets/dcu/app/dcu_node.c:324`）。
3. `main` 继续注入驱动表、总线源、仲裁器、驱动运行时、总线编排器、IO 池与 `edge_api`（`targets/dcu/app/main.c:142-176`）。
4. 启动 `dcu_node`、心跳与自退出定时器，再运行总线与 `edge_service`（`targets/dcu/app/main.c:199-211`）。

### IEMS

IEMS 把装配放进 `iems_app_assemble`（`targets/iems/app/main.c:90`，`targets/iems/app/iems_app.c:390`）。`iems_node_create_in` 创建节点与 DataHub（`targets/iems/app/iems_node.c:51`、`:78-97`），随后组装 WAL、快照、仲裁器、驱动运行时、编排器、SQLite、轮询、流引擎、北向、应用管理与 REST（`targets/iems/app/iems_app.c:448-587`）。启动由 `targets/iems/app/iems_app_lifecycle.c:82` 负责。

共享组合根在 `targets/common/assembly/src/edge_composition_root.c:108-229`。它注册 DataHub 后端、DMA 池、防腐层与端口适配器。DCU、IEMS 都经过它，但各自又补了一层装配。

## 3. 配置

构建配置来自 Kconfig。根 `CMakeLists.txt:95-103` 在未指定 `CONF_FILE` 时按 `EDGEC_PRODUCT` 选择 `targets/<p>/prj.conf`（`ftu`/`dtu` 用 `targets/dist_terminal/prj.conf`），全产品默认构建仍固定使用 `targets/iems/prj.conf`。各产品目录下有自己的 `prj.conf`。

运行配置来自环境变量。IEMS 读取 `EDGE_DB_PATH`、`EDGE_SHM_NAME`、`EDGE_WAL_PATH`、`EDGE_SNAP_PATH`、`MQTT_BROKER`、`EDGE_REST_PORT`、`IEMS_NORTH_SOCK`、`IEMS_UI_SOCK`、`EDGE_CONFIG_DIR`、`IEMS_IEC104_PORT`、`EDGEC_LAUNCHER` 与 `EDGEC_APPS_ROOT`（`targets/iems/app/main.c:54-87`）。DCU 读取 `EDGE_DB_PATH` 或 `EDGEC_DATA_DIR`，并可打开孪生数据源（`targets/dcu/app/main.c:88-116`）。

`targets/iems/app/main.c:32-33` 丢弃 `argc` 与 `argv`，但 Docker 入口仍传 `--config`（`docker/Dockerfile.prod:72`）。这是当前不一致，见 D-09。

## 4. 构建、运行与部署

干净构建：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

脚本 `./build.sh` 使用 Debug 与 `-DENABLE_WEB_BUILD=ON`（`build.sh:50`）；真实选项是 `ENABLE_WEB_BUILD`，默认即 ON，脚本还运行部分架构门禁（D-02 已修复旧 `-DENABLE_UI=ON` 问题）。

打包用 CPack，产物是 TGZ 与 DEB（`CMakeLists.txt:544-602`，prefix `/usr`）。`cmake/EdgePackaging.cmake` 将 4 个 systemd 单元（`edge-iems.service`、`edge-dcu.service`、`edgeos-launcher.service`、`edgeos-launcher-helper.service`；`edge-webd@.service` 因 CMake 不构建/安装 `edge-webd` 二进制而明确不随包安装）、sysusers/tmpfiles、默认 `/etc/edgec` 与 `/etc/edgeos` 配置、LICENSE/NOTICE/README、SPDX/CycloneDX SBOM 装入 staging，并由 `cmake/install_runtime_deps.py` 按已安装 ELF 的 DT_NEEDED 把 `.local/<platform>/lib` 私有共享库连同 SONAME 符号链打进 `/usr/lib`（缺私有库即失败）；DEB 控制文件在 `packaging/debian/`（`conffiles`、`postinst`、`postrm`）。CI 在 `x86_64_release` 与 `arm64` 的 full 发布矩阵打包后运行 `python3 ci/scripts/check_package_contents.py --root . --build build` 校验运行库、单元、配置、许可证与 SBOM，并断言 `edge-webd@.service` 不在包内；该守卫的 `--selftest` 由 `run_guard_selftest.py` 执行。产品安装规则仍不统一：只有 DCU 调用 `install_edge_product`（`targets/dcu/CMakeLists.txt:156`）；IEMS 直接安装二进制（`targets/iems/CMakeLists.txt:211`、`:238`），D-03 仍开放。

运行时部署由 systemd 单元覆盖：`deploy/systemd/edgeos-launcher.service`、`deploy/systemd/edgeos-launcher-helper.service`、`deploy/systemd/edge-webd@.service`、`targets/dcu/systemd/edge-dcu.service`、`targets/iems/systemd/edge-iems.service`；CPack 包安装四个单元（`edge-iems`、`edge-dcu`、`edgeos-launcher`、`edgeos-launcher-helper`），`edge-webd@.service` 仅保留在 `deploy/systemd/` 供 Go/Web 部署使用。已知部署缺口（DCU 单元缺 `edge-launcher` 组/`After`、单产品 DCU 构建缺 launcher/app-host、IEMS apps 目录属主、`edge-webd@` socket 默认名不一致）见 `docs/architecture/01-system-context.md` 的“已知部署缺口”。Docker 交付仍存在（`docker/Dockerfile.prod:71-72`），并已随包复制 SBOM、LICENSE/NOTICE 与 open62541 许可文件。

## 5. 组合规则

`check_composition_root.py` 限定只有组合根可以同时认识组件与 infra。`check_composition_root_budget.py` 对组合根增长做只减不增的预算。`check_component_boundary.py` 阻止组件直接引用 `components/edge_core/include/datahub.h`。

这些规则的方向正确。当前主要缺口是组合根职责过重：

- 共享组合根自己 `calloc` DataHub（`targets/common/assembly/src/edge_composition_root.c:113`），同时声称运行时零分配（`:221`）。
- 产品各自复制链接列表（`targets/iems/CMakeLists.txt:149-166`）。
- DCU 在 `main` 里重复 IEMS 在 assembler 里做的编排器与 API 装配。

`python3 ci/scripts/component_scorecard.py --root .` 当前（2026-12-30）给出 `composition_root_lines=2903`、`getenv_calls=2`、`shared_module_links=0`。这些数字是组合收敛阶段的基线，验收时应下降。

## 6. 已知问题

| 问题 | 证据 | 影响 |
|---|---|---|
| 全产品默认构建复用 IEMS 配置 | `CMakeLists.txt:95-103` | 未指定 `EDGEC_PRODUCT` 时所有产品共享 IEMS prj.conf；单产品已按产品选择 |
| 单产品 DCU 构建缺应用平台辅助进程 | `CMakeLists.txt:486-489` | `edgeos-launcher`/`app-host` 只在 `EDGEC_PRODUCT=iems` 时加入；DCU 单产品无法拉起应用 |
| 默认全产品构建仍要求 cmocka | `CMakeLists.txt:491-503` | 测试框架只在默认全产品/测试分支要求；单产品不要求 |
| 安装规则不一致 | `targets/dcu/CMakeLists.txt:130`、`targets/iems/CMakeLists.txt:167` | 打包产物不一致 |
| 设备路径硬编码 | `targets/dcu/app/main.c:96`、`targets/iems/app/iems_app_runtime.c:160`、`:171-174` | 部署不可移植 |
| 可选第三方依赖按使用方查找 | `CMakeLists.txt:51-58` | 顶层仍强制 libuv/cJSON/SQLite3/zlog/OpenSSL；Paho/CURL/QuickJS/iwasm 由使用方模块查找 |
| 仓库卫生与构建副作用 | `.local` 当前约 41 MB、576 个受跟踪文件（2026-12-30 实测） | 供应链不可完全审计，见 D-58 |
| 历史提交签名私钥（旧稿） | `keys/edgec_signing_private.pem` 已删除（不存在）；`git ls-files keys` 现仅 `edgec_signing_public.pem`；`build.sh:21-27` 仍可生成密钥对 | 历史风险与轮换决策见 D-49；工作树不再含私钥 |

## 7. 验证命令

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
python3 ci/scripts/check_build_freshness.py --root . --build build
python3 ci/scripts/check_package_contents.py --root . --build build   # 需先生成 TGZ/DEB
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
