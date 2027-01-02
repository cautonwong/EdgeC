# Orange Pi 5 Plus（RK3588 / arm64）上板准备（Batch L / #650）

> **状态：只备不跑 / 待实机执行 / 未实测。**
> 本目录只包含上板脚本、步骤文档与报告模板；**本批没有在 Orange Pi 5 Plus
> 或任何 arm64 真机上运行过任何命令**。仓库现有 arm64 证据仅为交叉编译与
> 打包（`.github/workflows/ci.yml:218` 的 `arm64` 矩阵 `run_tests: false`），
> 不能写成「已在真机验证」。执行完毕后请把实测报告放到
> `docs/evidence/<ID>/summary.md`（或板卡认证目录 `catalog/soc/evidence/<board>/`），
> 本目录文件本身不是通过证据。

## 1. 选址理由

放在 `deploy/orangepi5plus/`，不放进 `docs/evidence/`：

- 本批产物是**部署/上板执行资产**（脚本、清单、步骤、模板），不是实测证据。
  `docs/evidence/<ID>/summary.md` 是**实测后**的结论与原始日志索引（例如
  `docs/evidence/APP-POINT-SHM-627/summary.md`），此时放进去会被误读为已有证据。
- 仓库已有 `deploy/systemd/` 放部署单元文件；`deploy/orangepi5plus/` 与它同级，
  符合「部署资产在 `deploy/`」的现有结构。
- 真机实测完成后：
  - 批次报告：`docs/evidence/<ID>/summary.md` + 原始日志（按本目录
    `REPORT-TEMPLATE.md` 填写，证据文件链接到原始输出）。
  - 若申请板卡预认证 tier：按 `catalog/soc/README.md` 与
    `catalog/soc/evidence-template/README.md` 复制到
    `catalog/soc/evidence/<vendor>-orangepi-5-plus/`，并更新
    `catalog/soc/reference-designs.md`（RK3588 当前为 `wip`，没有真机证据
    前不得升 `community`/`supported`）。

## 2. 背景事实（均已在仓库核对）

| 事实 | 出处 |
|---|---|
| arm64 CI 只交叉构建+打包，`run_tests: false` | `.github/workflows/ci.yml:218`；产物名 `EdgeOS-<version>-Linux-aarch64.tar.gz/.deb` 在 `CMakeLists.txt:589-590` 与 `.github/workflows/ci.yml:953-956` 生成；`CPack` 配置见 `CMakeLists.txt:547-602` |
| 包内布局由打包守卫锁定 | `cmake/EdgePackaging.cmake`、`ci/scripts/check_package_contents.py` |
| 包内安装 4 个 systemd 单元（`edge-webd@.service` 明确不随包安装） | `cmake/EdgePackaging.cmake`；单元源文件 `deploy/systemd/edgeos-launcher.service`、`deploy/systemd/edgeos-launcher-helper.service`、`targets/iems/systemd/edge-iems.service`、`targets/dcu/systemd/edge-dcu.service` |
| 二元路径 | `/usr/bin/iems`、`/usr/bin/dcu`、`/usr/bin/appctl`、`/usr/libexec/edgeos/edgeos-launcher`、`/usr/libexec/edgeos/edgeos-launcher-helper`、`/usr/libexec/edgeos/app-host`（`targets/iems/CMakeLists.txt`、`targets/dcu/CMakeLists.txt`、`targets/edgeos-launcher/CMakeLists.txt`、`targets/app-host/CMakeLists.txt`、`tools/appctl/CMakeLists.txt`） |
| 配置路径 | `/etc/edgec/iems.json`、`/etc/edgec/dcu.json`、`/etc/edgec/zlog.conf`、`/etc/edgec/README.md`、`/etc/edgeos/launcher-peers.conf`、`/etc/edgeos/README.md`（`cmake/EdgePackaging.cmake`、`packaging/debian/conffiles`） |
| SBOM 路径与生成器 | `/usr/share/doc/edgec/sbom.spdx.json`、`/usr/share/doc/edgec/sbom.cyclonedx.json`；由 `ci/generate_sbom.py` 生成，`cmake/EdgePackaging.cmake` 安装，`ci/scripts/check_package_contents.py` 校验 JSON 结构 |
| 单元关键语义 | 四个单元均 `Type=notify`、`WatchdogSec=15s`、`TimeoutStopSec=15s`、`Restart=on-failure`、`RestartSec=2s`；产品侧、launcher 与 helper 每 5s 调用 `edge_sd_notify_watchdog()`（`targets/common/product_skeleton/src/edge_product_boot.c`、`targets/edgeos-launcher/main.c`、`targets/edgeos-launcher/helper_main.c`） |
| UDS 路径 | helper `/run/edgeos-helper/helper.sock`（`deploy/systemd/edgeos-launcher-helper.service` 的 `ExecStart`；`RuntimeDirectory=edgeos-helper`、`RuntimeDirectoryMode=0750`、无 `RuntimeDirectoryPreserve`）；launcher `/run/edgeos/launcher.sock`（单元 `ExecStart`，并以 `--helper-socket /run/edgeos-helper/helper.sock` 连接 helper）；iems `/run/edgec/iems.sock`、dcu `/run/edgec/dcu.sock`（`infra/uds_rpc/src/rest_uds_server.c` 默认 `/run/edgec/<product>.sock`）；`RuntimeDirectoryPreserve=yes` 仅用于 `edge-iems`/`edge-dcu` |
| 默认服务账户 | `packaging/sysusers/edgec.conf` 创建 `edge-iems`/`edge-dcu`/`edge-launcher` 用户与 `edgec`/`edge-launcher` 组。两层组关系需区分：unit 层 `edge-iems.service` 为 `SupplementaryGroups=dialout edge-launcher edgec`，`edge-dcu.service` 为 `SupplementaryGroups=dialout edgec`（未声明 `edge-launcher`）；账户层 `edgec.conf` 第 7–11 行 `m edge-iems edgec`、`m edge-dcu edgec`、`m edge-iems edge-launcher`、`m edge-dcu edge-launcher`、`m edge-launcher edgec`，即 `edge-iems`/`edge-dcu` 同时是 `edgec` 与 `edge-launcher` 组成员，`edge-launcher` 以同名组为主组并加入 `edgec`。因此 `edge-dcu` 虽在 unit 未声明 `edge-launcher`，账户层仍是 `edge-launcher` 组成员；上板时以 `id edge-dcu` 实测为准 |
| launcher 公钥不随包发布 | `/etc/edgeos/README.md` 与 `ci/scripts/check_package_contents.py`：`launcher-ed25519.pub` 必须由操作者注入，权限 0644；格式 32 raw 或 64 hex（`targets/edgeos-launcher/eapp_verify.c`） |
| launcher peer 白名单默认空 | `packaging/etc/edgeos/launcher-peers.conf` 仅注释；默认所有 spawn 请求被拒（`targets/edgeos-launcher/main.c`）。需操作者加入 `id -u edge-iems` |
| 三个种子包 | `catalog/seeds/ess-pv-pack/`、`catalog/seeds/taiqu-pack/`、`catalog/seeds/waveform-pq/`；manifest `entry_sha256` 均为 64 个 0 占位，打包时填充 |
| waveform-pq 采样规格 | `fs = 12800 SPS`、`N = 1024`（80 ms 窗）、6 通道 `Va..Ic`；原始波形 `6 × 12800 × 4 B = 307,200 B/s`；JSON `stream_pull` 明确只是控制面小流量接线，不是 76.8k record/s 全速率接入（`catalog/seeds/waveform-pq/README.md`） |
| Profile UNCHECKED | `catalog/seeds/*/profiles/*.yaml` 共 **16** 份（6 个种子包），另有 `targets/iems/mappings/profiles/*.yaml` **3** 份；合计 **19** 份、**123** 个点位、每个点位 7 个占位字段（`unit_id/fc/addr/reg_type/count/scale/unit`，共 **861** 个），全部无真机证据；明细见 `profile-verification.md` |

## 3. wong 需要提前准备

1. **板卡与供电/散热**：Orange Pi 5 Plus（RK3588，arm64）一台；按板卡厂商要求的额定电源
   （不要用供电不足的 USB 口/线，避免欠压降频）；散热片+风扇/主动散热；
   记录板卡批次/序列号、电源规格与散热方案。
2. **系统镜像**：microSD 或 NVMe 上可启动的 aarch64 Linux 发行版（记录发行版、
   版本、内核 `uname -a`、镜像来源与 sha256）；建议先装好 SSH、`tar`、`dpkg`
   （若用 `.deb`）、`python3` 或 `jq`（SBOM JSON 校验）、`gcc`（若在板上编测例；
   也可在开发机交叉编译后拷贝）。
3. **网络**：网线 + 可 SSH 访问的地址；如需看启动早期日志，准备 USB-TTL 串口线（可选）。
4. **arm64 发行包**：来自 CI/Release 的 `EdgeOS-<version>-Linux-aarch64.tar.gz`
   或 `.deb`，以及对应的 sha256 清单（如 `sha256sum EdgeOS-*.tar.gz` 生成的
   `SHA256SUMS`）。**没有 sha256 清单就不得在报告里写「包完整性已验证」。**
5. **签名密钥（在开发机/离线环境生成，不放到板上）**：`edgeos-pack keygen`
   生成 Ed25519 seed 与公钥；把公钥拷贝为板上的
   `/etc/edgeos/launcher-ed25519.pub`（0644）。私钥/seed 只留在开发机。
6. **模拟信号源（波形压测/长稳可选）**：函数发生器、另一块板的 DAC 或录波回放
   文件，见 `waveform-stress.md`；**不接真实 PCS/表计高压侧**。
7. **Profile 实测设备（可选）**：若本批要升格某个 profile，需要对应厂商设备/
   手册/面板读数或上位机同屏证据；没有设备就保持 UNCHECKED，不得凭联想填写。

## 4. 安全红线

- **不接真实 PCS / 光伏逆变器 / 表计的高压侧做本批测试。** 默认只用模拟源
  （Modbus/串口模拟器、假从站、函数发生器低电压输出）。确需接真实设备时，
  由具备资质的人员按现场安规执行，并先停止本批上板流程单独评审。
- **供电与散热先行**：上电前确认电源规格与散热；负载测试前先空载看温度与
  频率；禁止裸板无散热跑 24h/72h 长稳。
- **不直视/不拆壳**：本批不涉及激光或高压直视项；不要带电插拔电源/排线。
- **签名私钥不上板**：板上只放公钥；`edgeos-pack` 的 seed 文件权限 0600，
  留在开发机或离线密钥介质。
- **白名单最小化**：`/etc/edgeos/launcher-peers.conf` 只加实际运行产品的 UID
  （如 `id -u edge-iems`），不要写 0/root 或宽泛范围。
- **不伪造通过**：任何未执行的检查在 `REPORT-TEMPLATE.md` 里保持「未实测」，
  不得预填 PASS；SKIP/阻塞项如实写原因与证据。

## 5. 执行顺序总览

1. **开发机预检（现在可做，x86_64）**
   ```sh
   sh -n deploy/orangepi5plus/verify_package.sh
   deploy/orangepi5plus/verify_package.sh check   # source 模式：静态项 PASS，真机项 SKIP
   # 若手上有 arm64 包：
   deploy/orangepi5plus/verify_package.sh \
     --package EdgeOS-<version>-Linux-aarch64.tar.gz \
     --sha256-file SHA256SUMS check
   ```
2. **上板镜像与基线**：烧录/启动镜像，记录 `uname -a`、`cat /etc/os-release`、
   内核、存储、网线连接；先把散热/温度/频率基线记入报告。
3. **安装发行包**
   - `.deb`：`sudo dpkg -i EdgeOS-<version>-Linux-aarch64.deb`（`postinst` 会在
     systemd 主机上调用 `systemd-sysusers`、`systemd-tmpfiles --create` 与
     `systemctl daemon-reload`，均带防护；来源 `packaging/debian/postinst`）。
   - `.tar.gz`：解压到根目录后手工执行（来源 `packaging/etc/edgec/README.md`）：
     ```sh
     sudo tar -xzf EdgeOS-<version>-Linux-aarch64.tar.gz -C /
     sudo systemd-sysusers /usr/lib/sysusers.d/edgec.conf
     sudo systemd-tmpfiles --create /usr/lib/tmpfiles.d/edgec.conf
     sudo systemctl daemon-reload
     ```
4. **板卡静态检查与启停验证**
   ```sh
   sudo deploy/orangepi5plus/verify_package.sh check
   sudo deploy/orangepi5plus/verify_package.sh start
   sudo deploy/orangepi5plus/verify_package.sh status
   sudo deploy/orangepi5plus/verify_package.sh stop
   ```
   预期：`check` 中架构、ldd、systemd-analyze、SBOM 等为 PASS；作业前未启动时
   运行态检查为 SKIP；`start` 后四个单元 `is-active`、socket 就绪、journal 无
   error 级；`stop` 后进程与 socket 清理干净。**本批未在真机跑过，这里是判据，
   不是结果。**
5. **种子包与 Profile**：按 `soak-and-recovery.md` 准备签名/公钥/白名单/grants，
   按 `profile-verification.md` 逐 profile 核对（无真机设备则保持 UNCHECKED），
   波形按 `waveform-stress.md` 先跑纯核 bench 再评估 JSON 端到端路径。
6. **长稳与重启恢复**：按 `soak-and-recovery.md` 的 30min/24h/72h 分级与三种
   重启场景执行并留原始日志。
7. **填报告**：复制 `REPORT-TEMPLATE.md` 填写（逐项 PASS/FAIL/N/A + 证据），
   原始日志与报告编号归档到 `docs/evidence/<ID>/`；如需板卡 tier，按
   `catalog/soc/` 流程另建 `catalog/soc/evidence/<board>/`。

## 6. 已知阻塞与诚实边界（上板前必读）

1. **三个种子包的输入 tag 名与现成产品静态点表不一致**：
   - `ess-pv-pack` 读 `GRID_KW/PV_KW/DEMAND_KW/SOC_PCT/PCS_ONLINE`；
   - `taiqu-pack` 读 `TAIQU_SUPPLY_WH/...` 9 个点；
   - `waveform-pq` 读 `WAVE_VA..WAVE_IC` 并依赖产品 SQLite 流表。
   现成 `iems` 静态点表是 `VOLTAGE_PHASE_A/CURRENT_PHASE_A/GRID_POWER/...`
   （`targets/iems/app/points/iems_point_model.c`、`targets/iems/app/iems_driver_adapter.c`），
   `dcu` 只有 `product.dcu.*` 与 relay 点（`targets/dcu/app/dcu_app_host_ports.c`）。
   这些种子的 manifest `tags.read` 在板上产品 `point_resolve` 会 `not_found`。
   **本批不改产品逻辑**；所以「装包/启停/纯核 bench/协议点表核对」可以准备，
   但「种子 .eapp 在产品 host 上端到端长稳」目前是**阻塞项**，必须在报告里
   如实记 `BLOCKED/未实测`，不能写成通过。解除阻塞需要产品侧 tag 映射/适配
   或板上可用 fake-host 的单独 ticket。
2. **`catalog/eapp_harness.py` 是 x86_64 CI fake host**：`LOCAL_INCLUDE/LOCAL_LIB`
   写死 `.local/linux-x86_64`（`catalog/eapp_harness.py` 顶部常量），不能直接
   当作板上宿主链路。它是逻辑/协议验证工具，不是真机 host。
3. **`/etc/edgeos/launcher-ed25519.pub` 与 `launcher-peers.conf` 默认不满足
   安装 .eapp 的前提**：公钥不随包发布，peers 默认空；板上需操作者注入并
   重启 `edgeos-launcher.service`。`edge-iems.service` 还需要为产品进程提供
   验签公钥环境（如 systemd drop-in 设置 `EDGEC_PACKAGE_PUBKEY_FILE` 或
   `EDGEC_PACKAGE_KEYRING_FILE`，见 `targets/common/app_platform/src/edge_app_platform_common.c`）。
4. **Profile 全部 UNCHECKED**：16 个种子 profile + 3 个 `targets/iems` profile
   的地址/功能码/类型/缩放/单位都是占位；且 YAML 里没有字节序字段，多寄存器
   默认解码为 ABCD（`components/modbus_codec/include/modbus_codec.h`）。上板
   核对前不得升级状态。
5. **waveform JSON 路径不是全速率**：`catalog/seeds/waveform-pq/README.md`
   明说 `stream_pull`（`limit ≤ 64 record/批`）是控制面小流量接线，不是
   `76.8k record/s` 全速率生产接入；压测判据必须区分纯核层与 JSON 端到端层。
6. **本目录脚本的静态部分已在 x86_64 本机验证**（`sh -n` 与
   `verify_package.sh check` source 模式），但真机项（`uname -m=aarch64`、ldd、
   systemd-analyze、systemd 启停、journal、SBOM 包内文件）在本机全部按设计
   **SKIP**，未经真机验证。

## 7. 本目录文件

| 文件 | 用途 |
|---|---|
| `README.md` | 本文件：定位、前置、顺序、安全红线、阻塞项 |
| `verify_package.sh` | 包检查与 systemd 启停验证脚本（POSIX sh，`check/start/stop/status`） |
| `soak-and-recovery.md` | 三个种子包长稳（30min/24h/72h）与三种重启恢复步骤 |
| `profile-verification.md` | UNCHECKED→VERIFIED 判据、升格/降格流程与全部 profile 清单 |
| `waveform-stress.md` | 12.8kSPS×6ch 纯核层与 JSON 端到端层压测步骤 |
| `REPORT-TEMPLATE.md` | 实测报告模板（预填「未实测」，禁止预填 PASS） |

## 8. 路径核对来源（本批脚本/文档引用）

脚本与文档中的每个包内路径/单元名均已与仓库实际文件核对：

| 脚本/文档引用 | 仓库核对来源 |
|---|---|
| `/usr/bin/iems` | `targets/iems/CMakeLists.txt:211`（`install(TARGETS iems DESTINATION bin)`） |
| `/usr/bin/dcu` | `targets/dcu/CMakeLists.txt:156`（`install_edge_product(dcu)` → `cmake/EdgeInstall.cmake` 的 `install(TARGETS dcu DESTINATION bin)`） |
| `/usr/libexec/edgeos/edgeos-launcher` | `targets/edgeos-launcher/CMakeLists.txt:45-47`（`install(TARGETS edgeos-launcher edgeos-launcher-helper DESTINATION libexec/edgeos)`）；`deploy/systemd/edgeos-launcher.service` 的 `ExecStart` |
| `/usr/libexec/edgeos/edgeos-launcher-helper` | `targets/edgeos-launcher/CMakeLists.txt:45-47`（`install(TARGETS edgeos-launcher edgeos-launcher-helper DESTINATION libexec/edgeos)`）；`deploy/systemd/edgeos-launcher-helper.service` 的 `ExecStart` |
| `/usr/libexec/edgeos/app-host` | `targets/app-host/CMakeLists.txt:16-17`；`targets/iems/app/iems_app_runtime.c:109-111` 默认路径 |
| `/usr/bin/appctl` | `tools/appctl/CMakeLists.txt:3-4`；默认 socket `/run/edgec/iems.sock` 在 `tools/appctl/main.c` |
| `/usr/lib/systemd/system/{edgeos-launcher,edgeos-launcher-helper,edge-iems,edge-dcu}.service`（及 `edge-webd@.service` 不安装） | `cmake/EdgePackaging.cmake` 注释与 `install(FILES ... DESTINATION lib/systemd/system)`；`ci/scripts/check_package_contents.py` 的 `REQUIRED_UNITS`/`FORBIDDEN_UNITS` |
| `/etc/edgec/{iems.json,dcu.json,zlog.conf,README.md}`、`/etc/edgeos/{launcher-peers.conf,README.md}` | `cmake/EdgePackaging.cmake` 的 `DESTINATION ../etc/edgec` 与 `../etc/edgeos`；`packaging/debian/conffiles`；`config/zlog.conf` |
| `/usr/share/doc/edgec/{LICENSE,NOTICE,README.md,sbom.spdx.json,sbom.cyclonedx.json}` | `cmake/EdgePackaging.cmake` 的 `install(FILES ... DESTINATION share/doc/edgec)`；`ci/scripts/check_package_contents.py` 的 `REQUIRED_DOCS`；`ci/generate_sbom.py` |
| `/usr/lib/sysusers.d/edgec.conf`、`/usr/lib/tmpfiles.d/edgec.conf` | `cmake/EdgePackaging.cmake` 的 `DESTINATION lib/sysusers.d` / `lib/tmpfiles.d`；`packaging/sysusers/edgec.conf`、`packaging/tmpfiles/edgec.conf` |
| `/run/edgeos-helper/helper.sock`、`/run/edgeos/launcher.sock`、`/run/edgec/{iems,dcu}.sock`、`/run/edgec` 保留语义、运行账户 | `deploy/systemd/edgeos-launcher-helper.service`、`deploy/systemd/edgeos-launcher.service`、`targets/iems/systemd/edge-iems.service`、`targets/dcu/systemd/edge-dcu.service`；`infra/uds_rpc/src/rest_uds_server.c`（默认 `/run/edgec/<product>.sock`）；`packaging/sysusers/edgec.conf`；`docs/architecture/01-system-context.md` |
| 安装后处理（sysusers/tmpfiles/daemon-reload） | `packaging/debian/postinst`、`packaging/etc/edgec/README.md` |
| 包名/版本与 arm64 CI 证据 | `CMakeLists.txt`（`CPACK_PACKAGE_FILE_NAME`）、`.github/workflows/ci.yml:218` 与 `:953-956` |
| 种子规格与点表 | `catalog/seeds/ess-pv-pack/{README.md,manifest.json}`、`catalog/seeds/taiqu-pack/{README.md,manifest.json}`、`catalog/seeds/waveform-pq/{README.md,manifest.json}`；`catalog/check_catalog.py`、`tools/free/profile_check.py`、`catalog/seeds/*/profiles/*.yaml`、`targets/iems/mappings/profiles/*.yaml` |
| 板卡预认证流程 | `catalog/soc/README.md`、`catalog/soc/tiers.md`、`catalog/soc/certification-checklist.md`、`catalog/soc/reference-designs.md` |
| 流/丢样/重启依据 | `infra/storage/sqlite_adapters/src/app_stream_sqlite.c`、`components/modbus_codec/include/modbus_codec.h`、`targets/iems/app/iems_control_port.c`、`targets/common/product_skeleton/src/edge_product_boot.c`、`infra/platform/src/edge_sd_notify.c` |
