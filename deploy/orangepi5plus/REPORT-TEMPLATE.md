# Orange Pi 5 Plus（RK3588 / arm64）上板验收报告模板

> **模板使用纪律：**
> - 本模板是**空模板**；所有结果列预填「未实测（待实机）」，
>   **严禁预填 PASS**，也不得把模板复制后不实测直接提交。
> - 状态/结果只允许：`PASS`、`FAIL`、`N/A`、`BLOCKED`、`未实测（待实机）`。
>   `SKIP` 不属于通过；阻塞项写 `BLOCKED` 并给原因与证据。
> - 每条结果必须给证据文件/命令/日志行；没有证据的条目不写 PASS。
> - 填写完成后：报告归档 `docs/evidence/<ID>/summary.md`（原始日志同目录），
>   并在 profile 升格时引用报告编号；板卡 tier 认证另按
>   `catalog/soc/certification-checklist.md` 建
>   `catalog/soc/evidence/<board>/`。
> - 报告编号建议：`OPI5-<YYYYMMDD>-<seq>`；一人实测、另一人复核签字。

## 1. 环境与版本

| 项 | 值（实测填写；未填写前保持「未实测」） |
|---|---|
| 报告编号 | 未实测 |
| 板卡（厂商/型号/批次/序列号） | 未实测 |
| SoC | RK3588（待用 `cat /proc/device-tree/model` 等确认） |
| 镜像（发行版/版本/来源/sha256） | 未实测 |
| 内核（`uname -a`） | 未实测 |
| EdgeC commit / 分支 | `feat/batch-l-orangepi-prep` / `40243f72`（基线 main 40243f72；实测时重记） |
| 发行包名 | 未实测（`EdgeOS-<version>-Linux-aarch64.tar.gz` 或 `.deb`） |
| 发行包 sha256 / 校验清单 | 未实测 |
| 安装方式（deb / tar 手工） | 未实测 |
| 环境温度 / 散热方案 | 未实测 |
| 电源规格（按板卡厂商要求） | 未实测 |
| 测试开始/结束 UTC | 未实测 |
| 执行人（姓名/GitHub ID） | 未实测 |
| 复核人（姓名/GitHub ID） | 未实测 |

## 2. 逐项结果表

### 2.1 包与服务（`verify_package.sh` 与安装）

| # | 判据 | 结果 | 证据（命令输出/日志行/文件） |
|---|---|---|---|
| P1 | `uname -m` = `aarch64` | 未实测（待实机） | |
| P2 | 包 sha256 与清单一致 | 未实测（待实机） | |
| P3 | 包必需文件齐全（iems/dcu/launcher/launcher-helper/app-host/appctl、LICENSE/NOTICE/README、sysusers/tmpfiles） | 未实测（待实机） | |
| P4 | 6 个 ELF `ldd` 无 `not found` | 未实测（待实机） | |
| P5 | 4 个单元文件存在；`edge-webd@.service` 未随包；`systemd-analyze verify --man=no` 通过 | 未实测（待实机） | |
| P6 | 6 个默认配置存在、mode 0644、root:root；iems/dcu JSON 可解析；zlog/README/peers 合法 | 未实测（待实机） | |
| P7 | 两个 SBOM（spdx/cyclonedx）存在且 JSON 可解析 | 未实测（待实机） | |
| P8 | `edgeos-launcher-helper`/`edgeos-launcher`/`edge-iems`/`edge-dcu` `enable + start` 后均 `is-active` 且 MainPID>0（helper 先于 launcher） | 未实测（待实机） | |
| P9 | 启动后 `/run/edgeos-helper/helper.sock`、`/run/edgeos/launcher.sock`、`/run/edgec/iems.sock`、`/run/edgec/dcu.sock` 存在 | 未实测（待实机） | |
| P10 | 启动后 journal 无 error 级、无 `Failed with result`/watchdog timeout/core dumped | 未实测（待实机） | |
| P11 | `stop` 后四单元 inactive、无 iems/dcu/edgeos-launcher/edgeos-launcher-helper/app-host 进程、四 socket 清理 | 未实测（待实机） | |
| P12 | 操作者密钥 `/etc/edgeos/launcher-ed25519.pub` 存在且 0644；`launcher-peers.conf` 含 `edge-iems` UID（若测 .eapp） | 未实测（待实机） | |

### 2.2 种子包装载与长稳（三包）

| # | 包 | 判据 | 结果 | 证据 |
|---|---|---|---|---|
| S1 | ess-pv-pack | 构建/签名/install/grants/start 全流程成功（或如实记 BLOCKED 及 `point_resolve` 失败日志） | 未实测（待实机） | |
| S2 | ess-pv-pack | 冒烟 30min：零崩溃/watchdog、RSS/fd 不增长、发布点/日志符合 README | 未实测（待实机） | |
| S3 | ess-pv-pack | 标准 24h：§3 全判据 | 未实测（待实机） | |
| S4 | ess-pv-pack | 长稳 72h：§3 全判据 | 未实测（待实机） | |
| S5 | taiqu-pack | 构建/签名/install/grants/start 全流程成功（或如实记 BLOCKED） | 未实测（待实机） | |
| S6 | taiqu-pack | 冒烟 30min | 未实测（待实机） | |
| S7 | taiqu-pack | 标准 24h | 未实测（待实机） | |
| S8 | taiqu-pack | 长稳 72h | 未实测（待实机） | |
| S9 | waveform-pq | 构建/签名/install/grants/start（或如实记 BLOCKED） | 未实测（待实机） | |
| S10 | waveform-pq | 冒烟 30min | 未实测（待实机） | |
| S11 | waveform-pq | 标准 24h | 未实测（待实机） | |
| S12 | waveform-pq | 长稳 72h | 未实测（待实机） | |

### 2.3 重启恢复三场景

| # | 场景 | 判据 | 结果 | 证据 |
|---|---|---|---|---|
| R1 | `systemctl restart edge-iems.service`（或 DCU 同测） | 停止 ≤15s、≤30s 恢复 active（记录实测秒数）、MainPID 变化、NRestarts 不异常增长、socket/应用状态/grants/配置一致 | 未实测（待实机） | |
| R2 | 整机 `reboot` | 可登录后 ≤60s 四单元 active（记录实测）、enabled 保持、配置/grants/表计数/流游标一致 | 未实测（待实机） | |
| R3 | `kill -9` 产品宿主进程 | ≤10s 新 MainPID active、NRestarts 增加、socket 重建、状态一致、journal 有退出原因 | 未实测（待实机） | |
| R4 | `kill -9` app-host 进程（若应用可运行） | ≤5s 新 app-host PID、其它应用不受影响、应用重新出日志/点位 | 未实测（待实机） | |

### 2.4 Profile 升格核对（逐 profile；无真机设备则保持 UNCHECKED）

| # | Profile 路径 | 点位数 | 手册/页码核对 | 只读同屏误差 | 异常响应 | 30min 连续轮询 | 结论（升格/保持 UNCHECKED） | 证据 |
|---|---|---|---:|---|---|---|---|---|
| F1 | （逐份填写，清单见 `profile-verification.md` §2） | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | |

### 2.5 waveform 压测

| # | 层 | 判据 | 结果 | 证据 |
|---|---|---|---|---|
| W1 | 纯核编译 | `-O2`/`-O0` `-Werror` 通过，`waveform-pq test PASS` | 未实测（待实机） | |
| W2 | 纯核单窗耗时 | `us/window < 40000`（记录硬 ceiling 80000 余量 `margin_us`） | 未实测（待实机） | |
| W3 | 纯核吞吐 | `frames/s > 12800`（推荐 `> 25600`），`records/s > 76800` | 未实测（待实机） | |
| W4 | 状态大小 | `sizeof(wpq_state_t) <= 131072`，记录实测字节 | 未实测（待实机） | |
| W5 | 端到端 JSON | 实时供流 `frames/s >= 12800`、0 缺口、无 backlog、窗计数匹配；当前产品侧阻塞则记 BLOCKED | 未实测（待实机） | |
| W6 | 丢样/窗计数 | `window invalid`=0、发布窗数=期望、`dropped_outputs`=0；记录精确 drop 日志缺失限制 | 未实测（待实机） | |
| W7 | 温度/降频 | 记录 thermal/cpufreq/冷却设备；bench 在未降频窗口完成 | 未实测（待实机） | |
| W8 | 信号源 | 三选一记录型号/设置/能验证与不能验证范围/安全措施 | 未实测（待实机） | |

## 3. 长稳曲线数据附表

每 60s 采样（采集脚本见 `soak-and-recovery.md` §3.1）。CSV 原始文件路径：
未实测。汇总表（示例列；填写时每行一个采样或每 10 分钟聚合）：

| UTC | unit | MainPID | RSS (KB) | CPU jiffies | fd 数 | NRestarts | active | 最高温 (m°C) | cpu0 (kHz) | cpu4 (kHz) |
|---|---|---|---|---:|---:|---:|---:|---|---:|---:|
| 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 | 未实测 |

内存/fd 无单调增长复算（按 `soak-and-recovery.md` §4.3/4.4，6 段中位数）：
未实测。

## 4. 问题清单与处置

| # | 严重度 | 现象/判据失败 | 证据 | 处置/负责人 | 状态 |
|---|---|---|---|---|---|
| 1 | 未评估 | 未实测 | | | 未实测 |

已知待核对阻塞（实测时逐条确认，不要默认已解决）：

- 种子 `.eapp` 输入 tag 名与现成产品静态点表不一致（`GRID_KW`/`TAIQU_*`/
  `WAVE_*` 无同名点）→ 产品侧 `point_resolve` 预期 `not_found`。
- `catalog/eapp_harness.py` 是 x86_64 fake host，不能当板上产品宿主。
- `/etc/edgeos/launcher-ed25519.pub` 非随包文件，需操作者注入；
  `launcher-peers.conf` 默认空。
- 19 份 profile 仍为 UNCHECKED；`byte_order` 目前无 YAML 字段。
- JSON `stream_pull` 路径非全速率生产接入。

## 5. 结论与升格建议

- 上板结论：未实测（待实机）。
- 服务/包验收结论：未实测（待实机）。
- 种子长稳结论：未实测（待实机）。
- Profile 升格建议：未实测（无实测人/复核人签字与报告编号前不得升格）。
- waveform 结论：未实测（待实机）；区分纯核层与 JSON 端到端层，不得混写。
- 是否建议更新 `catalog/soc/reference-designs.md` tier：未实测（无证据前保持 `wip`）。

## 6. 执行人与签字

| 角色 | 姓名 / GitHub ID | 日期 | 签字/确认 |
|---|---|---|---|
| 执行人（实测并对原始日志负责） | 未实测 | 未实测 | 未实测 |
| 复核人（核对手册页码/原始帧/日志与判据） | 未实测 | 未实测 | 未实测 |

报告编号：未实测（填写后与 `docs/evidence/<ID>/summary.md` 一致）
