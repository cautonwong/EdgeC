# mfg-oee-vibration-pack（制造业 OEE + 振动预测维护种子 .eapp）

制造业产线 OEE（设备综合效率）与振动预测维护监测种子
（native，ABI v2）：纯 C11 决策核 + ABI v2 宿主胶水 + 手算对账测试 +
两份异构 `UNCHECKED` OPC-UA 设备映射 Profile + canonical 点位映射。
输出仅为监测/告警建议点位，不直控设备。

## 边界诚实声明（重要）

- **L2_SIM_E2E，非真机**：`verification_level: "L2_SIM_E2E"`。没有
  真实 CNC 机床、PLC 网关、振动传感器或 OPC-UA 服务器台架；证据仅为
  手算对账测试 + fake-host 仿真场景。不声称 L3_HARDWARE 真机证据。
- **OPC-UA codec 属 Wave B，未合入**：`protocols: ["opc-ua"]`，
  `dependencies` 声明 `opcua-codec (Wave B, not yet merged); sim point
  injection only`。本包不解析 OPC-UA 帧、不建会话；输入全部是 sim
  点位注入，决策核只吃点位结构体，与协议层解耦。
- **Profile UNCHECKED**：两份 Profile 与 `config/edge_point_mapping.yaml`
  的 OPC-UA NodeId 是示例占位，`address.addr/reg_type/count` 是
  `edge_point_mapping` 公共 schema 要求的 UNCHECKED 占位字段；无真机
  证据，上站按厂商手册与现场 browse 结果填写。
- **不做安全/控制闭环**：输出只发布 OEE、振动特征、告警枚举与有效性，
  不输出任何设备控制/停机/联锁命令，不接入安全仪表系统或保护回路。
  维护建议由人工/上层系统决定。
- **OEE 为累计量快照口径**：输入是累计计数快照（见下），不是 dt
  增量积分；班次/复位由上游累计量清零体现（清零会造成计数倒退被
  fail-closed 拒绝，需要新开 state 或宿主机在换班边界重置）。
- **振动特征是合成 tik 样本窗统计**：默认窗口 4（上限 256，可配），
  按 tick 每 tick 一个样本喂入；特征为 RMS、超额峭度、峰值因子，
  不是 FFT/包络解调/阶次分析，也不做轴承故障频率诊断。
- **`entry_sha256` 占位**：64 个 0，打包/签名时填充。
- **不进 products 闭包**：种子独立于 `products/`，不进任何产品二进制。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：制造业产线 OEE（可用率/性能/质量/OEE）与振动预测维护监测：累计计数快照 OEE 计算、合成振动样本窗 RMS/超额峭度/峰值因子、迟滞+连续确认维护告警与 fail-closed 有效性输出。
- 不支持：不做设备控制/停机/联锁闭环，不接安全仪表或保护回路；不做 FFT/包络解调/阶次分析或轴承故障频率诊断；不含 OPC-UA 编解码/会话（codec 属 Wave B 未合），不写设备。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 7 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED OPC-UA 模板、Wave B 的 `opcua-codec`（未合入，输入为 sim 点位注入）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `mfg-oee-vibration-pack`；未真机，profiles 与 canonical 映射为 UNCHECKED 模板，未接真实 CNC/PLC/传感器。

## 输入点位（`tags.read`，每 tick 全读 7 个不短路）

| 点位 | 含义 | 单位 / 约束 |
| --- | --- | --- |
| `PLANNED_TIME_S` | 累计计划生产时间 | s，>=0 |
| `RUN_TIME_S` | 累计运行时间 | s，>=0 且 <= `PLANNED_TIME_S` |
| `IDEAL_CYCLE_S` | 理想节拍（单件理论周期） | s，>=0 |
| `TOTAL_COUNT` | 累计总产量 | 件，>=0 |
| `GOOD_COUNT` | 累计良品数 | 件，0..=`TOTAL_COUNT` |
| `VIB_SAMPLE` | 本 tick 振动采样 | abs <= `max_abs_sample`（默认 1000） |
| `DATA_AGE_S` | 样本年龄 | s，0..=`max_age_s` |

累计量比较（计划/运行/总产/良品）不得倒退：相对 state 中上一次有效
tick 的累计值严格变小即 `counter_rollback` fail-closed。所有数值必须
有限（NaN/Inf 拒绝）；`quality` 非 `good` 或宿主读失败 → `quality_bad`。

## 输出点位（`points.publish`，9 个）

| 点位 | 含义 |
| --- | --- |
| `app.mfg-oee-vibration-pack.availability` | 可用率 = `RUN_TIME_S / PLANNED_TIME_S`；分母为 0 或无效时 `-1` |
| `app.mfg-oee-vibration-pack.performance` | 性能 = `IDEAL_CYCLE_S * TOTAL_COUNT / RUN_TIME_S`，钳制 `<= 1`；分母为 0 或无效时 `-1` |
| `app.mfg-oee-vibration-pack.quality` | 质量 = `GOOD_COUNT / TOTAL_COUNT`；分母为 0 或无效时 `-1` |
| `app.mfg-oee-vibration-pack.oee` | OEE = 可用率 × 性能 × 质量；任一因子 `-1` 或无效时 `-1` |
| `app.mfg-oee-vibration-pack.vib_rms` | 窗口 RMS = `sqrt(mean(x^2))`；无效/窗口不足时 `-1` |
| `app.mfg-oee-vibration-pack.vib_kurtosis` | **超额峭度**（excess kurtosis，总体四阶中心矩/二阶矩² - 3；高斯 0、正弦 -1.5）；方差为 0 的退化窗或无效时 `-1` |
| `app.mfg-oee-vibration-pack.vib_crest_factor` | 峰值因子 = `max|x| / RMS`；无效时 `-1` |
| `app.mfg-oee-vibration-pack.maint_alarm` | 0=normal, 1=alarm, 2=data_invalid |
| `app.mfg-oee-vibration-pack.valid` | 1=本 tick 有效，0=fail-closed |

> 口径说明：`valid` 表示输入数据与特征计算整体有效。零分母时对应
> 因子输出 `-1` 哨兵（不除零、不 NaN），`oee=-1`，`oee_valid` 在决策
> 结构体中为 false（分级），但输入本身有效时 `valid` 仍为 1，日志
> `reason=oee_incomplete`。振动窗口不足/全零能量、或任一输入校验失败
> 属于 fail-closed：全部数值输出 `-1`、`maint_alarm=data_invalid`、
> `valid=0`。
>
> `performance` 钳制：原始值 `> 1` 时输出 `1.0`（决策结构体
> `performance_clamped=true`，日志 `perf_clamped=1`），钳制后
> `oee` 用钳制值计算；原始值超过双精度范围也按 `> 1` 钳制。

每 tick 一行日志，含 `mfg-oee-vibration-pack` 与符号名
`maint_alarm=`/`reason=`/`valid=`（本包无 mode 点位，默认无 `mode=`）。

## 算法

1. **校验（fail-closed）**：config 合法（阈值不倒挂等）→ state 已
   `mfg_state_init` 且环窗/计数完整 → 输入 signed quality/有限/范围/
   `GOOD<=TOTAL`/`RUN<=PLANNED`/样本界/年龄/累计量不倒退。任一项失败
   返回 `valid=0`、全部数值 `-1`、`maint_alarm=data_invalid`，
   `next_state` 与输入前 state 完全相同（不推进环窗、不改累计基线、
   不改告警状态与确认计数）。
2. **提交**：校验通过后把 `VIB_SAMPLE` 写入 caller-allocated 环形
   缓冲（上限 `MFG_VIB_WINDOW_MAX=256`，默认窗口长度 4，可配 4..256），
   并更新累计量基线。
3. **振动特征**：取环窗内最后 `min(count, vib_window_size)` 个样本
   （< 4 或 RMS=0 → `vib_warmup` fail-closed，但样本与累计量已写入
   以便窗口继续填充）。`rms = sqrt(sum(x²)/n)`；`crest =
   max|x|/rms`；`kurtosis = (sum((x-μ)⁴)/n) / (sum((x-μ)²)/n)² - 3`
   （总体矩；方差为 0 时峭度输出 `-1` 哨兵，RMS/峰值因子仍有效）。
4. **OEE**：按上表公式；分母为 0 → 该因子 `-1`，`oee` 仅在三因子都
   非负时计算。
5. **维护告警迟滞 + 连续 N 窗确认**（参照 `components/calibration`
   的 high 侧 `high - hysteresis` 释放思路，核内自实现保持零依赖）：
   - 进入：`rms >= maint_high_rms` 连续 `confirm_windows` 个有效窗口；
   - 释放阈值：`release = maint_low_rms + maint_hysteresis_band`，
     `rms <= release` 连续 `confirm_windows` 个有效窗口才清除；
   - 条件中断即重置对应确认计数（类似 debounce 中断重置）；
   - 数据无效（fail-closed）时输出 `data_invalid`，**告警状态、确认
     计数与窗口保持不变**，不误清告警。

### 手算对账示例（默认配置：high 5、low 1、band 1→release 2、confirm 2、window 4）

- **正常 OEE**：`PLANNED=3600, RUN=3000, IDEAL_CYCLE=0.8, TOTAL=3000,
  GOOD=2970` →
  可用率 `3000/3600 = 5/6 ≈ 0.833333`；
  性能 `0.8*3000/3000 = 0.8`；
  质量 `2970/3000 = 0.99`；
  OEE `(5/6)*0.8*0.99 = 2/3*0.99 = 0.66`。
- **性能钳制**：`PLANNED=7200, RUN=6600, IDEAL_CYCLE=0.8, TOTAL=9000,
  GOOD=8910` → 可用率 `6600/7200 = 11/12`；
  原始性能 `0.8*9000/6600 = 12/11 > 1` → 钳制 `1.0`；
  质量 `0.99`；OEE `11/12*1.0*0.99 = 0.9075`。
- **零分母**：`PLANNED=0, RUN=0, TOTAL=0, GOOD=0` → 三个因子均 `-1`，
  OEE `-1`，`oee_valid=false`，输入有效时 `valid=1`。
- **正弦解析**：256 点一周期 `x[n]=2*sin(2πn/256)` →
  RMS `= A/√2 = √2 ≈ 1.414214`，峰值因子 `= √2 ≈ 1.414214`，
  超额峭度 `= -1.5`（测试容差 RMS/crest `1e-3`、峭度 `1e-2`）。
- **含脉冲解析**：256 点中一个 `100`、其余 255 个 `0` →
  RMS `= 100/16 = 6.25`，峰值因子 `= 100/6.25 = 16`；
  单点脉冲超额峭度闭式 `[(N-1)³+1]/(N(N-1)) - 3`
  `= (255³+1)/(256*255) - 3 = 251.0039215686`（容差 `1e-6`）。
- **迟滞时间线**（window 4，samples `1,-1,1,-1, 8,8,1,1,1,1,1`）：
  前三 tick 预热 fail-closed；t4 窗 `{1,-1,1,-1}` RMS 1→normal；
  t5 窗 `{-1,1,-1,8}` RMS `sqrt(67/4)=4.093 < 5`→normal；
  t6 窗 `{1,-1,8,8}` RMS `sqrt(32.5)=5.701 >= 5`→确认 1/2；
  t7 窗 `{-1,8,8,1}` RMS 5.701→确认 2/2→**alarm**；
  t8 窗 `{8,8,1,1}` RMS 5.701→保持 alarm；
  t9 窗 `{8,1,1,1}` RMS 4.093 处于迟滞带 `(2,5)`→保持 alarm（不退出）；
  t10-t11 窗 `{1,1,1,1}` RMS 1 <= 2 连续两窗→清除为 normal。

## 配置项（`mfg_config_t`，默认见 `mfg_oee_vibration.c` 的 `mfg_default_config`）

| 字段 | 默认 | 校验 / 含义 |
| --- | --- | --- |
| `maint_high_rms` | 5.0 | 告警进入阈值（`>=`，含等号） |
| `maint_low_rms` | 1.0 | >=0，释放基准阈值 |
| `maint_hysteresis_band` | 1.0 | >=0，释放阈值 `low + band`；要求 `high > low + band`（`high <= low + band` 即配置倒挂/迟滞带不足，拒绝） |
| `confirm_windows` | 2 | 1..10000，连续 N 个有效窗确认进/出 |
| `vib_window_size` | 4 | 4..256，参与特征计算的 trailing 窗口长度（环形缓冲容量固定 256） |
| `max_abs_sample` | 1000.0 | >0，单样本绝对值上界（越界 fail-closed 不写窗） |
| `max_age_s` | 60.0 | >0，样本年龄上限（超过 `stale`） |

全部 double 字段必须有限；任一非法或 cfg 为 NULL → fail-closed
（`reason=config_invalid`，有效 state 保持不变）。

## 负例清单（测试与 harness 覆盖）

1. **断链 / 坏质量**：
   - `quality_good=false`（壳层任一 `point_read` 失败、quality 非
     `good` 或返回非有限数→`quality_bad`）；
   - `DATA_AGE_S > max_age_s` → `stale`；负年龄 → `range_invalid`。
2. **脏数据**：
   - `VIB_SAMPLE` NaN / Inf / 超 `max_abs_sample` → `range_invalid`，
     **不写入环窗**（后续有效 tick 与干净 state 结果完全一致）；
   - 负数 `PLANNED/RUN/IDEAL_CYCLE/TOTAL/GOOD`、`RUN > PLANNED`、
     `GOOD > TOTAL`、其他字段 NaN/Inf → `range_invalid`；
   - 累计量倒退（计划/运行/总产/良品相对上一有效 tick 变小）→
     `counter_rollback`；
   - 窗口样本不足 4 或全零能量 → `vib_warmup` fail-closed。
3. **越权 / 缺 fd 等价（核层）**：
   - cfg/state/input 为 NULL；未调用 `mfg_state_init` 的零/垃圾 state；
     被篡改的 state（count 越界、样本槽 NaN）→ `arg_invalid`；
   - 配置阈值倒挂 `high <= low + band`、负阈值、`confirm_windows=0`、
     `vib_window_size` 越界、`max_abs_sample<=0`、`max_age_s<=0`、
     NaN 配置 → `config_invalid`；
   - 壳层缺 fd/句柄由 SDK/宿主契约覆盖（`edge_app_sdk_create(fd)` 失败
     返回非零退出，不进入决策核）；本包不探测真实设备权限。
4. **告警状态保持**：alarm active 时坏质量/陈旧数据输出
   `data_invalid`，内部 `alarm_active`、确认计数、环窗、累计基线全部
   保持；恢复后继续按迟滞退出。

## sim E2E 场景（`catalog/eapp_harness.py::run_mfg_oee_vibration_pack`）

真构建 `mfg_oee_vibration_app.c + mfg_oee_vibration.c + sdk/c/edge_app_sdk.c`，
fake host 逐 tick 注入 7 个 sim 点位并断言 9 个 publish 值与日志符号。
共 12 tick：

- t1–t3：窗口样本 1, -1, 1 不足 4 个 → `vib_warmup` fail-closed；
- t4：正常生产 OEE 对账 0.66，RMS 1 / 超额峭度 -2 / 峰值因子 1；
- t5：性能钳制 OEE 0.9075（performance 1.0），RMS 4.093 normal；
- t6：RMS 5.701 连续确认 1/2 仍 normal；
- t7：确认 2/2 → `maint_alarm=alarm`；
- t8：RMS 5.701 保持 alarm；
- t9：RMS 4.093 迟滞带内不退出；
- t10：`VIB_SAMPLE` quality=bad → fail-closed `data_invalid`，告警保持；
- t11–t12：RMS 1 连续两窗 → 退出为 normal。

输入为合成点位注入；OPC-UA 编解码不在本包内。

## 二开路径（不超过一页）

1. **接真实 OPC-UA**：等 Wave B OPC-UA codec 合入后，在宿主/南向
   适配器按 Profile 的 `opcua_node_id`（vendor A `ns=2;s=...` 字符串
   NodeId，vendor B `ns=4;i=...` 数字 NodeId）读取并做 scale 换算，
   映射到 7 个输入 tag；**决策核 `mfg_oee_vibration.c/.h` 不改**。
   两份 Profile + 一份 canonical mapping 全部 `UNCHECKED`，上站先
   `hx schema validate` / `hx schema gen` 并按厂商手册逐项核对。
2. **换设备/产线**：修改 `profiles/*.yaml` 或
   `config/edge_point_mapping.yaml` 的 NodeId 示例注释、`address`、
   `scale`、`min/max`（保持 `reg_type` 宽度与 `count` 一致、全部
   `access: RO`）。
3. **调阈值/窗口**：编辑 `mfg_oee_vibration.c` 的
   `mfg_default_config`，或直接调用 `mfg_evaluate` 传入自己的
   `mfg_config_t`（`high > low + band` 等校验不通过即 fail-closed）。
4. **换策略**：`mfg_evaluate` 为纯函数，state 由调用方持有，可单测
   回放；告警状态机与 OEE 公式在 `mfg_oee_vibration.c` 内集中实现。
5. **验证**：

```sh
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/mfg-oee-vibration-pack/mfg_oee_vibration.c \
  catalog/seeds/mfg-oee-vibration-pack/mfg_oee_vibration_test.c \
  -lm -o /tmp/mfg_oee_vibration_test && /tmp/mfg_oee_vibration_test
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'mfg-oee-vibration-pack'))"
python3 catalog/check_catalog.py --root .
```
