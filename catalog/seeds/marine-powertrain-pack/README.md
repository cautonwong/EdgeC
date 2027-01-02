# marine-powertrain-pack（船舶动力总成监控种子 .eapp）

船舶推进动力总成（发动机 J1939 遥测）监控种子（native，ABI v2）：纯 C11
决策核 + ABI v2 宿主胶水 + 手算对账测试 + 两份 `UNCHECKED` 设备映射
Profile + canonical 点位映射。只做**监控告警、弱网断连摘要缓存、黑匣子
事件记录**，不输出任何控制指令。

## 与 marine-pack 的边界（重要）

| | `marine-pack` | `marine-powertrain-pack`（本包） |
| --- | --- | --- |
| 域 | `marine` | `marine-powertrain` |
| 关注点 | 船舶混动/岸电**能量管理**：发电机/岸电/蓄电池 mode 判定、电池建议功率、建议切负载、航次燃油/电能/航程与 SFC 估算 | 推进**动力总成状态监控**：发动机转速/扭矩/冷却水温/机油压力告警分级、弱网断连摘要缓存、黑匣子事件记录 |
| 输入 | `GENSET_KW` / `SHORE_CONNECTED` / `SHORE_KW` / `LOAD_KW` / `BATTERY_SOC_PCT` / `FUEL_FLOW_LPH` / `SPEED_KN` / `DT_S` / `VOYAGE_RESET` / `DATA_AGE_S` | `ENGINE_RPM` / `TORQUE_PCT` / `COOLANT_TEMP_C` / `OIL_PRESS_KPA` / `LINK_UP` / `DT_S` / `DATA_AGE_S` |
| 协议 | Modbus sim 点位 | J1939 sim 点位（codec 未合，见下） |
| 输出 | 能量管理建议点位 | 告警等级/分项状态/worst_param/backlog/dropped/event_count/valid |

两包**不重复能量管理逻辑**：本包不计算电池功率、不参与岸电/发电机切换、
不做燃油/SFC 估算；`marine-pack` 也不做发动机参数告警分级与黑匣子事件。
两包的 `LINK_UP`/协议/点位语义互不替代。

## 边界诚实声明（重要）

- **非船级认证 / 非型式认可**：本种子仅为二开范例，未经任何船级社
  （CCS/DNV/ABS/...）认证或型式认可，不可作为船舶入级/合规证据。
- **不进推进 / 操舵 / 动力定位 / 安全系统控制**：只做监控告警与记录，
  输出不含也不得接入推进、操舵、DP 或安全系统控制回路。
- **只监控告警与记录，不做设备控制**：没有说/写设备动作，无 write tags、
  无 egress、无 device_io。
- **J1939 codec 依赖 Wave B 未合**：本包不含 J1939 报文编解码，输入为
  sim 点位注入（fake host `point_read`）；`manifest.json` 的
  `dependencies` 已声明 `j1939-codec (Wave B, not yet merged); sim point
  injection only`。决策核只吃点位结构体，与协议解码解耦。
- **PGN/SPN 与缩放为 UNCHECKED**：profile/注释中的候选映射
  （EEC1 PGN 61444 转速 SPN 190、扭矩 SPN 513；ET1 PGN 65262 水温
  SPN 110；EFL/P1 PGN 65263 油压 SPN 100）为标准 J1939 常见取值，
  但**未在真机上核对**，上站前必须按发动机厂商手册确认；分辨率/偏移
  （如水温 -40 偏移口径）与品牌差异均为 UNCHECKED 占位。
- **弱网断连环存只做核层模拟**：摘要环存与 drain API 在决策核内，
  `LINK_UP=0` 只是北向传输条件，不告警；壳层只 publish backlog/dropped
  计数，不自动重发。
- **黑匣子原子性为语义模拟**：事件槽含 seq+payload+CRC16+commit 标志，
  核层按"先写 payload+CRC、最后置 commit"顺序模拟；读时 commit 未置或
  CRC 不匹配即视为未落盘丢弃。**真落盘与掉电持久性由宿主 storage 承担**，
  本包不写文件、不声称真实存储介质上的掉电安全。
- **未真机、未接真实品牌 ECU**：没有真实发动机/ECU 台架，证据为手算
  对账测试 + fake-host 场景；两份 Profile 全部 `UNCHECKED`（地址/
  scale/reg_type/PGN/SPN 为占位，上站按厂商手册填写）。
- **`entry_sha256` 占位**：64 个 0，打包/签名时填充。
- **不进 products 闭包**：种子独立于 `products/`，不进任何产品二进制。
- **`verification_level: L2_SIM_E2E`**：仅仿真 E2E，非 L3_HARDWARE 真机。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：船舶推进动力总成（发动机 J1939 遥测）监控：RPM/扭矩/冷却水温/机油压力迟滞告警分级、弱网断连摘要缓存与黑匣子事件记录。
- 不支持：不做设备控制，不输出控制指令，不写 J1939 总线；不做船级认证/型式认可，不进推进/操舵/DP/安全系统控制；不做能量管理/电池/岸电逻辑（见 marine-pack）；不含 J1939 报文编解码（codec 属 Wave B 未合）。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 7 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED J1939 模板、Wave B 的 `j1939-codec`（未合入，输入为 sim 点位注入）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `marine-powertrain-pack`；未真机，profiles 与 canonical 映射为 UNCHECKED 模板，未接真实发动机/ECU。

## 输入点位（`tags.read`，每 tick 全读 7 个不短路）

| 点位 | 含义 | 单位 / 约束 |
| --- | --- | --- |
| `ENGINE_RPM` | 发动机转速 | rpm，0..`max_rpm`（默认 10000） |
| `TORQUE_PCT` | 发动机扭矩百分比 | %，0..`max_torque_pct`（默认 100） |
| `COOLANT_TEMP_C` | 冷却液温度 | °C，`min_coolant_c`..`max_coolant_c`（默认 -40..150） |
| `OIL_PRESS_KPA` | 机油压力 | kPa，`min_oil_kpa`..`max_oil_kpa`（默认 0..1000） |
| `LINK_UP` | 北向链路标志（弱网断连） | 必须是 0 或 1；0=断连只缓存，**不告警** |
| `DT_S` | 本 tick 时长 | s，>0 且 <= `max_dt_s`（默认 3600） |
| `DATA_AGE_S` | 样本年龄 | s，0..`max_age_s`（默认 60） |

任一读失败 / quality 非 `good` / 非有限数 / 越界 / 陈旧（age 超限）/
配置非法 / 状态未初始化或被篡改 → fail-closed：`valid=0`、
`alarm_level=data_invalid`；各分项状态与上一有效告警等级**保持不变**
（不推进迟滞状态、不写摘要环、不推进 `now_s`、不动 dropped），仅按
黑匣子规则记录一条 `data_invalid` 边沿事件。

### fail-closed 等级选择说明

无效数据时采取"**保持上一告警等级**"而非"升至 warn"：一方面冷/脏数据
不得清除已锁存的 warn/critical（迟滞状态原样保留并在输出分项中可见），
另一方面也不得凭空制造 warn 去掩盖 critical；`alarm_level=data_invalid`
是独立于 0/1/2 的最严重状态码，已表达 fail-closed。因此分项状态输出
保持上一有效锁存值，全局 `alarm_level` 输出 `data_invalid`。

## 输出点位（`points.publish`）

| 点位 | 含义 |
| --- | --- |
| `app.marine-powertrain-pack.alarm_level` | 0=ok,1=warn,2=critical,3=data_invalid |
| `app.marine-powertrain-pack.rpm_state` | 0=ok,1=warn,2=critical |
| `app.marine-powertrain-pack.torque_state` | 0=ok,1=warn,2=critical |
| `app.marine-powertrain-pack.coolant_state` | 0=ok,1=warn,2=critical |
| `app.marine-powertrain-pack.oil_state` | 0=ok,1=warn,2=critical（油压为低告警方向） |
| `app.marine-powertrain-pack.worst_param` | 0=none,1=rpm,2=torque,3=coolant,4=oil（并列按 rpm>torque>coolant>oil） |
| `app.marine-powertrain-pack.backlog` | 摘要环内待补发条数（未 drain 的记录数） |
| `app.marine-powertrain-pack.dropped` | 环满覆盖最旧记录的累计丢弃条数 |
| `app.marine-powertrain-pack.event_count` | 黑匣子累计已 commit 事件数 |
| `app.marine-powertrain-pack.valid` | 1=本 tick 有效，0=fail-closed |

每 tick 一行日志，含 `marine-powertrain-pack` 与符号名 `alarm=`/
`reason=`/`rpm_state=` 等。

## 配置项（`marine_pt_config_t`，默认见 `marine_pt_default_config`）

| 字段 | 默认 | 校验 / 含义 |
| --- | --- | --- |
| `rpm_warn` / `rpm_crit` / `rpm_hyst` | 1800 / 2400 / 100 | 高方向：`0 < warn < crit <= max_rpm`，`0 <= hyst < warn` |
| `max_rpm` | 10000 | >0，转速输入上界 |
| `torque_warn` / `torque_crit` / `torque_hyst` | 85 / 95 / 5 | 高方向：`0 < warn < crit <= max_torque_pct`，`0 <= hyst < warn` |
| `max_torque_pct` | 100 | >0，扭矩输入上界 |
| `coolant_warn` / `coolant_crit` / `coolant_hyst` | 90 / 100 / 3 | 高方向：`warn < crit <= max_coolant_c`，`warn - hyst > min_coolant_c` |
| `min_coolant_c` / `max_coolant_c` | -40 / 150 | `min < max` |
| `oil_crit_kpa` / `oil_warn_kpa` / `oil_hyst_kpa` | 200 / 350 / 30 | **低方向**（值越低越严重）：`min_oil <= crit < warn`，`warn + hyst < max_oil` |
| `min_oil_kpa` / `max_oil_kpa` | 0 / 1000 | `min >= 0` 且 `min < max` |
| `max_age_s` / `max_dt_s` | 60 / 3600 | >0 |
| `ring_capacity` | 128 | 1..128（0 或 >128 非法） |

全部字段必须有限；任一非法或 config 为 NULL → fail-closed
（`reason=config_invalid`）。

## 算法与手算对账

### 1. 迟滞告警分级

高方向参数（rpm/torque/coolant）逐 tick：

1. `value >= crit` → critical；
2. 否则若上一态为 critical 且 `value >= crit - hyst` → 保持 critical；
3. 否则 `value >= warn` → warn；
4. 否则若上一态 >= warn 且 `value >= warn - hyst` → 保持 warn；
5. 否则 ok。

低方向参数（oil）：把比较方向反转（`<= crit` 进入 critical，
`>= crit + hyst` 保持，`<= warn` 进入 warn，`<= warn + hyst` 保持）。

全局 `alarm_level = max(四参数状态)`（ok < warn < critical）；并列时
`worst_param` 按 rpm > torque > coolant > oil 取前者。输入无效时锁存状态
不变，输出 `data_invalid`。

**手算对账例子**（默认配置，测试 `test_alarm_sequence_and_hysteresis`）：

- 正常 tick：rpm 1500 <1800、torque 60 <85、coolant 80 <90、
  oil 450 >350 → 全 ok，`alarm=ok`、`worst=none`。
- 告警 tick：1900>=1800、90>=85、92>=90、oil 400 正常 → 状态
  `{1,1,1,0}`，`alarm=warn`，并列 worst 取 `rpm`；产生 `alarm_change`
  事件（seq1, alarm=warn, param=rpm, value=1900, ts=2）。
- 严重 tick：2500>=2400、96>=95、105>=100、oil 150<=200 → 全 critical，
  `alarm=critical`，worst=`rpm`；事件 seq2（warn→critical）。
- 迟滞保持：rpm 2350 >= 2400-100=2300；torque 91 >= 95-5=90；
  coolant 98 >= 100-3=97；oil 220 <= 200+30=230 → 全保持 critical。
- 回落 warn：rpm 2299（<2300 且 >=1800）、torque 89（<90 且 >=85）、
  coolant 96（<97 且 >=90）、oil 231（>230 且 <=350）→ 全 warn；
  事件 seq3（critical→warn）。
- warn 迟滞保持：rpm 1750 >= 1800-100=1700；torque 82 >= 85-5=80；
  coolant 88 >= 90-3=87；oil 360 <= 350+30=380 → 保持 warn。
- 全部恢复：rpm 1699<1700、79<80、86<87、381>380 → 全 ok；
  事件 seq4（warn→ok）。

### 2. 弱网断连摘要环存

`LINK_UP=0` 的每个**有效** tick 写入一条定长 `marine_pt_record_t`：
`seq`（跨写入 1 起单调）、`ts_s`（本 tick 末累计有效时长 `now_s`）、
`rpm`、`torque_pct`、`coolant_temp_c`、`oil_press_kpa`、`alarm`、
`worst_param`。环容量 `ring_capacity`（默认 128）。满时覆盖最旧记录并
`dropped++`。`backlog = ring_count`（未 drain 条数）。`LINK_UP=1` 时
不写环、`backlog` 保留待补发，直到宿主调用 `marine_pt_ring_drain()` 逐条
FIFO 取出（返回 false 表示空/参数非法）。

**手算对账例子**（容量 4，dt=1，测试 `test_weak_link_ring_and_drain`）：

- t1 link=1：now_s=1，环空。
- t2 link=0 rpm1600：now_s=2，写 seq1(ts2, alarm ok)，link_down 事件；
  `backlog=1, dropped=0`。
- t3 link=0 rpm1900：写 seq2(ts3, warn)，alarm_change 事件。
- t4 link=0 rpm2500：写 seq3(ts4, critical)，alarm_change 事件。
- t5 link=0 rpm1900：写 seq4(ts5, warn)，环满，`backlog=4, dropped=0`。
- t6/t7 link=0 rpm1900：分别覆盖 seq1、seq2 → 写 seq5、seq6，
  `dropped=2`，环内为 seq3..6。
- t8 link=1 rpm1900：`backlog=4`，link_up 事件（value=4）。
- drain 顺序：seq `3,4,5,6` 连续，ts `4,5,6,7`，rpm
  `2500,1900,1900,1900`，alarm `2,1,1,1`；第 5 次 drain 返回 false。
- t9 link=1：`backlog=0`，`dropped=2` 保持。

### 3. 黑匣子事件记录

固定 16 槽事件环（`marine_pt_event_slot_t`），每个槽包含：

- `event`：`seq`、`ts_s`、`type`（1=alarm_change,2=link_down,
  3=link_up,4=data_invalid）、`alarm`、`param`、`value`
  （告警/无效事件=转速 rpm；断连/恢复事件=当时 backlog）；
- `crc16`：CRC-16/CCITT-FALSE（poly 0x1021, init 0xFFFF），覆盖事件字段
  的规范小端序列化（seq 4 + ts 8 + type 1 + alarm 1 + param 1 +
  value 8 = 23 字节）；
- `committed`：提交标志。

写入顺序模拟原子落盘：先写 payload+CRC（commit=0），最后置 commit=1。
`marine_pt_event_read()` 在 commit 未置或 CRC 不匹配时返回 false（半写/
撕裂槽按未落盘丢弃）。有效 tick 事件顺序：先链路边沿（link_down/
link_up），再告警等级跃迁（alarm_change）。无效 tick 仅在
valid→invalid 边沿记一条 `data_invalid` 事件（重复无效不重复记）。

**手算对账例子**（测试 `test_blackbox_atomicity`）：t1 正常无事件；
t2 rpm1900 link=1 → slot0 = alarm_change(seq1, ts2, alarm1, param rpm,
value1900)；t3 link=0 rpm1900 → 先写环 seq1，再 slot1 =
link_down(seq2, ts3, alarm1, value=backlog 1)。将副本 slot0 的
`committed` 清零、或篡改 value/ts/seq 使 CRC 失配，read 均返回 false；
未用 slot2 及越界 slot 也返回 false。**真实掉电持久化由宿主 storage
承担**，本包只定义记录格式与原子性语义。

## 负例清单（核层手算测试覆盖）

1. **断链 / 坏质量**：
   - `DATA_AGE_S=61 > max_age_s=60` → `stale` fail-closed（age=60 边界有效）；
   - `quality_good=false`（壳层读失败/quality bad）→ `quality_bad` fail-closed；
   - 无效 tick 不推进迟滞状态、不写摘要环、不推进 `now_s`；恢复 tick 仍按
     原锁存的 warn 迟滞带判定；重复无效只记一次 `data_invalid` 边沿事件；
   - 弱网 `LINK_UP=0` 与上述区分：只缓存摘要、不告警、valid 保持。
2. **脏数据**：NaN/Inf（rpm/torque/coolant/oil/link/dt/age）、rpm 10001
   或 -1、torque 100.1 或 -0.1、coolant 150.1 或 -40.1、oil 1000.1 或
   -0.1、link 0.5、dt 0 或 3601、age -1 → `range_invalid` fail-closed。
   边界最大值 10000/100/150/1000/dt3600/age60 有效。
3. **越权 / 配置 / 参数**：
   - NULL config、NULL input、NULL state、未 init state（magic=0）、
     篡改 magic/分项状态/last_alarm/now_s=NaN/ring_head/ring_count/
     event_head/ring_cap 与 config 不一致 → fail-closed（`config_invalid`
     或 `arg_invalid`）；
   - 阈值倒挂（rpm/torque/coolant/oil `warn` 与 `crit` 反转）、crit 超
     输入上界、迟滞过大无 OK 区、温度/油压上下界反转、油压下界为负、
     非有限配置、`ring_capacity=0` 或 `129` → `config_invalid`；
   - `marine_pt_ring_drain`：NULL state/out、空环、未 init/篡改状态返回
     false；`marine_pt_event_read`：NULL/越界/未提交/CRC 错返回 false。
   - 壳层缺 fd / 宿主 `point_resolve`/`point_read` 失败由 SDK/host 契约
     覆盖（本包壳层把读失败折算为 `quality_good=false` fail-closed）。

## sim E2E 场景（`catalog/eapp_harness.py::run_marine_powertrain_pack`）

真构建 `marine_powertrain_app.c` + `marine_powertrain.c` +
`sdk/c/edge_app_sdk.c`，fake host 逐 tick 注入 sim 点位，10 个 tick 断言
publish 值（手算期望见场景注释）与日志 `alarm=`/`reason=`/`valid=`：

1. 正常（全 ok，events 0）；
2. rpm warn（events 1，worst rpm）；
3. 全参数 critical（events 2，worst rpm）；
4. critical 迟滞带保持（events 2）；
5. weak-link 断连 + 回落 warn（写环 seq1，link_down+alarm_change →
   events 4，backlog 1）；
6. 断连 warn 保持（写环 seq2，backlog 2，events 4）；
7. 断连恢复 ok（写环 seq3，alarm_change → events 5，backlog 3）；
8. `COOLANT_TEMP_C` quality bad → fail-closed data_invalid（状态保持
   全 ok，不写环，backlog 3，data_invalid 边沿 events 6）；
9. 陈旧 age=61 → stale fail-closed（events 仍 6，backlog 3）；
10. 链路恢复 + 有效数据 → ok，link_up 事件（events 7，backlog 3 待
    drain，dropped 0）。

## 二开路径（不超过一页）

1. **换品牌 / 接真机**：修改 `profiles/*.yaml` 的 `address`
   （`j1939_source_addr` / `j1939_pgn` / `j1939_spn` / `j1939_offset` /
   `addr` / `reg_type` / `count`）、`scale`、`min`/`max`，按厂商手册逐项
   核对 PGN/SPN/分辨率/偏移（保持 `access: RO`、`reg_type` 宽度与
   `count` 一致、`scale` 非零、`min<max`）；南向 J1939 适配器解码后映射
   到下列输入 tag 名；**决策核 `marine_powertrain.c/.h` 不改**。改完跑
   `hx schema validate <yaml>` 与 `hx schema gen <yaml> -o <gen-dir>`。
   两份示例 Profile 均为 `UNCHECKED`：brand A 源地址 0x00、原始 U16
   SPN 字（scale 0.125 / 1.0+offset-40 / 4.0 等），brand B 源地址 0x01、
   网关预缩放 F64（scale 0.25 / 0.5 / 0.1、offset 已在网关侧应用），
   handles 7401..7407 与 7501..7507 互不冲突。
2. **改阈值**：编辑 `marine_pt_default_config`（壳层默认配置），或直接
   调用 `marine_pt_evaluate` 时传入自己的 `marine_pt_config_t`（非法配置
   会被 `marine_pt_config_valid` 拒绝并 fail-closed）。
3. **改环容量/事件类型/策略**：`ring_capacity` 可在 1..128 配置（state
   内定长数组 128 条）；事件类型追加时同步 `marine_pt_event_type_t` 与
   写入点；`marine_pt_evaluate` 为纯函数，状态 `marine_pt_state_t` 由
   调用方持有，可单测/回放。
4. **宿主接真落盘**：宿主周期性调用 `marine_pt_ring_drain()` 取出摘要
   记录补发；黑匣子槽用 `marine_pt_event_read()` 校验 CRC+commit 后由
   host storage 持久化（本包不写文件）。
5. **验证**：

```sh
gcc -std=c11 -Wall -Wextra -Werror catalog/seeds/marine-powertrain-pack/marine_powertrain.c \
  catalog/seeds/marine-powertrain-pack/marine_powertrain_test.c -lm \
  -o /tmp/marine_powertrain_test && /tmp/marine_powertrain_test
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  catalog/seeds/marine-powertrain-pack/marine_powertrain.c \
  catalog/seeds/marine-powertrain-pack/marine_powertrain_test.c \
  -lm -o /tmp/marine_powertrain_test_asan && /tmp/marine_powertrain_test_asan
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'marine-powertrain-pack'))"
python3 catalog/check_catalog.py --root .
```
