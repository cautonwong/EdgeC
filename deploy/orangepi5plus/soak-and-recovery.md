# 长稳与重启恢复步骤（ess-pv-pack / taiqu-pack / waveform-pq）

> **状态：待实机执行 / 未实测。** 本文所有命令与判据均为上板准备；
> 本批没有在 Orange Pi 5 Plus 上执行过。实测结果填 `REPORT-TEMPLATE.md`，
> 原始日志放 `docs/evidence/<ID>/`，不得把本文当通过证据。

## 0. 共同前提：构建、签名、装载、grant

### 0.1 构建与签名（在开发机完成，板卡只收 `.eapp`）

三个种子都是 `execution_profile: native`、`entry_sha256` 为 64 个 0 占位
（`catalog/seeds/*/manifest.json`）。签名 seed 留在开发机，不上板。

```sh
# 1) 在开发机（x86_64 + aarch64-linux-gnu 工具链）交叉编译入口 ELF
#    include/lib 路径来自 catalog/eapp_harness.py 的同一构建形状：
#    sdk/c + seed 目录 + .local/linux-aarch64/{include,lib/libcjson.a}
aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror \
  -I sdk/c -I catalog/seeds/ess-pv-pack -I .local/linux-aarch64/include \
  catalog/seeds/ess-pv-pack/ess_pv_app.c catalog/seeds/ess-pv-pack/ess_pv.c \
  sdk/c/edge_app_sdk.c .local/linux-aarch64/lib/libcjson.a -lm \
  -o /tmp/ess-pv-pack

aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror \
  -I sdk/c -I catalog/seeds/taiqu-pack -I .local/linux-aarch64/include \
  catalog/seeds/taiqu-pack/taiqu_pack_app.c catalog/seeds/taiqu-pack/taiqu_pack.c \
  sdk/c/edge_app_sdk.c .local/linux-aarch64/lib/libcjson.a -lm \
  -o /tmp/taiqu-pack

aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror \
  -I sdk/c -I catalog/seeds/waveform-pq -I .local/linux-aarch64/include \
  catalog/seeds/waveform-pq/waveform_pq_app.c catalog/seeds/waveform-pq/waveform_pq.c \
  sdk/c/edge_app_sdk.c .local/linux-aarch64/lib/libcjson.a -lm \
  -o /tmp/waveform-pq

# 2) 生成签名密钥（只做一次；seed 权限 0600，公钥拷到板上）
#    edgeos-pack 在完整构建里生成：build/tools/edgeos-pack/edgeos-pack
build/tools/edgeos-pack/edgeos-pack keygen --out-dir ~/edgec-eapp-keys
# 产物：~/edgec-eapp-keys/edgec-eapp.seed 与 edgec-eapp.pub（64 hex + 换行）

# 3) 把入口 ELF 的 sha256 写进 manifest 副本，再签名
python3 - <<'PY'
import hashlib, json, pathlib
seed = "ess-pv-pack"   # 换成 taiqu-pack / waveform-pq
elf = pathlib.Path(f"/tmp/{seed}").read_bytes()
manifest = json.loads(pathlib.Path(f"catalog/seeds/{seed}/manifest.json").read_text())
manifest["entry_sha256"] = hashlib.sha256(elf).hexdigest()
pathlib.Path(f"/tmp/{seed}.manifest.json").write_text(json.dumps(manifest, separators=(",", ":")))
PY
build/tools/edgeos-pack/edgeos-pack build \
  --manifest /tmp/ess-pv-pack.manifest.json \
  --wasm /tmp/ess-pv-pack \
  --seed ~/edgec-eapp-keys/edgec-eapp.seed \
  --out /tmp/ess-pv-pack.eapp
```

板上需要（只放公钥，不放 seed）：

```sh
# 1) launcher 与产品用同一把 Ed25519 公钥（64 hex 或 32 raw；README 要求 0644）
sudo install -m 0644 edgec-eapp.pub /etc/edgeos/launcher-ed25519.pub

# 2) 允许 edge-iems 向 launcher 发 spawn 请求（白名单默认空，空则全部拒绝）
uid=$(id -u edge-iems)
grep -qx "$uid" /etc/edgeos/launcher-peers.conf || \
  printf '%s\n' "$uid" | sudo tee -a /etc/edgeos/launcher-peers.conf

# 3) 让产品进程在安装 .eapp 时能用同一把公钥验签
#    依据：targets/common/app_platform/src/edge_app_platform_common.c
#    读取 EDGEC_PACKAGE_PUBKEY_FILE / EDGEC_PACKAGE_PUBKEY / EDGEC_PACKAGE_KEYRING_FILE
sudo mkdir -p /etc/systemd/system/edge-iems.service.d
sudo tee /etc/systemd/system/edge-iems.service.d/edgec-apps.conf >/dev/null <<'EOF'
[Service]
Environment=EDGEC_PACKAGE_PUBKEY_FILE=/etc/edgeos/launcher-ed25519.pub
EOF
sudo systemctl daemon-reload
sudo systemctl restart edgeos-launcher.service edge-iems.service
```

### 0.2 安装、grant、启动

`appctl` 默认 socket 是 `/run/edgec/iems.sock`（`tools/appctl/main.c`）；
`appctl install` 用产品内置 keyring 验签，`--key` 仅为兼容参数，不会把
请求里的公钥当信任根。安装完成时 iems 会自动尝试启动应用
（`targets/iems/app/iems_app_manager_adapter.c` 的
`_iems_lifecycle_install_complete`）；**先授予 grants 再 stop/start**，
否则首 tick 的 `point_resolve`/`point_read` 会因未授权失败。

以 `ess-pv-pack` 为例（另两包替换 app id / scopes）：

```sh
SOCK=/run/edgec/iems.sock
sudo appctl install /tmp/ess-pv-pack.eapp --sock "$SOCK"
sudo appctl grant ess-pv-pack tags.read --scope '["GRID_KW","PV_KW","DEMAND_KW","SOC_PCT","PCS_ONLINE"]' --purpose "batch-l soak" --sock "$SOCK"
sudo appctl grant ess-pv-pack points.publish --scope '["app.ess-pv-pack.pcs_target_kw","app.ess-pv-pack.pv_limit_kw","app.ess-pv-pack.vpp_up_kw","app.ess-pv-pack.vpp_down_kw"]' --purpose "batch-l soak" --sock "$SOCK"
sudo appctl stop ess-pv-pack --sock "$SOCK" || true
sudo appctl start ess-pv-pack --sock "$SOCK"
sudo appctl status ess-pv-pack --sock "$SOCK"
sudo appctl grants --app ess-pv-pack --sock "$SOCK"
```

`taiqu-pack` scopes：

- `tags.read`：`TAIQU_SUPPLY_WH`、`TAIQU_USER_WH`、`TAIQU_IA_MA`、
  `TAIQU_IB_MA`、`TAIQU_IC_MA`、`TAIQU_PV_VOLTAGE_DV`、
  `TAIQU_PV_RATED_W`、`TAIQU_BASE_LOAD_W`、`TAIQU_CHARGE_DEMAND_W`
- `points.publish`：`app.taiqu-pack.loss_rate_permille`、
  `app.taiqu-pack.unbalance_permille`、`app.taiqu-pack.pv_limit_w`、
  `app.taiqu-pack.pv_pf_permille`、`app.taiqu-pack.charge_alloc_w`、
  `app.taiqu-pack.status_code`

`waveform-pq` scopes：

- `tags.read`：`WAVE_VA`、`WAVE_VB`、`WAVE_VC`、`WAVE_IA`、`WAVE_IB`、`WAVE_IC`
- `points.publish`：`app.waveform-pq.thd_v_pct`、`app.waveform-pq.freq_hz`、
  `app.waveform-pq.unbalance_v_pct`、`app.waveform-pq.event_code`
- `stream.read`：布尔能力，当前实现按 capability 行存在判定
  （`app_grant_cache_has_capability`），可用 `--scope '["stream"]'` 标记
- `alarms.emit`：精确匹配 `waveform_pq_event`
  （`authz_check_scope_or_empty`），用 `--scope '["waveform_pq_event"]'`

安装位置与运行期状态：
`/var/edgeos/apps/<app_id>/package.eapp`（launcher 每次 spawn 验签，
`targets/edgeos-launcher/eapp_verify.c`）、注册表/授权/点位在
`/var/lib/edgec/iems.db` 的 `app_registry` / `app_grant` / `app_point`
表（`infra/storage/edge_infra_storage/sqlite_service_maint.c`），
数据目录 `/var/edgeos/data/apps/<app_id>/`，launcher 日志与产品日志进
`journalctl -u edgeos-launcher` / `journalctl -u edge-iems`。

### 0.3 当前阻塞（必须先读）

仓库现状下，**三个种子的输入 tag 名不在现成产品静态点表里**：

| 包 | manifest `tags.read` | 现成 `iems` 静态点表 | 结果 |
|---|---|---|---|
| `ess-pv-pack` | `GRID_KW` 等 5 个 | `VOLTAGE_PHASE_A`、`GRID_POWER`、`BATTERY_SOC` 等（`targets/iems/app/points/iems_point_model.c`、`targets/iems/app/iems_driver_adapter.c`） | 板上 `point_resolve` 预期 `not_found` |
| `taiqu-pack` | `TAIQU_*` 等 9 个 | 无同名点 | 同上 |
| `waveform-pq` | `WAVE_*` 6 个 + SQLite 流表 | 无同名点；`iems` 流是 SnF `telemetry` 表（`infra/storage/sqlite_adapters/src/app_stream_sqlite.c`），DCU 是 `dcu_telemetry_history` | 同上，且流表需有 WAVE 记录 |

`catalog/eapp_harness.py` 是 x86_64 CI fake host（`LOCAL_INCLUDE/LOCAL_LIB`
写死 `.local/linux-x86_64`），不能直接当作板上产品宿主。因此：

- **本批不改产品代码/不新增 tag 映射**；板上实际执行到 `point_resolve`
  失败时，在报告里记 `BLOCKED`（附 journal 证据），不得改判 PASS。
- 种子包的长稳步骤仍按下面写好，等产品侧 tag 映射/适配或板上可用 fake-host
  的独立 ticket 落地后，直接按同一流程执行。
- 可以先独立执行且不依赖上述映射的：`verify_package.sh` 包/服务验证、
  `profile-verification.md` 的协议点表核对（有真实设备时）、
  `waveform-stress.md` 的纯核层 bench。

## 1. 三个种子包各自说明

### 1.1 ess-pv-pack

- 位置：`catalog/seeds/ess-pv-pack/`；manifest id `ess-pv-pack`，entry
  `bin/ess-pv-pack`；核心 `ess_pv.c/.h`，壳层 `ess_pv_app.c`。
- 输入/输出：见 `catalog/seeds/ess-pv-pack/README.md`（5 个输入 tag、4 个发布点；
  每 tick 日志一行含 `ess-pv-pack` 与 `reason=...`）。
- 模拟数据源（无真实 PCS/PV 时）：
  - **可用（逻辑/协议层）**：`catalog/eapp_harness.py::run_ess_pv_pack`
    的固定四 tick 序列，手算期望：`demand_shave`（500/50/480/50/1 →
    50/50/50/150）、`anti_reverse_absorb`（-60/200/0/50/1 → -70/200/0/30）、
    坏质量 `invalid`、离线 `offline`。长稳需要把它扩展为周期性合成序列
    （在产品 tag 映射或板上宿主具备后）。
  - **产品级（映射具备后）**：用低电压 Modbus 假从站/模拟器提供 GRID/PV/
    demand/SOC/PCS_ONLINE 五个点位，由驱动/映射暴露成 manifest 同名 tag；
    不接真实 PCS 功率侧，控制输出只写应用发布点，不闭环到真实设备。
- 状态与重启：决策核携带 `ess_pv_state_t.prev_target_kw`（`ess_pv.h`），
  壳层状态在进程内；重启后从零状态重新爬坡，**不持久化**。核对时记录重启前后
  `pcs_target_kw` 与重启后首个 tick 的 `reason`，不要把爬坡重置误判为丢数据。

### 1.2 taiqu-pack

- 位置：`catalog/seeds/taiqu-pack/`；manifest id `taiqu-pack`；核心
  `taiqu_pack.c/.h`，壳层 `taiqu_pack_app.c`。
- 输入/输出：9 个输入 tag、6 个发布点（`catalog/seeds/taiqu-pack/README.md`）；
  正常 tick 日志含 `reason=ok`，异常 `reason=invalid` 且 `status_code=1`。
- 模拟数据源：
  - **可用（逻辑/协议层）**：`catalog/eapp_harness.py::run_taiqu_pack` 三 tick：
    `loss=80‰, unbalance=200‰, pv_limit=10000W, pf=1000‰, alloc=30000W,
    status=0`；第二 tick `2475dV / base=70000W → pv_limit=5000W, pf=-950‰,
    alloc=20000W`；第三 tick 坏质量 → 仅 `status_code=1`，其余五点 0。
  - **产品级（映射具备后）**：低电压模拟/假从站提供 1 个聚合分户表 + 1 台
    逆变器 + 1 个充电桩/台区量；壳层是演示口径（`taiqu_pack_app.c` 固定
    1 表/1 逆变器/1 充电桩），生产接入需按 README 改数组；本批不触发真实
    逆变器/充电桩控制，指令只走 publish 点位。
- 状态与重启：单窗口求值，无跨 tick 业务状态；重启后下一 tick 重新发布
  六点即可。核对重启前后配置/grants/发布点集合不变。

### 1.3 waveform-pq

- 位置：`catalog/seeds/waveform-pq/`；manifest id `waveform-pq`；核心
  `waveform_pq.c/.h`，壳层 `waveform_pq_app.c`。
- 输入/输出：6 通道 `WAVE_VA..WAVE_IC` 经宿主 JSON `stream_pull` 进入；
  每 1024 帧（80 ms 窗）发布 `thd_v_pct`、`freq_hz`、`unbalance_v_pct`、
  `event_code`；事件完成 `alarm_raise code=waveform_pq_event`。
- 模拟数据源：
  - 纯核：`waveform_pq_test.c` 内置合成信号（THD/频偏/相位/不平衡/事件/
    丢样/方波/全零/NaN/bench），不需要宿主；命令与判据见
    `waveform-stress.md` 的纯核层。
  - 端到端（阻塞）：产品流表需有 6 个 WAVE tag 的流记录；当前现成产品
    无同名 tag，且 JSON `stream_pull` 只是控制面小流量接线（README 诚实
    边界）。先按 `waveform-stress.md` 的端到端层准备测量方法并记阻塞。
- 状态与重启：`wpq_state_t` 全在进程内（环 4096 帧、事件/捕获状态），
  进程重启后窗口/事件/捕获重新开始；`stream_ack` 游标由产品 SQLite
  `app_stream_state` / `app_stream_cursor` 持久化（`app_stream_sqlite.c`），
  重启后从 ack 游标继续（至少一次语义，可能重复投递已被 ack 的尾部记录）。
  核对点：重启前后 `app_stream_state.acked_cursor` 单调不回退、没有
  `quality_flags=1`（`WPQ_QUALITY_WINDOW_GAP`）的窗口告警激增。

## 2. 长稳时长分级与执行

| 级别 | 时长 | 适用 | 进入条件 | 退出判据 |
|---|---|---|---|---|
| 冒烟 | 30 min | 每次上板/换包/改配置后先跑 | 启停 + grants + 一窗输出正常 | 零崩溃、零 watchdog、无 OOM/错误级日志；RSS 抽检 |
| 标准 | 24 h | 上板验收基线 | 冒烟通过 | 见 §3 全部判据 |
| 长稳 | 72 h | 发版前/长时间稳定性证据 | 标准 24h 通过 | 见 §3 全部判据 |

每级都记录：开始/结束 UTC、EdgeC commit、包名+sha256、板卡/镜像/内核、
环境温度、负载/模拟源配置、执行人。长稳期间不要同时做压测或改配置；一次
只改变一个变量。

## 3. 监控指标与采集命令

### 3.1 采集脚本（板上 root，每 60s 一行 CSV，幂等可停）

```sh
OUT=/var/log/edgec-soak-$(date -u +%Y%m%dT%H%M%SZ).csv
printf 'utc,unit,mainpid,rss_kb,cpu_jiffies,fd_count,threads,nrestarts,active,thermal_max_mc,cpu0_khz,cpu4_khz\n' > "$OUT"
while :; do
  ts=$(date -u +%Y-%m-%dT%H:%M:%SZ)
  thmax=$(for t in /sys/class/thermal/thermal_zone*/temp; do cat "$t" 2>/dev/null; done | sort -n | tail -1)
  c0=$(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null || echo NA)
  c4=$(cat /sys/devices/system/cpu/cpu4/cpufreq/scaling_cur_freq 2>/dev/null || echo NA)
  for u in edgeos-launcher.service edge-iems.service edge-dcu.service; do
    pid=$(systemctl show -p MainPID --value "$u" 2>/dev/null || echo 0)
    act=$(systemctl is-active "$u" 2>/dev/null || true)
    nr=$(systemctl show -p NRestarts --value "$u" 2>/dev/null || echo 0)
    if [ "${pid:-0}" -gt 0 ] && [ -r "/proc/$pid/status" ]; then
      rss=$(awk '/^VmRSS:/{print $2}' "/proc/$pid/status")
      thr=$(awk '/^Threads:/{print $2}' "/proc/$pid/status")
      fds=$(ls "/proc/$pid/fd" 2>/dev/null | wc -l)
      jif=$(awk '{print $14+$15}' "/proc/$pid/stat")
    else
      rss=NA; thr=NA; fds=NA; jif=NA
    fi
    printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' \
      "$ts" "$u" "$pid" "$rss" "$jif" "$fds" "$thr" "$nr" "$act" "$thmax" "$c0" "$c4" >> "$OUT"
  done
  # app-host 子进程（每个应用一个）单独记一行
  for pid in $(pgrep -f '/usr/libexec/edgeos/app-host' 2>/dev/null); do
    [ -r "/proc/$pid/status" ] || continue
    rss=$(awk '/^VmRSS:/{print $2}' "/proc/$pid/status")
    fds=$(ls "/proc/$pid/fd" 2>/dev/null | wc -l)
    printf '%s,app-host,%s,%s,NA,%s,NA,NA,NA,%s,%s,%s\n' \
      "$ts" "$pid" "$rss" "$fds" "$thmax" "$c0" "$c4" >> "$OUT"
  done
  sleep 60
done
```

说明：`thermal_max_mc` 单位是毫摄氏度（`/sys/class/thermal/thermal_zone*/temp`
`millidegree Celsius`）；RK3588 大小核频率分别在
`/sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq`，典型 A55 集群是
`cpu0..3`、A76 集群是 `cpu4..7`（以板上
`/sys/devices/system/cpu/cpufreq/policy*/related_cpus` 为准；本批未实测
映射）。采集 `cpu0/cpu4` 只是抽样，正式记录请按 `related_cpus` 取每簇代表核。

### 3.2 结束后一次性取证

```sh
# 单元状态、重启计数、watchdog 配置
for u in edgeos-launcher.service edge-iems.service edge-dcu.service; do
  systemctl show -p Id -p ActiveState -p SubState -p MainPID -p NRestarts \
    -p ExecMainStatus -p WatchdogUSec -p Restart -p RestartSec "$u"
done
# journal error 与 watchdog/崩溃模式（把 SINCE 换成开始时间）
SINCE='2027-01-01 00:00:00'
for u in edgeos-launcher.service edge-iems.service edge-dcu.service; do
  journalctl --since "$SINCE" -u "$u" -p err --no-pager -q | tee "/var/log/${u}.err.log"
  journalctl --since "$SINCE" -u "$u" --no-pager -q | \
    grep -Ei 'Failed with result|watchdog timeout|core dumped|segfault|Out of memory|Killed process' \
    | tee "/var/log/${u}.fatal-patterns.log"
done
# 内核 OOM / 欠压告警（若镜像有 dmesg）
dmesg | grep -Ei 'oom|out of memory|killed process|under.?voltage|thermal' || true
# 应用状态与 grants（阻塞项没有安装成功时如实记录输出）
appctl list --sock /run/edgec/iems.sock
appctl status ess-pv-pack --sock /run/edgec/iems.sock || true
appctl grants --app ess-pv-pack --sock /run/edgec/iems.sock || true
# journal 中的应用日志摘要/错误计数
journalctl --since "$SINCE" -u edge-iems --no-pager -q | \
  grep -E 'ess-pv-pack reason=|taiqu-pack reason=|waveform-pq |AppMgr:|AppHost:' \
  | tee /var/log/edgec-apps.log
grep -c 'window invalid' /var/log/edgec-apps.log || true
grep -E 'denied_|not_found|point_resolve' /var/log/edgec-apps.log || true
```

温度/降频：`cat /sys/class/thermal/thermal_zone*/type` 与对应 `temp` 建区
→ 名称映射；`cat /sys/class/thermal/cooling_device*/type` 与 `cur_state`
记录风扇/降频状态；`cat /sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq`
与 `scaling_max_freq` 对比判断是否降频。板卡热限值以厂商 datasheet/板卡文档
为准（仓库未核，UNCHECKED），本批不编造温度阈值；若出现降频/温度接近
厂商限值，记录降频时间窗与对吞吐的影响。

## 4. 通过判据（逐条可复核）

1. **零崩溃**：四个 systemd 单元 `NRestarts=0`、`ActiveState=active`、
   `ExecMainStatus=0`；`appctl status <app>` 为运行态且 `restart_count=0`；
   journal 无 `exited unexpectedly`、`core dumped`、`segfault`；无 OOM。
2. **零 watchdog 重启**：`journalctl` 无 `watchdog timeout` /
   `Failed with result 'watchdog'`；`NRestarts=0`；产品单元
   `WatchdogSec=15s` 且产品每 5s 发 `WATCHDOG=1`（`edge_product_boot.c`）。
3. **内存无单调增长**（对每个受测进程：产品 MainPID 与每个 app-host PID）：
   - 去掉前 10% 时长（至少 5 分钟）预热；
   - 剩余样本按时间均分 6 段，取每段 `rss_kb` 中位数 `m1..m6`；
   - PASS 条件：`m6 - m1 <= max(4096 KB, 5% * m1)`，且不存在连续 3 段
     中位数每段递增超过 1%；仍须在报告中附原始 CSV 让评审复算。
   - 若进程重启（PID 变化）则按崩溃/重启失败处理，不能用不同 PID 拼曲线。
4. **fd 无单调泄漏**：同法对 `fd_count` 取 6 段中位数，`m6 - m1 <= max(8, 10% * m1)`；
   若发现增长，附 `ls -l /proc/<pid>/fd` 前后快照定位。
5. **CPU 记录**：报告平均/最大 CPU 占用与 `cpu_jiffies` 增量，供预算评审；
   不设通用硬阈值（除非报告同时给出预算依据）。
6. **温度/降频记录**：记录最高温度、冷却设备状态、降频时间窗与频率；
   若出现降频，压测/吞吐数字必须注明是否受降频影响。
7. **功能正确性**：种子的发布点/日志符合 README 口径（各包 `reason=` 语义、
   waveform 每 80ms 窗 4 个特征点与事件 alarm）；当前阻塞项按 BLOCKED 记，
   不满足功能判据不得给整体 PASS。

## 5. 重启恢复三场景

每次场景前先做**状态快照**（只读）：

```sh
SNAP=/var/log/edgec-snapshot-$(date -u +%Y%m%dT%H%M%SZ)
mkdir -p "$SNAP"
sha256sum /etc/edgec/iems.json /etc/edgec/dcu.json /etc/edgec/zlog.conf \
  /etc/edgeos/launcher-peers.conf 2>/dev/null | tee "$SNAP/config.sha256"
appctl list --sock /run/edgec/iems.sock > "$SNAP/apps.json" 2>&1 || true
appctl status --sock /run/edgec/iems.sock > "$SNAP/status.json" 2>&1 || true
appctl grants --sock /run/edgec/iems.sock > "$SNAP/grants.json" 2>&1 || true
for u in edgeos-launcher-helper.service edgeos-launcher.service edge-iems.service edge-dcu.service; do
  systemctl show -p MainPID -p NRestarts -p ActiveState "$u"
done > "$SNAP/units.txt"
journalctl --since "$(date '+%Y-%m-%d %H:%M:%S')" -u edge-iems --no-pager -q >/dev/null 2>&1 || true
# 若 iems.db 存在，抓取关键表计数（schema 见 sqlite_service_maint.c）
if command -v sqlite3 >/dev/null 2>&1 && [ -r /var/lib/edgec/iems.db ]; then
  sqlite3 -readonly /var/lib/edgec/iems.db \
    "select 'app_registry',count(*) from app_registry
     union all select 'app_grant',count(*) from app_grant
     union all select 'app_point',count(*) from app_point;" | tee "$SNAP/db-counts.txt"
fi
```

### 场景 A：`systemctl restart edge-iems.service`（软重启/单服务）

```sh
t0=$(date +%s.%N)
sudo systemctl restart edge-iems.service
# 30s 内等到 active、MainPID>0、/run/edgec/iems.sock 出现、iems journal 有应用日志
for i in $(seq 1 30); do
  [ "$(systemctl is-active edge-iems.service 2>/dev/null || true)" = active ] && break
  sleep 1
done
t1=$(date +%s.%N)
awk -v a="$t0" -v b="$t1" 'BEGIN{printf "restart_seconds=%.2f\n", b-a}'
systemctl show -p MainPID -p NRestarts -p ActiveState edge-iems.service
[ -e /run/edgec/iems.sock ] && echo socket-ok || echo socket-missing
```

- **时限判据（建议基线，首次实测后按实测校准）**：`TimeoutStopSec=15s` 内完成
  停止；从命令发出到 `active` 且 `MainPID>0` ≤ 30s（记录实测秒数，不预判）；
  若失败附 `journalctl -u edge-iems -n 50` 与 `systemctl status`。
- **核对点**：PID 变化；`NRestarts` 不因正常 restart 增长（systemd 手工
  restart 不计入 on-failure 自动重启；`ExecMainStatus=0`）；socket 重新出现；
  `active` 后应用状态恢复（`appctl status`）、grants 仍在、配置 sha256 不变、
  `app_registry`/`app_point` 计数不变；waveform 的 `acked_cursor` 不回退。

### 场景 B：整机 reboot（冷启动/掉电等价需另做断电测试）

```sh
sync
sudo reboot
# 重新 SSH 后：
for u in edgeos-launcher-helper.service edgeos-launcher.service edge-iems.service edge-dcu.service; do
  systemctl is-enabled "$u"; systemctl is-active "$u";
done
uptime -s; systemd-analyze time 2>/dev/null || true
journalctl -b -p err --no-pager -q | tail -20
```

- **时限判据（建议基线）**：从系统可登录（SSH 可连）起 60s 内四个单元全部
  `active`、socket 出现、iems 有首个应用日志/状态；同时记录
  `systemd-analyze time` 与 Boot 耗时。注意：首次启动可能受文件系统 fsck /
  镜像初始化影响，如实记录。
- **核对点**：四个单元 `is-enabled` 仍为 enabled；`MainPID` 变化且
  `NRestarts=0`； `/etc/edgec/*` sha256 不变；`appctl list`/`grants` 与快照
  逐项一致；`app_registry`/`app_grant`/`app_point` 计数一致；waveform
  `app_stream_state.acked_cursor` 保持（不因重启丢失已 ack 游标），重启后
  从该游标继续拉取；事件/告警是否跨重启保留以产品 alarm store 实际行为为准，
  如实记录，不承诺种子内部事件持久化。

### 场景 C：`kill -9` 宿主进程

C1 产品宿主（systemd 负责拉起）：

```sh
pid=$(systemctl show -p MainPID --value edge-iems.service)
sudo kill -9 "$pid"
# Restart=on-failure / RestartSec=2s：记录新 MainPID 出现时间（建议 ≤10s）
for i in $(seq 1 20); do
  new=$(systemctl show -p MainPID --value edge-iems.service)
  [ "$new" != "0" ] && [ "$new" != "$pid" ] && [ "$(systemctl is-active edge-iems.service 2>/dev/null || true)" = active ] && break
  sleep 1
done
systemctl show -p MainPID -p NRestarts -p ExecMainStatus -p Result edge-iems.service
```

C2 应用 app-host 子进程（仅在被测应用已能运行且已定位 app-host PID 时）：

```sh
pid=$(pgrep -f '/usr/libexec/edgeos/app-host' | head -1)
sudo kill -9 "$pid"
# iems 对 FAULT_POLICY_AUTO_RESTART 的首次重启延迟约 1s×[0.8,1.2]
#（targets/iems/app/iems_control_port.c: k_delays_ms={1000,2000,4000,8000,16000}，
#  ±20% 抖动；EDGEC_APP_RESTART_DELAY_MS 可改基准）
```

- **时限判据（建议基线）**：C1 新 `MainPID` 在 ≤10s 内 active（RestartSec=2s
  加启动时间）；C2 新 app-host PID 在 ≤5s 内出现（首次延迟 0.8–1.2s 加启动），
  记录实测值；连续多次 fault 会按 2/4/8/16s 退避并受重启上限约束，连续注入
  前先确认 `restart_count` 与故障窗口策略。
- **核对点**：C1 新 PID、旧 PID 消失、`NRestarts` 按预期增加（systemd
  on-failure 重启）；socket 重建；配置/grants/点位计数一致；journal 记下
  `exited unexpectedly` 或下层退出原因；C2 只影响目标 app-host，其它应用
  PID/状态不变；应用重新完成 resolve/read/publish，未授权或阻塞场景如实
  记录失败原因。

### 状态一致性核对方法（配置/测点/事件不丢不重）

- **配置**：重启前后 `/etc/edgec/*.json`、`zlog.conf`、`/etc/edgeos/*`
  `sha256sum` 逐文件相等（场景 A/B；场景 C 产品进程被杀不应改配置）。
- **测点/应用**：`appctl list`、`appctl status <id>`、`appctl grants --app <id>`
  与快照语义相等（应用状态回到 running，包版本/entry 摘要不变，grants 集合
  不变）；`app_registry`/`app_point` 行数相等；发布点恢复更新（日志时间戳
  前进），重启期间不把旧值当新值（产品侧点位有 quality/stale 判定）。
- **事件/告警**：记录 `alarm`/事件日志条数与关键字段；waveform 事件是应用
  进程内状态，跨重启不保证保留历史事件，但 `alarm_raise` 已发给产品后是否
  持久化以产品 alarm store 为准，报告写实测结论；至少一次语义的流游标
  `app_stream_state.acked_cursor` 必须单调不回退，重复投递尾部记录要按
  `app_stream_cursor`/ack 现状记录，不能宣称 exactly-once。
- **不丢不重判定**：重启前快照的每一类状态在重启后逐项对照；缺失记 FAIL，
  多出无法解释的行记 FAIL（附 diff），无法观测的写 N/A + 原因，不能留空。
