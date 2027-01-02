# waveform-pq 压测步骤（12.8 kSPS × 6 通道）

> **状态：待实机执行 / 未实测。** 本批未在 Orange Pi 5 Plus 上编译或运行
> 过 benchmark。下面的命令与判据是上板执行步骤；实测值填
> `REPORT-TEMPLATE.md`，原始输出归档到 `docs/evidence/<ID>/`。

## 0. 规格与两层边界（先对齐口径）

- `catalog/seeds/waveform-pq/README.md` 定义：`fs = 12800 SPS`，分析窗
  `N = 1024`（80 ms = 4 周波 @ 50 Hz），6 通道 `Va, Vb, Vc, Ia, Ib, Ic`。
- 原始波形速率：`6 ch × 12800 SPS × 4 B = 307,200 B/s`；
  帧速率 `12800 帧/s`（每帧 6 个通道样本），记录速率
  `6 × 12800 = 76,800 record/s`。
- **必须分两层测，禁止混为一个通过结论**：
  - **(a) 纯核层**：`waveform_pq.c` + `waveform_pq_test.c` 的 bench 方式，
    只测 `wpq_push`（1024 次/窗）+ 窗分析的 CPU 耗时与吞吐，不经过宿主
    JSON / SQLite / 进程间通信。
  - **(b) 端到端层**：`waveform_pq_app.c` 经宿主 JSON `stream_pull`
    （`limit ≤ 64 record/批`）拉 6 通道波形，组帧进核、发布特征、
    `stream_ack`。README 明确：JSON 面是控制面小流量接线，**不是**
    76.8k record/s 全速率生产接入；生产全速率应走共享内存热路径或
    `stream_pull_slice`（`sdk/c/edge_app_wasm_abi.h`）。
  - 当前仓库阻塞：现成产品静态点表没有 `WAVE_VA..WAVE_IC`（见
    `README.md` §6 与 `soak-and-recovery.md` §0.3），且
    `catalog/eapp_harness.py` 写死 `.local/linux-x86_64` 是 x86 fake host。
    因此本批上板可完整执行 (a)；**(b) 在产品侧准备好 WAVE tag/流之前只能
    记 BLOCKED 或做明确标注的应用侧 JSON 测量**，不得写成端到端达标。

## 1. (a) 纯核层 bench

### 1.1 编译（推荐开发机交叉编译后拷到板上）

源码只需要 `waveform_pq.c`、`waveform_pq_test.c` 与 `-lm`，不依赖 cJSON/SDK：

```sh
# 开发机交叉编译（与 CI 同工具链形状；板上不要求装 gcc）
aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_pq_test.c -lm \
  -o /tmp/wpqt-aarch64-O2
aarch64-linux-gnu-gcc -std=c11 -O0 -Wall -Wextra -Werror \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_pq_test.c -lm \
  -o /tmp/wpqt-aarch64-O0
scp /tmp/wpqt-aarch64-O2 /tmp/wpqt-aarch64-O0 wong@<board>:/tmp/
```

若板上装有 `gcc`，也可在板上直接：

```sh
cd <repo>
gcc -std=c11 -O2 -Wall -Wextra -Werror \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_pq_test.c -lm -o /tmp/wpqt-O2
```

可选：加 `-fsanitize=address,undefined -g` 做一次 ASAN/UBSAN 冒烟（会慢，
不用于吞吐判据），命令与 README 一致。

### 1.2 运行与记录

```sh
# 先记录环境：频率策略/当前频率/温度（见 §4）
# 若方便可绑核减少迁移，但必须原样记录是否绑核
# taskset -c 4 /tmp/wpqt-aarch64-O2   # 可选，记录实际绑核
/tmp/wpqt-aarch64-O2 | tee /tmp/wpqt-O2.log
/tmp/wpqt-aarch64-O0 | tee /tmp/wpqt-O0.log
# 连跑 3 次，取中位数，并在报告中贴原始 evidence 行
for i in 1 2 3; do /tmp/wpqt-aarch64-O2 | grep '^evidence bench:'; done
```

关注输出证据行（`waveform_pq_test.c` 的 `test_bench()`）：

```text
evidence bench: 100 windows in <ms> ms => <us> us/window, realtime x<r> (80ms window, regression bound <40000 us/window)
evidence sizeof: sizeof(wpq_state_t)=<bytes> bytes (<=131072, ring=... hann=... workspace=...)
waveform-pq test PASS
```

### 1.3 计算口径与判据

一次 bench 跑 **100 窗 × 1024 帧 = 102,400 帧**（614,400 个通道样本），
耗时包含 102,400 次 `wpq_push` 与 100 次满窗分析；`us/window` 是单窗
摊销耗时（不是单独的分析函数计时，报告里必须这样写）。

- 帧吞吐：`frames_per_s = 102400 × 1000 / elapsed_ms`
- 通道记录吞吐：`records_per_s = frames_per_s × 6`
- 相对 12.8 kSPS 的余量：`realtime = 80000 / us_per_window`
  （测试输出的 `realtime x` 即此值）
- 单核 80 ms 窗周期余量：`margin_us = 80000 - us_per_window`

| 判据 | 阈值 | 说明 |
|---|---|---|
| 测试内置回归上界 | `us_per_window < 40000`（`test_bench` 断言） | 半个 80 ms 窗周期，源码里的防退化上界，不是性能宣称；不通过即测试 FAIL |
| 单核实时性硬 ceiling | `us_per_window < 80000` 且 `realtime > 1.0` | 超过 80 ms/窗无法单核跟上全速率 |
| 推荐余量 | `us_per_window < 40000`（`realtime > 2.0`） | 给中断/调度/日志留余量；记录实际余量 `margin_us` |
| 吞吐 | `frames_per_s > 12800`（`records_per_s > 76800`） | 全速率下限；推荐 `frames_per_s > 25600` |
| 状态结构 | `sizeof(wpq_state_t) <= 131072`（测试断言） | README 记录 x86_64 实测 119,176 B / 116.4 KiB；记录板上实测值与对齐差异 |
| 变异/回归 | 所有手算断言通过（`waveform-pq test PASS`） | bench 以外的谐波/频率/相位/不平衡/事件/丢样/NaN 等断言全绿 |

参考基线（**x86_64 文档记录，不是 Orange Pi 5 Plus 实测**）：
`-O0` 约 5.0 ms/窗（并发负载下 ~7.1 ms），`-O2` 约 1.5 ms/窗
（负载下 ~1.7 ms）（`catalog/seeds/waveform-pq/README.md`）。板上以
`-O2` release 数值为验收口径，`-O0` 仅作参考；若板上数值与 x86 差距
明显，先查是否降频（§4）再下结论。

记录要求：至少 3 次 `-O2` 原始输出、1 次 `-O0`、1 次 ASAN/UBSAN 冒烟
（可选但建议）、环境温度/频率/是否绑核、编译命令与编译器版本
（`aarch64-linux-gnu-gcc --version` 或板上 `gcc --version`）。不满足任一
判据记 FAIL，不得只报 `realtime x` 而省略 `us_per_window`/原始日志。

## 2. (b) 端到端 JSON `stream_pull` 路径

### 2.1 协议事实（实现依据）

- 宿主侧 `stream_pull` 单次 `limit` 上限 64，（`components/edge_app_host/src/app_host_v2.c`
  的 `handle_stream_pull`、`targets/common/product_skeleton/src/edge_app_host_backend.c`、
  `infra/storage/sqlite_adapters/src/app_stream_sqlite.c`）。
- 应用侧 `waveform_pq_app.c` 的 `drain_stream()` 在每次 tick 循环拉取直到
  `records` 为空；每条 record 含 `{cursor, handle, ts_ms, sample{value{float}, quality}}`；
  同一帧 6 个通道用相同 `ts_ms` 组帧，`seq = ts_ms`；一次批边界切开的帧留在
  `pending` 下一批续传；缺通道/坏质量/非有限帧被丢弃并计
  `app_dropped_frames`；`stream_ack` 发已处理最大 cursor。
- 丢帧在核内以序号跳变计 `wpq_drop_frames`（`waveform_pq.c`：`seq > last+1`
  计差值，倒退/重复计 1，并把跨缺口窗口标 `WPQ_QUALITY_WINDOW_GAP=1`，
  特征清零不产出假事件）。非有限帧计 `rejected_frames` 且消费序号。
- **可观测性边界（如实记录）**：应用壳目前只输出
  `waveform-pq window invalid quality_flags=<n>`、`waveform-pq dropped_outputs=<n>`
  与正常摘要日志；`app_dropped_frames` / `wpq_drop_frames` /
  `wpq_rejected_frames` **没有**打进 journal。不要假装能直接从日志读精确
  `drop_frames`；本批不改应用代码。

### 2.2 测量方法（产品流路径可用后）

1. **准备已知量流**：生成 `N` 帧合成波形（如 `N=102400`，100 个 1024 帧窗，
   共 `614400` 条 record），`ts_ms` 从 1 连续递增，6 通道同一帧同 `ts_ms`，
   cursor 1..6N 严格单调；波形可用 `waveform_pq_test.c` 的 50 Hz + 5 次
   10% 谐波，或录波回放文件转换。把记录写入宿主流源（`iems` 是 SnF
   `telemetry` 表，见 `infra/storage/sqlite_adapters/src/app_stream_sqlite.c`
   的列 `wall_ts_us/tag_id/val/q`；`dcu` 是 `dcu_telemetry_history`；需要
   产品侧提供 WAVE_* tag/流映射，当前阻塞）。
2. **启动与计时**：启动 `waveform-pq`（`appctl status` 确认 running）、记录
   `t0` 与初始 `acked_cursor`；让宿主按**背靠背（backlog）**和/或**实时节拍
   （12,800 帧/s）**两种方式供流，各测 ≥10 分钟。
3. **采样与结尾**：每 10s 记录 `app_stream_state.acked_cursor`、已发布窗数、
   `window invalid` 日志计数、RSS/CPU/温度；流耗尽或计时结束记录 `t1`。
4. **计算**：
   - `frames_acked = acked_cursor / 6`（仅当 cursor 连续无缺口时等于帧数；
     有缺口时用 `acked_cursor` 仍可算已消费记录数，但需结合 invalid 计数）；
   - `frames_per_s = frames_acked / (t1 - t0)`；
   - 期望窗数 `expected_windows = floor(N / 1024)`；从 journal 数正常摘要
     日志 `waveform-pq f1=... event_code=`（每次有效窗一行）和
     `window invalid quality_flags=`（无效窗一行）；
   - 每次 `stream_pull` 往返延迟 `t_pull`：用宿主/应用日志时间戳或 strace/
     eBPF 采样统计（至少 100 次样本，记录中位/p95）；
   - 理论 JSON 拉取上限：`ceil(76800 / 64) ≈ 1200 pull/s`，即单次 pull
     往返（SQLite 查询 + 64 条 record 的 JSON 序列化/解析 + 框架帧 + 应用 cJSON 解析）必须 ≤ `64/76800 ≈ 0.833 ms` 才能达到 76.8k record/s；
     再加每 80ms 窗的 4 次 publish + 1 次 log + `stream_ack`。
   - 由 `t_pull` 推预期上限 `max_records_per_s ≈ 64 / t_pull`，与实际对比
     定位瓶颈在宿主 SQLite/JSON 序列化、SDK 帧传输还是应用 cJSON 解析。
5. **判据（端到端全速率）**：
   - 实时供流测试：持续 `frames_per_s >= 12800`（records/s ≥ 76800）、
     backlog 不增长、`window invalid` 为 0、发布窗数/日志条数 = 期望值、
     `dropped_outputs` 为 0；任何一项不满足即判全速率 FAIL，如实记录实测
     可达速率与瓶颈。
   - 若只做了背靠背：测得的是吞吐上限而非实时保持能力，报告必须注明
     「背靠背吞吐上限，不是 12.8 kSPS 实时达标」。
   - **预期**：按 README 诚实边界与 64 record/批 + JSON 编解码 + 单线程
     宿主模型，JSON 面预期显著低于 12,800 帧/s（控制面小流量）；得到低值
     是预期结果，记录为「JSON 面瓶颈实测」，不要为了通过改判据或把
     `stream_pull_slice`/共享内存路径的结果混进来（那属于另一条传输面，
     需单独立项测试）。
6. **记录格式**（写入 CSV/报告附表）：
   `utc, cursor, acked_cursor, records_offered, frames_acked, windows_valid,
   windows_invalid, dropped_outputs_logged, t_pull_median_ms, rss_kb, cpu_pct,
   thermal_max_mc, cpu0_khz, cpu4_khz`。

### 2.3 应用侧 JSON fake-host 测量（可选，不能冒充产品端到端）

若只想在板上测 `waveform_pq_app.c` 自身的 cJSON 解析 + 组帧 + 核计算上限：

- 用开发机交叉编译 app ELF（`waveform_pq_app.c + waveform_pq.c + sdk/c/edge_app_sdk.c + libcjson.a -lm`），
  在板上用一个 `--fd` 宿主喂 6 通道流。**注意 `catalog/eapp_harness.py` 目前
  不能直接用**（写死 `.local/linux-x86_64`）；若临时移植 fake host，必须在
  报告标明「fake host，不经产品 SQLite/launcher/systemd，不是产品端到端」，
  且其 Python 宿主耗时不得算作应用吞吐；只取应用侧处理时间/吞吐与丢样计数。
- 该测量不能替代 §2.2 的产品 `stream_pull` 路径，也不能用于声称
  76.8k record/s 达标。

## 3. 信号源方案（三选一，或组合）

| 方案 | 能验证什么 | 不能验证什么 | 前置/安全 |
|---|---|---|---|
| ① 函数发生器/任意波形源 + 低压分压/隔离 + 电流钳或放大器 | 真实模拟前端/ADC 接入、采样时钟、通道与相序、50 Hz 频偏、THD/谐波、IEEE 1159 暂降/暂升/中断的真实模拟事件、录波触发与捕获 | 数字 `stream_pull`/JSON 速率、宿主 SQLite、应用 install/grant/重启恢复；发生器自身失真/噪声决定 THD 下限 | 仅低电压小信号；不接市电高压侧；若需高压用具备资质的隔离/衰减与人员；记录源型号/设置/幅度/频率/THD 底噪 |
| ② 另一块板 DAC（RK3588/音频 DAC/PWM + 重建滤波 + 衰减/驱动） | 可编程端到端模拟链、谐波/暂降/暂升/中断/频率变化可重复回放、同步触发 | 计量级精度/隔离认证；DAC 位数、重建滤波与放大器噪声/带宽决定 THD 与相位误差上限；不能验证产品数字宿主链路 | 仅低电压；共地/隔离与输出限幅保护；记录 DAC 位宽、滤波截止、采样率、输出幅度、实测底噪 |
| ③ 录波回放文件（CSV/原始帧转成宿主流或 fake-host 输入） | 核算法确定性、THD/频偏/相位/不平衡/事件/捕获回归、吞吐与丢样、重启后 ack 行为；可精确制造序号缺口/坏帧/NaN | ADC/模拟前端/采样时钟/抗混叠/传感器精度/相序接线；不能证明现场波形采集正确 | 回放文件需注明来源、采样率/量纲/时基换算；经产品流表注入时受 §2.2 阻塞与 JSON 速率限制 |

组合建议：算法/事件/速率优先用 ③（可重复、可造边界）；若需证明“真实采到
波形”，再上 ① 或 ②，但两者都**只到 ADC/模拟输入层**，仍不能替代数字链路
验证。

按信号源在报告中记录：源类型/型号、输出幅度（电压/电流换算）、频率
（50/49.5/50.5 Hz 等）、谐波次数/幅值、事件注入时刻与持续时间（周波数）、
同步方式、接地/隔离措施、环境温度。**不得**在未接真实高压设备时写
「已接入真实 PCS/电网波形」。

## 4. 温度与降频监控（RK3588 必须记录）

压测整个过程（bench 前、中、后每 10s）采样：

```sh
# 热区与冷却设备类型/状态（zone 编号随镜像而变，先打印 type 建映射）
for z in /sys/class/thermal/thermal_zone*; do
  printf '%s %s %s\n' "$z" "$(cat "$z/type" 2>/dev/null)" "$(cat "$z/temp" 2>/dev/null)"
done
for c in /sys/class/thermal/cooling_device*; do
  printf '%s %s cur=%s max=%s\n' "$c" "$(cat "$c/type" 2>/dev/null)" \
    "$(cat "$c/cur_state" 2>/dev/null)" "$(cat "$c/max_state" 2>/dev/null)"
done
# CPU 频率簇（以 policy 的 related_cpus 为准；RK3588 通常 A55 cpu0..3、A76 cpu4..7）
for p in /sys/devices/system/cpu/cpufreq/policy*; do
  printf '%s cpus=%s cur=%s max=%s governor=%s\n' "$p" \
    "$(cat "$p/related_cpus" 2>/dev/null)" \
    "$(cat "$p/scaling_cur_freq" 2>/dev/null)" \
    "$(cat "$p/scaling_max_freq" 2>/dev/null)" \
    "$(cat "$p/scaling_governor" 2>/dev/null)"
done
```

- 记录工具：`cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq`、
  `scaling_max_freq`、`cpuinfo_max_freq`；用 `awk`/CSV 记录时间序列（格式
  同 `soak-and-recovery.md` §3.1）。
- 判定降频：`scaling_cur_freq` 明显低于该簇 `scaling_max_freq`，或
  `cooling_device` 的 `cur_state` 变化、出现 thermal trip/告警。降频窗口
  内的 bench/吞吐数据必须注明；优先在未降频窗口重跑 bench 并保留两次
  原始输出；不得通过改 governor/关散热静默掩盖。
- 热限值：板卡/SoC 温度上限以厂商 datasheet/板卡文档为准，仓库内
  `catalog/soc/reference-designs.md` 标注 RK3588 功耗/散热/温度等级
  UNCHECKED；**不编造温度阈值**，记录最高温度与是否触发降频/关机，报告
  让评审对照厂商限值判断。

## 5. 结果表（对应 REPORT-TEMPLATE）

| 项 | 判据 | 记录 |
|---|---|---|
| 纯核编译 | `-O2`/`-O0` 均 `-Werror` 通过，`waveform-pq test PASS` | 命令 + 编译器版本 + 日志 |
| 纯核单窗耗时 | `<40000 us/窗`（硬 ceiling 80000；记录 `margin_us`） | 3 次 `evidence bench` 原始行 |
| 纯核吞吐 | `frames/s >12800`（推荐 >25600；records/s >76800） | 由 elapsed_ms 计算 |
| 状态大小 | `sizeof(wpq_state_t) <= 131072` | `evidence sizeof` |
| 端到端 JSON 速率 | 实时供流 `frames/s >=12800` 且 0 缺口/无 backlog | 当前产品侧 BLOCKED；有流后按 §2.2 填实测 + `t_pull` |
| 丢样/窗计数 | `window invalid`=0、发布窗数=期望、`dropped_outputs`=0 | journal 计数 + 游标；注明缺精确 drop 日志 |
| 温度/降频 | 记录最高温度/频率/降频窗口；bench 在未降频窗口完成 | thermal/cpufreq 采样文件 |
| 信号源 | 三选一记录能/不能验证范围 | 源型号/设置/安全措施 |
