# waveform-pq（种子 .eapp）

电力波形 / 电能质量（PQ）原生 .eapp 种子（ABI v2 native，核心零改动）：
三相电压 + 三相电流波形经宿主 `stream_pull` 进入 .eapp，在应用内完成
FFT 谐波 / THD、基波频率跟踪、三相不平衡、IEEE 1159 暂降 / 暂升 / 中断
检测与故障录波触发；北向只发布特征量与事件（特征压缩，不传原始波形）。

- 纯核：`waveform_pq.h` / `waveform_pq.c`（无 SDK、无堆、无文件、无锁、无全局写状态）
- 宿主胶水：`waveform_pq_app.c`（ABI v2，cJSON 解析，stream_pull / publish / alarm / log）
- 测试：`waveform_pq_test.c`（gcc-run 直接跑，手算对账 + bench）
- manifest：`manifest.json`（`entry_sha256` 为 64 个 0 占位，打包时填充）

## 采样与数值设计

- `fs = 12800 SPS`，分析窗 `N = 1024`（80 ms = 4 周波 @ 50 Hz，FFT bin = 12.5 Hz），
  6 通道 `Va, Vb, Vc, Ia, Ib, Ic`。
- 受控浮点：环里样本以 `float` 存储；均值 / 平方累加 / FFT / DFT / 相位全部用
  `double` 计算。理由：220 Vrms 基波下 0.1% 级谐波需要 >80 dB 动态范围，
  且 1024 点复数旋转 / 相位需要 `double` 精度（float 累积会把 THD 底噪抬高到
  0.1% 量级，并把相位误差放大到度级）。
- 全部静态缓冲（位于调用方持有的 `wpq_state_t`，无 `malloc`）：

| 项 | 尺寸 |
| --- | --- |
| 录波 / 分析环 `ring[6][4096]` float | 96 KiB（98,304 B） |
| FFT/DFT 工作区 `re[1024]` + `im[1024]` double | 16 KiB（16,384 B，按通道复用） |
| Hann 表 `hann[1024]` float（init 时预计算，周期 Hann） | 4 KiB（4,096 B） |
| 配置 / 计数器 / 事件 / 捕获元数据 | 392 B |
| **`sizeof(wpq_state_t)` 实测** | **119,176 B = 116.4 KiB** |

  头文件用 `_Static_assert(sizeof(wpq_state_t) <= 128*1024)` 钉死 128 KiB 上界，
  测试打印实际 `sizeof`。Hann 选择「init 时预计算 1024 float 表」而非热路径现算：
  表很小且周期 Hann `w[n]=0.5*(1-cos(2πn/N))` 的 `sum(w)=512` 精确，相干增益校正
  无额外误差。`manifest.json` 的 `limits.heapKb = 256` 是运行期堆预算上限；
  纯核零堆，上述 ~116 KiB 是静态 BSS，不是堆占用。宿主胶水
  `waveform_pq_app.c` 用 cJSON 解析 `stream_pull` JSON，每批有界分配
  （批 ≤64 record / 16 KiB 帧缓冲），`heapKb = 256` 覆盖之。
- 热路径不阻塞：`wpq_push` 每帧 O(1)（环写 + 序号 / 丢样计数）；每 128 帧做一次
  有界 256 点一周波 RMS 刷新（3 相电压，常数代价）；每满 1024 帧才触发一次有界
  全谱分析（6 通道 × 1..50 次谐波）。无 `malloc`、无文件 IO、无锁。

## 纯核算法

每完成一个 1024 帧窗（或显式 `wpq_analyze`）：

1. **去均值**：每通道求窗内均值作为 `dc`（直流分量），再对 `x[n]-dc` 加 Hann 窗。
   总 RMS `rms` 含直流（`sqrt(mean(x^2))`），THD / 谐波只基于去均值后的交流分量，
   因此 20 V 直流偏置不会污染 THD。
2. **基波频率跟踪 `f1`**：在最强能量的电压相上做 1024 点 radix-2 FFT，在
   `[f_min, f_max]`（45–55 Hz）对应 bin 内取峰值，做对数幅度三点抛物线插值得到
   粗估（12.5 Hz bin 太粗，三点插值单独误差 0.06–0.08 Hz，不满足 0.05 Hz 指标），
   再在粗估 ±1.5 Hz（钳制到 45–55 Hz）内用精确频率 DFT 幅度做 14 轮三分搜索细化
   （初区间 3 Hz / 1.5^14 ≈ 0.01 Hz，远小于 0.05 Hz 指标，等价亚 bin 插值）。
   超限钳制并置 `WPQ_QUALITY_FREQ_OUT_OF_RANGE`。
3. **精确频率 DFT 求谐波**：在估计 `f1` 的整数倍 `h*f1`（h = 1..50）上做精确频率
   DFT（Goertzel 递推，每样本 1 乘 2 加；输出乘 `exp(-j*w*(N-1))` 去相位因子）。
   Hann 相干增益校正：`|X| = A_rms * sum(w) / sqrt(2)`，故
   `A_rms = |X| * sqrt(2) / sum(w)`。得到每通道：
   - `dc`、`rms`、`fund_mag_rms`（RMS 口径）、`fund_phase_deg`（相对窗起点，度，
     余弦约定 `x[n] = A_rms*sqrt(2)*cos(2π*f*n/fs + phi)`，范围 `(-180, 180]`）；
   - 1..50 次谐波绝对幅值 `harm_mag_rms[h]`（RMS）、相对基波百分比
     `harm_pct[h] = 100*mag_h/mag_1`、相位 `harm_phase_deg[h]`；
   - `thd_pct = 100 * sqrt(sum_{h=2..50} mag_h^2) / mag_1`（只到 50 次）。
4. **三相不平衡**：用基波 RMS 相量（`Z = X * sqrt(2)/sum(w)`，模即 RMS 幅值）
   按对称分量法（`a = e^{j120°}`）：
   - `V0 = (Va + Vb + Vc)/3`
   - `V1 = (Va + a*Vb + a^2*Vc)/3`
   - `V2 = (Va + a^2*Vb + a*Vc)/3`
   - `unbalance_v_pct = |V2|/|V1|*100`，`zero_seq_v_pct = |V0|/|V1|*100`；
   电流 `I0/I1/I2` 同理。`|V1|` 或 `|I1|` 低于额定 1e-6 时对应 `*_valid=false`、
   不平衡度为 0。
5. **零输入 / 无基波口径**：若三相电压去均值交流 RMS 低于额定 1e-6，则
   `f1_valid=false`、置 `WPQ_QUALITY_NO_FUNDAMENTAL`、`f1_hz=0`，所有通道
   `fundamental_valid=false`、`thd_valid=false`、`thd_pct=0`（明确定义为 0 且
   标记 invalid，不产出伪造特征）。
6. **丢样 / 非有限样本**：
   - 序号跳变（`seq > last_seq+1`）或倒退 / 重复（`seq <= last_seq`）计丢样
     `drop_frames`，并把跨过缺口的窗口标记为 invalid：
     `valid=false`、`quality_flags |= WPQ_QUALITY_WINDOW_GAP`，所有特征字段清零
     （不产出冒充特征 / 事件）；缺口滑出窗口后下一窗自动恢复有效。
   - NaN/Inf 帧在入环前拒绝：`rejected_frames++`，不写环、不推进分析；消费该
     序号（避免单帧坏值在下一窗制造伪缺口），不污染状态。
7. **格式化**：`wpq_format_summary` 生成紧凑键值摘要；
   `wpq_format_event_detail` 生成 `<128` 字符事件 detail（`snprintf` 有界、截断安全，
   永远 NUL 终止）。

## IEEE 1159 事件检测与故障录波

- **刷新**：每 128 帧（半周波 @ 50 Hz / 12800 SPS）在满 256 帧后刷新一次；
  每相电压取最近 256 帧（标称一周波）滑动 RMS，`pu = v_rms / v_nominal_rms`。
  检测窗口内存在序号缺口时跳过状态迁移，并把进行中事件标记
  `quality_invalid=true`（不基于坏数据起事件）。
- **阈值与恢复迟滞**（config 可调，默认）：
  - 暂降 sag：`0.1 <= pu < 0.9` 进入；已暂降时 `pu >= 0.92` 才恢复。
  - 暂升 swell：`pu > 1.1` 进入；已暂升时 `pu <= 1.08` 才恢复。
  - 中断 interruption：`pu < 0.1` 进入；`pu >= 0.1` 后按当前值继续判定：
    `pu > 1.1 -> swell`，`pu < 0.9 -> sag`，否则 normal。
  - `0.9 <= pu <= 1.1`（含 0.95 pu）不触发。
- **合并与最严重相**：任一相异常即事件；多相同时异常合并一条。类型按严重度
  升级（interruption > sag > swell，例如 0.05 pu 中断在窗口滑入时先判
  sag、下一刷新升级为 interruption）。暂降 / 中断取事件期内三相最小 pu 的相为
  `worst_phase` 与 `extreme_pu`；暂升取最大 pu。事件进行中可经
  `wpq_active_event` 查询；恢复完成时产出一条完整 `wpq_event_t` 并返回
  `WPQ_PUSH_EVENT`（`wpq_last_event` / `wpq_event_count` 可查）。
- **持续时间与分级**：`start_frame_seq` / `end_frame_seq` 为事件开始 / 结束刷新
  时刻的帧序号，`duration_frames = end - start`，
  `duration_ms = frames*1000/fs`，`duration_cycles = frames*f_nominal/fs`。
  由于半周波刷新与一周波 RMS 滑窗，实测持续时间比物理故障时长多约 0.5 周波
  （在规格 ≤1 周波容差内）。分级：`0.5–30 周波 = instantaneous`、
  `30 周波–3 s = momentary`、`3 s–1 min = temporary`、`>1 min = sustained`；
  `<0.5 周波` 置 `transient=true`、计 `transient_count` 但不输出事件 / alarm。
- **故障录波**：事件起始（检测帧）触发环形捕获，`capture_armed=true`、
  `capture_trigger_seq` 记触发帧序号；连续流通后保留触发前 1024 帧 .. 触发后
  2048 帧（共 3073 帧，全部落在 4096 帧环内），收满触发后 2048 帧时
  `capture_ready=true`。`wpq_capture_get(state, channel, offset)` 按通道与相对
  触发帧的偏移（`-1024 .. +2048`）读取原始样本；越界 / 尚未收到 / 已被新环
  样本覆盖返回 `-1`。策略：**新事件覆盖旧捕获**（重新 arm、`capture_ready` 清零、
  触发元数据指向新事件）；持续流动下更旧样本随 4096 环自然老化，需要长期留存
  时由宿主落盘（本种子提供 opt-in COMTRADE 导出，见下节），本种子不声称持久录波。
  北向只在 alarm detail 报 `capture=1`（表示该事件触发 / armed 了捕获，不是原始
  波形上传）。

## 宿主胶水（ABI v2 native）

- `main` 解析 `--fd`，`edge_app_sdk_create/set_exports/next_frame/dispatch/send_frame`
  与 `iems-demand-control` 同形态。
- 首次 tick resolve 顺序（harness 按同一顺序断言）：
  输入 `WAVE_VA, WAVE_VB, WAVE_VC, WAVE_IA, WAVE_IB, WAVE_IC`，随后发布点
  `app.waveform-pq.thd_v_pct, app.waveform-pq.freq_hz,
  app.waveform-pq.unbalance_v_pct, app.waveform-pq.event_code`。
- `stream_pull` 循环（args `{"after_cursor":N,"limit":64}`，真 host limit ≤ 64），
  直到 `records` 为空。每条 record
  `{cursor, handle, ts_ms, sample{value{float}, quality}}`：
  - **cursor** 逐条唯一单调递增（1..N），不复用；
  - 同一帧的六条通道 record 靠相同 `ts_ms` 组帧（harness 用 `ts_ms = 帧序号`
    作演示口径；真机 `ts_ms` 为采样时刻）。app 按 `ts_ms` 组帧后把
    `seq = ts_ms` 交给核，缺一帧时 `ts_ms` 跳 2、核据此在窗口标记 gap；缺通道 /
    非 good quality / 非有限值帧计数丢弃、不阻塞；
  - `after_cursor` = 已见最大 cursor（含未知 handle / 解析坏的 record，防无进展
    死循环；drain 每批若非空但 `after_cursor` 未前进则计数并停止）；
    `stream_ack {"cursor":last}` = 已处理最大 cursor（仅当前进时发送）；
  - 批量边界切开的帧留在 pending，下一批续传同 `ts_ms` 补齐，不重送；流结束时
    残余半帧计数丢弃（`app_dropped_frames`）。

  解析用 cJSON（宿主胶水有界分配），解析失败只计数（`app_parse_errors`）不崩。
- 每完成一个有效分析窗：依次发布 4 个浮点特征（quality="good"）并 log 一行摘要：
  - `thd_v_pct` = 三相电压 THD 最大值（最差相口径；harness tick1 Va 含 5 次 10%
    即 10%）；`freq_hz = f1_hz`；`unbalance_v_pct = |V2|/|V1|*100`；
    `event_code` = 最近完成事件类型（0 none / 1 sag / 2 swell / 3 interruption）。
  - log：`waveform-pq <wpq_format_summary> event_code=<n>`。
  - invalid 窗只 log warn，不 publish。
- 事件完成：`alarm_raise`，`code="waveform_pq_event"`，
  `severity = interruption ? "critical" : "warn"`，`detail` 由
  `wpq_format_event_detail` 生成且 `<128` 字符（主机 `handle_alarm_raise` 上限），
  形如
  `type=sag phase=A extreme_pu=0.500 duration_ms=130.0 duration_cycles=6.50 category=instantaneous capture=1`
  （实测 105 字符；中断最长 110 字符）。
- 每 tick 末：drain（每批后若输出队列 >64 先 emit 刷出）→ emit（publish/log/
  alarm；队列满丢项计 `app_dropped_outputs`，tick 末 log warn 一行）→
  `stream_ack {"cursor":last_processed}`（仅当 cursor 前进时）。
- `manifest.json` 能力：`tags.read` 声明 6 个 `WAVE_*`，`points.publish` 声明 4 个
  发布点，`log: true`，并使用既有 manifest 词汇 `stream.read` 与 `alarms.emit`
  （`alarms.emit` 带 `reason`），未自创字段。

## 共享内存热路径

`waveform_shm.h` / `waveform_shm.c` 补上全速率生产接入的传输无关热路径
（只依赖 `pipe_msg.h` 的 64B `stream_event_t`、纯核和 libc/libm；不依赖
`shmring.h` / uv / SDK，无堆、无可变全局）。一帧一槽，使用**专用 waveform 环**，
不进 datahub 标量环；`type = PIPEMSG_TYPE_BATCH` 让 `stream_event_from_msg()`
拒绝将其转成标量控制面事件，`tag_id = 0x57505131`（`'WPQ1'`）。

### 帧布局 v1（`stream_event_t` 64B）

| 偏移 | 大小 | 字段 | 值 |
| --- | --- | --- | --- |
| 0..7 | 8 | `ts` | 采样时刻 ns（生产者给） |
| 8..11 | 4 | `tag_id` | `WPQ_SHM_TAG_ID` = `0x57505131`（`'WPQ1'`） |
| 12..15 | 4 | `device_id` | 透传 |
| 16..17 | 2 | `type` | `PIPEMSG_TYPE_BATCH`（防误入标量控制面） |
| 18..19 | 2 | `state` | `WPQ_SHM_LAYOUT_VERSION` = 1 |
| 20..23 | 4 | `drop_reason` | CRC32（见下） |
| 24 | 1 | `quality` | 0=good / 1=bad / 2=uncertain（与 app-host slice 口径一致；消费端只喂 good） |
| 25..31 | 7 | `attr` | 未用，置 0，不入 CRC |
| 32..39 | 8 | payload `seq` | 帧序号 u64（本机小端） |
| 40..63 | 24 | payload `samples` | `float[6]` Va,Vb,Vc,Ia,Ib,Ic（与 `wpq_push` 顺序一致；跨 payload 与 `_res`，正好填满 64B 槽） |

- 编解码全部 `memcpy` 读写（不做别名强转），偏移由 `_Static_assert` 钉死。
- `wpq_shm_encode(out, seq, ts_ns, device_id, quality, samples)` 先 `memset 0`；
  NULL / 任一样本非有限 / `quality > 2` 返回 -1。
- `wpq_shm_decode` 校验顺序固定：magic（`tag_id`）→ version（`type`+`state`）→
  CRC → quality（必须为 0）→ 样本有限；返回 `WPQ_SHM_OK` 或负错误码
  `WPQ_SHM_ERR_MAGIC/_VERSION/_CRC/_QUALITY/_NONFINITE`，出参可为 NULL（仅校验）。
- **CRC32**：IEEE 802.3（反射，poly `0xEDB88320`，init/final xor `0xFFFFFFFF`，
  `static const` 256 项表）按字段逐个喂入 `tag_id,type,state,ts,device_id,quality,seq,
  samples 原始字节`；`attr` 与 `drop_reason` 自身不入 CRC。整数按本机小端序列化，
  **只适用于同机共享内存**（跨机/大端不在 v1 范围）。
- **CRC 是篡改/损坏检测，不是认证**：同机共享内存是信任边界，任何能映射该环的
  写者都能重算 CRC；不得用于验证不可信主机/网络数据。

### 消费者泵与背压

- `wpq_shm_consumer_init` / `wpq_shm_pump(consumer, read_fn, ctx, max_frames)`：
  传输无关回调 `read_fn` 与 `shm_ring_read` 同语义（返回 >=0 为本次跳过的
  dropped 数，-1 为空）；`max_frames` 为单轮读取上限（0 不读返回 0，背压有界），
  返回本轮成功喂入核的帧数，参数非法 -1。
- 拒绝帧按原因计数（`rejected_magic/_version/_crc/_quality/_nonfinite`）后继续
  下一槽、不阻塞；被环覆盖跳过的帧累加 `ring_dropped`；`wpq_push` 返回
  `WINDOW` 时 `windows++`（`features.valid=false` 时 `windows_invalid++`）并回调
  `on_window`，`EVENT` 时 `events++` 并回调 `on_event`。
- **单生产者 / 单消费者**假设：一个采样生产者写专用环，一个消费者泵读；
  shmring 自身支持多生产者但本路径不依赖该能力。
- **背压语义**：环满时覆盖最旧槽（生产者不阻塞），读端用 `shm_ring_read` 的
  skip/drop 计数推进；被覆盖的 seq 在核内形成序号缺口，跨缺口的分析窗
  `valid=false` + `WPQ_QUALITY_WINDOW_GAP`、特征清零（**不产假特征**），
  缺口滑出窗口后下一满窗自动恢复。
- **容量账**：`wpq_shm_slots_for_ms(ms)` 返回覆盖 `ms` 毫秒 @12800 SPS 的最小
  2 的幂槽数，钳制 `[64, 65536]`。shmring layout v4 每槽 88 B（64 B 槽 +
  8 B seqlock + 16 B skip 范围）+ 64 B 头：
  - 4096 槽 = 320 ms = 360,512 B（约 352 KiB / 360 KB 十进制）
  - 16384 槽 = 1.28 s = 1,441,856 B（约 1.38 MiB）
  - 缓冲是进程间共享映射，不是堆分配；帧槽本身 64 B，超出 `stream_event_t`
    的 32B payload 使用尾部 `_res` 存放 24B 样本。

### 热路径实测（x86 CI 主机口径）

`tests/test_waveform_shm_hotpath.c` 的 bench：预生成 128000 帧（10 s @12.8 kSPS，
50 Hz 三相 220 V/5 A + Va 5 次 10%），16384 槽真 shmring，每写 1024 帧 pump
一次，计时覆盖 `wpq_shm_encode + shm_ring_write + shm_ring_read +
wpq_shm_decode + wpq_push`（含每 1024 帧一次的完整分析）：

- 本机 Release 构建实测（`-O2/-O3` 优化）：wall 约 399–414 ms，约
  **309k–321k 帧/s**，**3.12–3.23 µs/帧**，**3.19–3.31 ms/窗**（125 窗），
  按 12.8 kfps 折算单核约 **4.0%–4.1%**；`-O0` Debug 构建典型约 150k 帧/s
  （6.5–6.7 µs/帧、约 8.4%）。每个 `shm_ring_write` 含一次 eventfd 唤醒写
  系统调用，占相当比例；pump 不再每帧清零 ~4 KiB `wpq_features_t`
  （`wpq_push` 仅在产窗时填充并自行清零）。
- 测试断言 `帧/s > 128000`（10× 实时余量，x86 CI Release 口径）仅作防退化
  上界，不是性能宣称；`EDGE_SANITIZER_BUILD`（ASAN/TSAN/UBSAN）或未优化
  （`-O0`，无 `__OPTIMIZE__`）构建下仅保留 1× 实时（`> 12800`）下界，避免
  插桩/调度噪声导致假红。本机 ASAN Release 实测约 145k–155k 帧/s；`-O0`
  典型约 150k 帧/s，但受主机负载影响会波动。
- **RK3588 实测留 Batch L**，上述数字仅 x86 CI 主机口径。

### 验证入口

- 独立假环测试（无 cmocka）：`catalog/seeds/waveform-pq/waveform_shm_test.c`
  覆盖位精确编解码（-0.0/1e-30/-311.0）、端到端 THD、seq 缺口 invalid+恢复、
  64 槽环背压覆盖、逐项篡改负向（翻样本位/tag/state/quality=1/NaN+合法 CRC）、
  `max_frames` 有界/空环/max=0、`slots_for_ms` 容量账。
- 真 shmring 测试：`tests/test_waveform_shm_hotpath.c`（ctest 名
  `test_waveform_shm_hotpath`）覆盖真环端到端 THD、`fork` 跨进程生产
  （`shmring_init_from_fd`）、64 槽真环背压（500 帧覆盖最旧，`ring_dropped=448`、
  `hdr.drop_count=448`）、混入被翻 bit 帧的篡改负向（CRC 拒 + seq 缺口 invalid）、
  128000 帧 bench 与空环 pump。

## 特征压缩比（一笔账）

- 原始波形：`6 ch × 12800 SPS × 4 B = 307,200 B/s`。
- 北向：每 80 ms 窗发布 4 个特征点（JSON 线格式化约 100–160 B/点），加一行摘要
  log（约 110 B），保守合计约 600 B / 80 ms ≈ **7.5 KB/s**（若只计二进制约
  20 B/窗 ≈ 0.25 KB/s）→ 相对原始波形压缩约 **40×（JSON 线格式化保守）**；
  若按实际特征值 4 个 float + detail 计算约 **120×**。环内保留原始 4096 帧
  （96 KiB）仅用于本机 80 ms 分析 / 3072 帧故障捕获，不上传。

## 诚实边界

- **传输面速率**：JSON `stream_pull`（limit ≤ 64 record/批）是控制面速率演示 /
  小流量接线，不是 12.8 kSPS × 6 ch = 76.8 k record/s 的全速率生产接入。
  **全速率共享内存热路径已落地**（`waveform_shm.{h,c}`：专用 waveform ring
  64B 帧布局 + CRC + 覆盖最旧背压 + 消费者泵），由 catalog gcc-run 假环测试与
  ctest `test_waveform_shm_hotpath`（真 shmring、fork 跨进程、篡改/背压、x86
  bench）验证；**真机 ADC/DMA 驱动接入、`stream_pull_slice` 宿主接线与 RK3588
  实测数字未做**（留 Batch L），本种子不声称 JSON 面能扛全速率。算法核与
  宿主接线解耦，更换传输面不改核。
- `entry_sha256` 为占位（64 个 0），打包 / 签名时填充；种子不进 product 闭包。
- 测试是 x86_64 合成信号手算对账（THD / 谐波 / 频偏 / 相位 / 不平衡 / 事件 /
  录波 / DC / 噪声 / 丢样 / 方波 / 全零 / NaN / bench），不是真机台架，也不声称
  IEC 61000-4-30 合规认证；事件持续时间按半周波刷新口径有 ~0.5 周波量化误差；
  频率估计假设单一主导基波（45–55 Hz）；一周波 RMS 使用标称 256 样本而非自适应
  周期；故障录波为环内保留（新事件覆盖旧事件，长期留存需宿主落盘；本种子的
  opt-in COMTRADE 导出只写单条记录，不做保留策略 / 轮转）。
- 共享内存热路径的 CRC32 只做同机 shm 信任边界内的损坏/篡改检测（非认证，无
  密钥、可被能映射该环的写者重算）；帧布局 v1 是本机小端同机口径，不做跨机
  端序/异构主机兼容；bench 的 `帧/s > 128000` 是防退化上界，非性能承诺。
- bench（100 窗）两档实测（本机 x86_64，见测试输出 `µs/窗`）：
  - `-O0`（catalog `gcc-run` 同款无优化构建）：约 5.0 ms/窗（空载；
    并发构建负载下约 7.1 ms/窗）；
  - `-O2`：约 1.5 ms/窗（负载下约 1.7 ms/窗）。

  测试内上界为 `<40 ms/窗`（半个 80 ms 窗周期），是防退化上界而非性能宣称；
  更换主机或编译器后以测试输出的实测值为准。

## COMTRADE（IEEE C37.111-1999）录波导出与落盘

- **选型理由（COMTRADE vs 分段环存）**：COMTRADE 是继电保护 / 故障录波工具
  互认的标准交换格式（CFG 文本 + DAT 二进制），现场可直接用第三方分析软件
  打开；分段环存（按时间段切分私有文件）本质是本机保留策略，不是标准格式，
  需要自定义解析器且可读性依赖实现。先落标准 COMTRADE 单条记录；分段环存 /
  保留策略 / 轮转可在宿主层后叠，不进入本导出模块。
- **文件格式**：`waveform_comtrade.h` / `waveform_comtrade.c` 流式写出 15 行
  CFG（**CRLF** 行尾，符合标准习惯）+ BINARY DAT：
  - CFG 行 1 `station,device_id,1999`；行 2 `6,6A,0D`（6 模拟通道、0 数字
    通道）；行 3–8 为 `Va/Vb/Vc`（单位 V，`a=0.02`，primary/secondary
    `220,220`）与 `Ia/Ib/Ic`（单位 A，`a=0.001`，`5,5`），第 4 字段 `ccbm`
    为空，`b=0, skew=0, min=-32767, max=32767, PS=S`；行 9 额定频率 `50`；
    行 10 `1`（nrates）；行 11 `fs,frame_count`（如 `12800,3073`，整数 fs 打
    整数）；行 12/13 `dd/mm/yyyy,hh:mm:ss.ssssss`（UTC，由 `epoch_us` 手算
    民用日期，不依赖 `localtime`），trigger 时间 = start +
    `trigger_offset_frames / fs`；行 14 `BINARY`；行 15 `1`（timemult）。
  - DAT 每帧 20 字节小端：`uint32` 样本号（1 起）、`uint32` 相对 start 的
    微秒时间戳（`round(idx * 1e6 / fs)` 最近整数，12800 时 idx=8 => 625）、
    `int16 x6` 通道计数。`a` 固定打印 `0.02` / `0.001`（不用科学计数法，可
    精确回读）。
- **量程 / 分辨率 / 饱和语义**：
  - 电压 `a=0.02 V/count` => 满量程 `±32767*0.02 = ±655.34 V` 峰值，约为
    220 Vrms 峰值（311.13 V）的 2.1 倍（暂升 / 谐波余量），分辨率 20 mV。
  - 电流 `a=0.001 A/count` => 满量程 `±32767*0.001 = ±32.767 A` 峰值，约为
    5 Arms 峰值（7.07 A）的 4.6 倍，分辨率 1 mA。
  - 计数 = `round_half_away_from_zero(value/a)`（对来自 float 的十进制半值点
    如 `-0.03` 做 1e-6 count 吸附，使 `-0.03/0.02 = -1.5` 远离零取整为 -2，
    重建误差仍 `<= a/2 + 1e-6*a`），钳制到 `±32767`；每个被钳制的通道样本
    计入 `saturated_samples`。非有限样本（NaN/Inf）为 `ERR_SOURCE` fail-closed，
    不写该帧及其后帧。
- **零堆 / 有界栈**：无动态分配；CFG 单行缓冲 `<=256 B`、DAT 帧缓冲 20 B、
  路径缓冲 `<=1024 B`，逐帧流式编码（不缓存整条记录）。捕获导出固定
  `frame_count=3073`（-1024..+2048）、`trigger_offset=1024`、
  `start_epoch_us = trigger_epoch_us - round(1024*1e6/fs)`（12800 为 -80 ms），
  逐帧经 `wpq_capture_get` 读取；`wpq_capture_ready` 不成立或任一帧读取失败
  （环已被覆盖 / 未收到 / 越界）直接 `ERR_SOURCE` fail-closed，不产出半截记录。
- **落盘原子性与不覆写**（`wct_export_capture_file` / `wct_export_file`）：
  1. 校验 `base`：非空、仅 `[A-Za-z0-9._-]`、不以 `.` 开头、无 `..`；`dir` +
     `base` + 后缀长度有界（`WCT_PATH_MAX=1024`），不合法直接 `ERR_ARG`，不创建
     任何文件。
  2. `O_CREAT|O_EXCL|O_WRONLY, 0644` 创建 `<base>.dat.tmp` 与 `<base>.cfg.tmp`；
     全写 + `fsync`（短写 / `ENOSPC` 等文件 API syscall 失败为 `ERR_IO`，调用方
     内存 sink 回调返回非 0 为 `ERR_SINK`，出错时已写字节须由调用方丢弃）。
  3. 先 `link(tmp, final)` 发布 `.dat`，再发布 `.cfg`（**CFG 是提交标记**）；
     `final` 已存在时 `link` 返回 `EEXIST` => `ERR_EXISTS`，**绝不覆盖既有
     文件**（已存在内容保持不变）。
  4. `unlink` 两个 tmp 后 `fsync` 目录。任一步失败：删除本次全部 tmp 与本次
     已发布的 `.dat`（CFG 未发布前；CFG 发布后失败则连本次 `.dat/.cfg` 一并
     回滚），既有文件不动，不留半成品。
  - 状态码：`WCT_OK` / `WCT_ERR_ARG` / `WCT_ERR_SOURCE` / `WCT_ERR_SINK` /
    `WCT_ERR_EXISTS` / `WCT_ERR_IO`。
  - 配置 fail-closed：`fs_hz`/`f_nominal_hz` 有限且 >0、`frame_count`
    `1..1048576`、`trigger_offset_frames < frame_count`、station/device 非空且
    不含逗号 / CR / LF / 不可打印字符、`start_epoch_us` 在 1970..2100 年、
    相对 DAT 时间戳可放入 `uint32` 微秒。
- **opt-in 落盘与诚实边界**：
  - 环境变量 `WAVEFORM_PQ_COMTRADE_DIR` 未设（或空）= **完全不写文件**，默认
    行为与旧版一致；设置后在 `capture_ready` 首次成立时对当前 trigger_seq
    尝试导出一次，文件名 `waveform-<trigger_seq>.dat/.cfg`，成功 / 失败各
    `log` 一行；失败不崩、同一 trigger 不重试（不产生重试风暴）。harness 不设
    该环境变量，因此既有宿主断言不变。
  - `manifest.json` 未新增 / 自创 storage capability 词汇（能力表不含存储
    权限项）；`limits.storage_kb` 由 16 调整为 **128**：一条记录 DAT
    `3073*20 = 61460 B` + CFG 约 368 B（约 60.4 KiB），16 KiB 装不下；128 KiB
    约可容纳两条。沙箱真机落盘路径需宿主授予（如宿主 data_dir 配额的落点），
    本种子只接受显式环境变量指定的目录。
  - **trigger 时间近似**：app 用导出当刻 `clock_gettime(CLOCK_REALTIME)` 减去
    触发后窗口时长（2048 帧 / fs，12800 时为 160 ms）作为 `trigger_epoch_us`；
    残差为 tick 调度与导出耗时量级。真机应由采样时钟（或 host 提供的帧时间戳）
    给 `trigger_epoch_us`，本种子不声称微秒级触发对时。
  - 只导出当前这一条捕获；不做保留策略 / 轮转 / 清理 / 多记录索引；新事件仍按
    原语义覆盖旧捕获。格式是 **1999 版**（非 2013），无数字通道、无 CFF/INF
    伴随文件、无时标通道、无 2013 的 time_code / 采样率扩展。

## 共享内存 → COMTRADE 导出（SHM meta 透传）

`waveform_shm_comtrade.{h,c}` 把共享内存消费者的触发帧元数据接到 COMTRADE
导出（不耦合进 `waveform_shm.h` 热路径头文件；零堆、无可变全局，只调用
`wct_export_capture_file` 原子落盘）。

- **meta 透传**：`wpq_shm_frame_meta_t {seq, ts_ns, device_id}` 来自每帧 64B
  槽的 `seq / ts / device_id`。接受帧后更新 `consumer.last_frame`（`have_last_frame`），
  窗口 / 事件回调除旧的 `on_window/on_event` 外新增 `on_window_meta/on_event_meta`
  （`wpq_shm_consumer_set_meta_callbacks` 设置，`consumer_init` 清空；顺序为先旧
  回调后 meta 回调；meta 为完成该窗 / 事件的那一帧）。`last_frame` 在回调前更新。
  getter `wpq_shm_consumer_last_frame` / `..._capture_trigger` 在无有效值或参数
  NULL 时返回 -1 且不写 `out`。
- **消费者一致性门**（在 decode 通过之后、`wpq_push` 之前，先 device 后 ts）：
  - **单设备绑定**：首帧被核接受后绑定 `device_id`；后续异设备帧计入
    `rejected_device_mismatch` 并跳过；换设备或对核 `wpq_init/wpq_reset` 后须重新
    `wpq_shm_consumer_init`。
  - **ts 严格递增**：`ts_ns <= last_frame.ts_ns`（含等值）计入
    `rejected_ts_rollback` 并跳过；不同采样时刻不得共用 ts。
  - 拒绝帧不进核、不更新 `last_frame / capture_trigger / 绑定`、不触发回调；
    其 `seq` 在核内形成与 CRC 拒绝同口径的缺口（受影响窗口 invalid，不产假特征）。
  - `capture_trigger` meta 只在 `wpq_push` 接受该帧且
    `capture_armed && capture_trigger_seq == seq && capture_trigger_index ==
    push 前 frame_count` 时提交（重触发覆盖；index 判定防重复 seq 后帧误覆盖）。
- **导出契约**（`wpq_shm_export_capture_comtrade(consumer, dir, base, station,
  result)`，返回 `WCT_*` 码）：`consumer/core` 为 NULL、`!capture_ready`、
  `!have_capture_trigger`、`capture_trigger.seq != wpq_capture_trigger_seq(core)`、
  绑定 device 与触发帧 device 不一致均 `WCT_ERR_SOURCE` 且不建任何文件；
  `dir/base/station` NULL/空（或 base/station 非法）返回 `WCT_ERR_ARG` 不建文件。
  - CFG 行 1 `device_id` 字段 = 触发帧 `device_id` 的十进制 `"%u"`（有界栈缓冲）。
  - `trigger_epoch_us = capture_trigger.ts_ns / 1000`（**亚微秒截断**，向下取整：
    触发帧的 `ts_ns % 1000` 纳秒余数被丢弃；12800 SPS 的 78125 ns 采样间隔即
    78.125 µs，截断后为 78 µs）；
    `start_epoch_us = trigger_epoch_us - 80000`，CFG trigger 行解析回该值。
  - `ts_ns` 必须为 Unix epoch 纳秒；胶水层把触发 epoch 限制在
    `2000-01-01T00:00:00Z .. 2100-01-01T00:00:00Z`（与 DCU 698 epoch 下限同口径），
    相对时间戳（如 `(seq-1)*78125` 落在 1970 年）以及溢出 / 越界值直接
    `WCT_ERR_ARG`，不建文件；不修改既有 `waveform_comtrade` 校验范围。
  - **边界**：不校验 `ts_ns` 与 `seq` 的速率精确关系（`ts_ns(seq) - ts_ns(seq-1)`
    不必等于 78125 ns；生产者时钟抖动、gap 与回退/重复策略由上式约束）；DAT
    相对时间戳仍由 `fs` 合成（既有口径），不来自逐帧元数据。
- 测试：`tests/test_waveform_shm_comtrade_e2e.c`（ctest
  `test_waveform_shm_comtrade_e2e` 与 catalog gcc-run）覆盖正向（epoch
  2027-01-02T03:04:05.123456Z、device 424242、8 正常 + 6 Va 0.5pu sag + 4 恢复、
  分块 encode→假环→pump、meta 对账、CFG 行 1/trigger/start/DAT 61460B/无 tmp/
  不覆写）与负向（sag 段 CRC 翻位、device 不一致、ts 等值回退、相对 ts、篡改
  capture_trigger meta / 参数与未就绪 fail-closed），断言计数与目录零残留。
  `waveform_shm_test.c` 另补单元：meta 透传、首帧绑定、首帧被拒不解绑 / 不绑定、
  单帧 device 不一致与 ts 等值/回退拒绝后同设备正 ts 帧仍可接受。

## 验证

```sh
# 纯核 + 测试（-Werror，打印手算对账证据与 bench）
gcc -std=c11 -Wall -Wextra -Werror \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_pq_test.c -lm -o /tmp/wpqt && /tmp/wpqt
# COMTRADE 导出 + 独立解析回读 + 原子落盘/负向用例
gcc -std=c11 -Wall -Wextra -Werror -I catalog/seeds/waveform-pq \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_comtrade.c \
  tests/test_waveform_comtrade.c -lm -o /tmp/wct && /tmp/wct
# ASAN + UBSAN
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_pq_test.c -lm -o /tmp/wpqt_asan && /tmp/wpqt_asan
# 共享内存热路径假环测试（gcc-run 同款；含位精确 codec/THD/缺口/背压/篡改/容量）
gcc -std=c11 -Wall -Wextra -Werror -I components/edge_core/include \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_shm.c \
  catalog/seeds/waveform-pq/waveform_shm_test.c -lm -o /tmp/wpq_shmt && /tmp/wpq_shmt
# 共享内存假环测试 ASAN + UBSAN
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  -I components/edge_core/include \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_shm.c \
  catalog/seeds/waveform-pq/waveform_shm_test.c -lm -o /tmp/wpq_shmt_asan && /tmp/wpq_shmt_asan
# 共享内存 → COMTRADE 端到端（gcc-run；meta 透传/绑定/回退/epoch/负向）
gcc -std=c11 -Wall -Wextra -Werror \
  -I catalog/seeds/waveform-pq -I components/edge_core/include \
  catalog/seeds/waveform-pq/waveform_pq.c \
  catalog/seeds/waveform-pq/waveform_shm.c \
  catalog/seeds/waveform-pq/waveform_comtrade.c \
  catalog/seeds/waveform-pq/waveform_shm_comtrade.c \
  tests/test_waveform_shm_comtrade_e2e.c -lm -o /tmp/wpq_shm_ct_e2e && /tmp/wpq_shm_ct_e2e
# 真 shmring 热路径 ctest（跨进程/背压/篡改/bench）
ctest --test-dir build -R '^test_waveform_shm_hotpath$' --output-on-failure
# SHM→COMTRADE e2e ctest
ctest --test-dir build -R '^test_waveform_shm_comtrade_e2e$' --output-on-failure
# catalog 全量（16 种子，含 eapp-host-run）
python3 catalog/check_catalog.py
# 单独 harness 场景
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'waveform-pq'))"
```
