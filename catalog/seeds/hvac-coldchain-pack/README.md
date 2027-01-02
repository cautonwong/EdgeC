# hvac-coldchain-pack（暖通冷链：多温区判定 + AHU 节能建议状态机种子 .eapp）

暖通/冷链领域种子（native，ABI v2）：纯 C11 决策核 + ABI v2 宿主胶水 +
手算对账测试 + 两份异构 `UNCHECKED` BACnet 设备映射 Profile + canonical
点位映射。内容为**多温区冷链温度带判定**（迟滞防抖、越界累计/连续计时）
与**AHU 节能建议状态机**（送风温度重置、需求控制通风 DCV、NORMAL /
ECONOMY / ALARM / SAFE，SAFE 连续 N tick 恢复）。输出仅为建议点位与
监测值，不写设备、不直控阀门/风机/压缩机。

`manifest.json` 含 Domain Pack 契约字段：`domain: "hvac-coldchain"`、
`protocols: ["bacnet"]`、`verification_level: "L2_SIM_E2E"`、
`dependencies: ["bacnet-codec (Wave B, not yet merged); sim point
injection only"]`。

## 边界诚实声明（重要）

- **L2_SIM_E2E，非真机**：没有真实楼宇控制器、冷库控制器、温度/CO2
  传感器或 BACnet 台架；证据仅为手算对账单元测试（ASAN/UBSAN）与
  fake-host 仿真场景。不声称 L3_HARDWARE 真机证据。
- **BACnet codec 属 Wave B，未合入**：本包不解析 BACnet/IP 或 MS/TP
  帧、不建 Who-Is/ReadProperty 会话；输入全部是 sim 点位注入，决策核
  只吃 `hvac_input_t` 结构体，与协议层解耦。
- **Profile 与 canonical 映射 UNCHECKED**：两份 Profile 与
  `config/edge_point_mapping.yaml` 的 BACnet object instance 是示例
  占位；`address.addr/reg_type/count` 是 `edge_point_mapping` 公共
  schema 要求的 UNCHECKED 占位字段；无真机证据，上站按厂商 EDE/手册
  与现场 BACnet 扫描结果填写。
- **不做安全 / 控制闭环**：`sat_setpoint_c`、`damper_pct` 是 advisory
  建议值；本包不发送 BACnet WriteProperty、不驱动水阀/风阀/风机/压缩机，
  不接入安全仪表系统或保护联锁。执行决策与最终安全限位由上层/BMS/人工
  负责。
- **越界累计为易失内存口径**：`excursion_s` 为 state 生命周期累计秒数，
  无持久化、无时间戳完整性、无 HACCP 审计签名、重启丢失；不替代食品
  安全合规记录系统。
- **`entry_sha256` 占位**：64 个 0，打包/签名时填充。
- **不进 products 闭包**：种子独立于 `products/`，不进任何产品二进制。

### 与已有 coldchain-pack / building-retrofit-pack 的边界

- **`coldchain-pack`**：冷库群控压缩机的**执行调度核**（最多 8 间冷库、
  需求迟滞锁存、轮换错峰、谷电预冷、峰时抬设定、`min_on`/`min_off`、
  化霜调度与记录面；deci-°C 整数运算、5 个输入、输出 run/defrost 位掩码）。
  本包**不做**压缩机启停/轮换/化霜/预冷/峰时调度，不照抄其迟滞或越界
  逻辑；本包做的是**每区独立目标带**的判定（可配冷藏 2–8°C、冷冻
  -25..-18°C、独立迟滞边沿）+ 全局最差区 + 累计/连续越界秒数 +
  AHU 建议闭环（SAT 重置、DCV、状态机）。两者可并存：coldchain-pack
  的输出可作上层约束，本包只发建议点位，不指挥 coldchain-pack。
- **`building-retrofit-pack`**：南向**协议编解码**子集（BACnet/IP
  对象读写、loopback 设备、Modbus 解码、写入回滚）。本包**不含**任何
  协议编解码、不建会话、不写对象；只消费映射后的 sim 点位，协议依赖
  Wave B 的 `bacnet-codec`。
- **`mfg-oee-vibration-pack`**：共用 Domain Pack 契约字段与 ABI v2 壳层
  模式（sim 点位注入、decisions 纯核），但领域与算法无关。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 manifest（native，C，domain/protocols/verification_level/dependencies） |
| `hvac_coldchain.h` | 公共枚举、配置/输入/状态/决策结构体与纯核接口 |
| `hvac_coldchain.c` | 纯 C11 决策核：温区判定、迟滞、越界计时、SAT/DCV、AHU 状态机 |
| `hvac_coldchain_test.c` | host 测试 main（gcc-run），手算对账 + 负例 |
| `hvac_coldchain_app.c` | .eapp 宿主壳层（SDK resolve/read/publish/log） |
| `config/edge_point_mapping.yaml` | canonical 点位映射（**UNCHECKED**） |
| `profiles/bacnet-building-ctrl-vendor-a.yaml` | 异构 Profile A：BACnet 楼宇控制器 analog-input 布局（**UNCHECKED**） |
| `profiles/bacnet-coldstore-ctrl-vendor-b.yaml` | 异构 Profile B：冷库控制器 analog-value 实例段/不同 scale（**UNCHECKED**） |
| `README.md` | 本说明 |

### Domain pack 边界（domain-pack-spec-v1）

- 适用：暖通/冷链多温区温度带判定与 AHU 节能建议（迟滞防抖、越界累计/连续计时、SAT 重置、DCV 风阀开度、NORMAL/ECONOMY/ALARM/SAFE 状态机）。
- 不支持：不发送 BACnet WriteProperty，不直控阀门/风机/压缩机，不做安全/控制闭环；不含 BACnet/IP 或 MS/TP 编解码/会话（codec 属 Wave B 未合）；不替代 HACCP 审计/合规记录。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 8 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED BACnet 模板、Wave B 的 `bacnet-codec`（未合入，输入为 sim 点位注入）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `hvac-coldchain-pack`；未真机，profiles 与 canonical 映射为 UNCHECKED 模板，未接真实楼宇/冷库控制器。

## 输入点位（`tags.read`，每 tick 全读 8 个不短路）

| 点位 | 含义 | 约束 |
| --- | --- | --- |
| `ZONE1_TEMP_C`..`ZONE4_TEMP_C` | 4 个温区温度 | degC，有限，[-100, 150]；仅前 `zone_count` 区生效 |
| `CO2_PPM` | 回风/区域 CO2 浓度 | ppm，有限，[0, 10000] |
| `RETURN_AIR_TEMP_C` | 回风温度 | degC，有限，[-100, 150] |
| `DT_S` | tick 周期 | s，`>0` 且 `<= max_dt_s`（默认 600） |
| `DATA_AGE_S` | 样本年龄 | s，`>=0`；`> max_age_s`（默认 60）判 stale |

壳层读失败、quality 非 `good` 或非有限数 → `quality_good=false`；
决策核 fail-closed（`reason=quality_bad`）。核层直接输入 NaN/Inf/越界 →
`range_invalid`；年龄超限 → `stale`。

## 输出点位（`points.publish`，12 个）

| 点位 | 含义 |
| --- | --- |
| `app.hvac-coldchain-pack.zone1_state`..`zone4_state` | 每区状态：0=in_band, 1=high, 2=low |
| `app.hvac-coldchain-pack.zone_worst_idx` | 全局最差区下标（0..`zone_count-1`） |
| `app.hvac-coldchain-pack.zone_worst_state` | 最差区状态（0/1/2；SAFE 时取自保留状态） |
| `app.hvac-coldchain-pack.excursion_s` | 最差区累计越界秒数（dt 累加） |
| `app.hvac-coldchain-pack.sat_setpoint_c` | 送风温度重置建议；SAFE 时 `[sat_min,sat_max]` 中点；配置/参数失败哨兵 `-1` |
| `app.hvac-coldchain-pack.damper_pct` | 新风阀开度建议 %；SAFE 时 `damper_min_pct`；配置/参数失败哨兵 `-1` |
| `app.hvac-coldchain-pack.ahu_mode` | 0=NORMAL, 1=ECONOMY, 2=ALARM, 3=SAFE |
| `app.hvac-coldchain-pack.alarm` | 0=ok, 1=excursion, 2=data_invalid |
| `app.hvac-coldchain-pack.valid` | 1=本 tick 有效，0=fail-closed（含 SAFE 恢复计数期） |

每 tick 一行日志，含 `hvac-coldchain-pack` 与符号名 `ahu_mode=`、
`alarm=`、`reason=`、`valid=`。

## 算法

1. **配置校验（`hvac_config_valid`）**：`zone_count` 1..4；每个生效区
   `low < high`、`hyst >= 0` 且 `high - low > 2*hyst`（迟滞带回带区
   非空）；`sat_min < sat_max`、`sat_reset_span_c > 0`；CO2 阈值
   `0 <= co2_low < co2_high`；阻尼 `0 <= damper_min < damper_max <= 100`；
   `excursion_alarm_s > 0`；economy 两对阈值 `enter < exit` 且非负；
   `max_age_s > 0`、`max_dt_s > 0`；`safe_recovery_ticks` 1..1000；全部
   有限。未生效区（下标 `>= zone_count`）不校验、不参与判定。
2. **状态校验（`hvac_state_valid`）**：magic `"HVAC"`、枚举合法、
   excursion/continuous 有限非负且 `continuous <= cumulative`、
   `recovery_count <= 1000`。`hvac_state_init` 之前/被篡改的 state →
   `arg_invalid` fail-closed。
3. **输入校验（fail-closed，不推进状态）**：顺序为 quality → 各温区
   温度 → CO2 → 回风温度 → dt → age。任一失败返回 SAFE 保持输出
   （`sat=15`, `damper=10`, `valid=0`, `alarm=data_invalid`，区状态/
   累计/经济锁存均保持不变），并输出可区分 `reason`。
4. **温区状态与迟滞**：
   - `IN_BAND`：`temp > high` → HIGH；`temp < low` → LOW；否则保持。
   - `HIGH`：`temp < high - hyst` 才离开（`temp < low` → LOW，否则
     IN_BAND）；否则保持 HIGH。
   - `LOW`：`temp > low + hyst` 才离开（`temp > high` → HIGH，否则
     IN_BAND）；否则保持 LOW。
   - 越界（HIGH/LOW）：`excursion_s += dt`、`continuous_excursion_s += dt`；
     回到 IN_BAND：`continuous_excursion_s = 0`，`excursion_s` 保留。
   - `continuous_excursion_s >= excursion_alarm_s` → `alarm_active`
     锁存；全部区 IN_BAND → 清除。
5. **最差区**：`dev_i = max(temp_i - high_i, low_i - temp_i)` 取最大；
   并列取最小下标。`excursion_s` 输出该区累计值。SAFE 无可用输入时
   按保留状态排序：越界优先，再按累计秒数大者，并列取最小下标。
6. **SAT 重置**：`hottest_dev = max_i(temp_i - mid_i)`，
   `mid_i = (low_i + high_i)/2`；
   `ratio = clamp(hottest_dev / sat_reset_span_c, 0, 1)`；
   `sat = sat_max - (sat_max - sat_min) * ratio`。
   端点：`hottest_dev <= 0` → `sat_max`；`>= span` → `sat_min`；
   `span/2` → 区间中点。
7. **DCV**：`co2 <= co2_low` → `damper_min`；`co2 >= co2_high` →
   `damper_max`；其间线性插值。
8. **ECONOMY 负荷锁存**：`load_dev = max(hottest_dev, return_air_temp -
   mid_hot)`（`mid_hot` 为最热区中点）。未激活时 `co2 <= enter` 且
   `load_dev <= dev_enter` 进入；激活时 `co2 >= exit` 或
   `load_dev >= dev_exit` 退出；带内保持。
9. **模式优先级**：有效 tick 下 `ALARM > ECONOMY > NORMAL`。
10. **SAFE 进入/恢复（fail-closed）**：任何无效数据/配置/参数/状态立即
    进入 SAFE（`valid=0`，SAT 回中点、阻尼回最小安全开度 `damper_min`，
    state 的区状态/累计/经济锁存不被污染推进；仅 mode=SAFE、
    recovery_count=0）。恢复需连续 `safe_recovery_ticks` 个有效 tick：
    计数期仍 SAFE（`reason=safe_recovering`, `valid=0`, 状态不推进），
    第 N 个有效 tick 退出 SAFE 并按正常规则评估当 tick 数据（`valid=1`）；
    中途再次无效则计数清零。

### 手算对账示例（默认配置）

默认：区 1/2 冷藏 `[2, 8]`°C（中点 5），区 3/4 冷冻 `[-25, -18]`°C
（中点 -21.5），迟滞 0.5°C；SAT `[12, 18]`°C、span 3°C；DCV CO2
`600..1200` ppm → 阻尼 `10..100`%；越界报警 300 s；economy 进入
CO2<=800 且 load_dev<=0.5、退出 CO2>=1000 或 load_dev>=1.5；
`max_age=60` s、`max_dt=600` s、恢复 2 tick。

- **SAT 端点/中点**：全在中点 → `hottest_dev=0` → SAT = 18；
  区 1 温度 6.5 → `hottest_dev=1.5` → SAT = 18 - 6*(1.5/3) = 15；
  区 1 温度 8.0（正好带边）→ `hottest_dev=3.0` → SAT = 18 - 6*1 = 12；
  区 1 温度 9.0 → `hottest_dev=4.0` 钳制 → SAT = 12。
- **DCV 端点/中点**：CO2 600 → 10%；CO2 900 → 10 + 90*(300/600) =
  55%；CO2 1200/1500 → 100%；CO2 800 → 10 + 90*(200/600) = 40%。
- **越界计时**（dt=100 s，区 1 冷藏）：8.0（带边，未越界）→ 8.1
  进入 HIGH，累计 100/连续 100 → 7.6（`>= 8-0.5=7.5`）仍 HIGH，
  累计 200/连续 200 → 7.4（`< 7.5`）回 IN_BAND，连续清零、累计保留 200；
  1.9 进入 LOW，连续 100、累计 300（不立即报警，连续已重置）→
  1.6 连续 200/累计 400 → 1.6 连续 300 >= 300 → ALARM，累计 500 →
  2.4（`<= 2+0.5=2.5`）仍 LOW，累计 600 保持 ALARM → 2.6 回 IN_BAND
  清除报警，累计保留 600。
- **多区最差区**：区 1 与区 2 同时 9.0 → 偏差均为 1.0，并列取下标 0；
  区 2 升到 9.8 → 偏差 1.8 > 1.0，最差区切到下标 1；冷冻区 3 -17.0
  （偏差 1.0）仍劣于带内区；区 1/2 回 7.0 后最差区为区 3。
- **SAFE 恢复**：坏质量 tick 进 SAFE（SAT 15、阻尼 10、valid 0，
  状态保留）；第 1 个有效 tick `recovery_count=1<2` 仍 SAFE 且累计
  不推进；第 2 个有效 tick 退出 SAFE 并正常评估。

## 负例清单（测试与 harness 覆盖）

1. **断链 / 坏质量**：
   - 壳层任一 `point_read` 失败 / quality 非 `good` / 非有限 →
     `quality_good=false` → `reason=quality_bad`（harness t8 注入 bad
     quality）；
   - `DATA_AGE_S > max_age_s` → `stale`；负年龄 → `range_invalid`。
2. **脏数据**：
   - 温区或回风温度 NaN / Inf / 超出 `[-100,150]` → `range_invalid`；
   - `CO2_PPM` 负数 / NaN / `>10000` → `range_invalid`；
   - `DT_S` 负数 / 0 / `> max_dt_s` / NaN → `range_invalid`；
   - 全部上述失败均不推进区状态、累计秒数或 economy 锁存；未生效温区
     （下标 `>= zone_count`）的输入被忽略。
3. **越权 / 缺 fd 等价（核层）**：
   - cfg / state / input 为 NULL；未 `hvac_state_init` 的零 state；
     被篡改 state（magic 错、枚举非法、负累计、continuous > cumulative、
     NaN 累计）→ `arg_invalid`（SAT/阻尼 `-1` 哨兵）；
   - 配置非法（`low >= high`、迟滞带使 `high-low <= 2*hyst`、
     `sat_min >= sat_max`、`sat_reset_span_c <= 0`、CO2/阻尼/economy
     阈值倒挂或越界、`excursion_alarm_s <= 0`、`max_age_s/max_dt_s <= 0`、
     `zone_count` 越界、`safe_recovery_ticks` 越界、NaN/Inf 配置）→
     `config_invalid`（SAT/阻尼 `-1` 哨兵）；
   - 壳层缺 fd/句柄由 SDK/宿主契约覆盖（`edge_app_sdk_create(fd)` 失败
     返回非零退出，不进入决策核）；本包不探测真实 BACnet 设备权限。
4. **SAFE 状态保持与恢复计数**：坏数据时报警锁存/economy 锁存/区状态/
   累计全部保持；恢复期间有效 tick 不推进状态；恢复中途坏数据清零
   连续计数。

## sim E2E 场景（`catalog/eapp_harness.py::run_hvac_coldchain_pack`）

真构建 `hvac_coldchain_app.c + hvac_coldchain.c + sdk/c/edge_app_sdk.c`，
fake host 逐 tick 注入 8 个 sim 点位并断言 12 个 publish 值与日志符号。
共 10 tick：

- t1：正常带内，SAT 18（端点）、DCV 55（中点）、NORMAL；
- t2：CO2 600 → ECONOMY + 阻尼 10（DCV 低端点）；
- t3：CO2 1500 → 阻尼 100（DCV 高端点），退出 ECONOMY → NORMAL；
- t4–t5：单区（zone1 9.0°C）越界计时 100 → 200 s，SAT 12（端点）；
- t6：连续 300 s >= 300 s → ALARM；
- t7：zone1 回 6.0°C 过迟滞带 → IN_BAND，报警清除，累计保留 300 s，
  SAT 16（重置跟随）；
- t8：ZONE1_TEMP_C quality=bad → SAFE（SAT 15 中点、阻尼 10、valid 0、
  状态保留）；
- t9：有效 tick 恢复计数 1/2，仍 SAFE、累计不推进；
- t10：有效 tick 2/2 退出 SAFE，恢复 NORMAL（valid 1）。

输入为合成 sim 点位注入；BACnet 编解码不在本包内。

## 二开方式（不超过一页）

1. **接真实 BACnet**：等 Wave B `bacnet-codec` 合入后，由南向适配器按
   Profile 的 `bacnet_object_type` + `bacnet_instance`
   （vendor A 为 `analog-input` 1..8；vendor B 为 `analog-value`
   200..207）读取 present-value，按 `scale` 换算到工程单位并映射到 8 个
   输入 tag；**决策核 `hvac_coldchain.c/.h` 不改**。两份 Profile 与
   canonical mapping 全部 `UNCHECKED`，上站先 `hx schema validate` /
   `hx schema gen` 并按厂商手册/EDE 逐项核对。
2. **改温区/设备点表**：修改 `hvac_default_config` 的 `zone_count`、
   `zone_low_c/high_c/hyst_c`（或调用 `hvac_evaluate` 传入自己的
   `hvac_config_t`），并同步 `profiles/*.yaml`、
   `config/edge_point_mapping.yaml` 与壳层 4 个温区 tag（若区数变化需
   调整壳层点位表或保留 4 tag 由 `zone_count` 屏蔽未用区）。
3. **调控制参数**：在 `hvac_coldchain.c` 的 `hvac_default_config` 中改
   `sat_min_c/sat_max_c/sat_reset_span_c`、`co2_low/high_ppm`、
   `damper_min/max_pct`、`excursion_alarm_s`、economy 阈值、
   `max_age_s/max_dt_s`、`safe_recovery_ticks`；校验不通过即
   `config_invalid` fail-closed。
4. **换策略**：`hvac_evaluate` 为纯函数，state 由调用方持有，可单测
   回放；温区迟滞、越界计时、SAT/DCV 与状态机全部集中在
   `hvac_coldchain.c`，壳层不含业务逻辑。
5. **验证**：

```sh
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/hvac-coldchain-pack/hvac_coldchain.c \
  catalog/seeds/hvac-coldchain-pack/hvac_coldchain_test.c \
  -lm -o /tmp/wavec/hvac-coldchain-pack_test && /tmp/wavec/hvac-coldchain-pack_test
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'hvac-coldchain-pack'))"
python3 catalog/check_catalog.py --root .
```
