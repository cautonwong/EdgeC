# water-utility-pack（水务南向接入范例 + Profile）

水务厂站南向接入原生 .eapp 种子（ABI v2 native，核心零改动）：纯 C11
决策核 `water_utility.c/.h`（无堆分配、无全局可写状态、`-Wall -Wextra
-Werror` 干净），宿主胶水 `water_utility_app.c` 走 SDK 读写合成点位。
功能：4 泵恒压供水启停（按累计运行时长轮换）、清水池低低液位防干转
保护、出厂/售水漏损率估算、水质（浊度/余氯/pH）越限报警；附两份
**UNCHECKED** Modbus Profile 占位。

- 纯核：`water_utility.h` / `water_utility.c`
- 胶水：`water_utility_app.c`（17 输入 / 10 输出，全读不短路）
- 测试：`water_utility_test.c`（gcc-run 手算对账 + 负向，末行 `PASS`）
- manifest：`manifest.json`（`entry_sha256` 64 个 0 占位，打包填充）
- Profile：`profiles/flow-pressure-transmitter.yaml`、`profiles/pump-vfd.yaml`
  （**UNCHECKED 占位**，无真机证据；`addr/scale/reg_type/fc/unit` 上站按
  厂商手册填写）

## 输入点位（tags.read）

| 点位 | 含义 | 口径 |
| --- | --- | --- |
| `FLOW_M3H` | 出厂/泵站流量 | m³/h，>= 0 |
| `PRESSURE_KPA` | 管网压力 | kPa，须在 `[pressure_min_kpa, pressure_max_kpa]` |
| `LEVEL_M` | 清水池液位 | m，>= 0 |
| `TURBIDITY_NTU` | 浊度 | NTU，>= 0 |
| `RESIDUAL_CL_MG_L` | 余氯 | mg/L，>= 0 |
| `PH` | pH | 0..14 |
| `PUMP1_RUNNING`..`PUMP4_RUNNING` | 4 台泵运行状态 | 非 0 = 运行 |
| `PUMP1_RUNTIME_H`..`PUMP4_RUNTIME_H` | 4 台泵累计运行时长 | h，>= 0 |
| `SUPPLY_M3` | 累计供水量 | m³ |
| `BILLED_M3` | 累计售水量 | m³ |
| `DATA_AGE_S` | 数据年龄 | s，`> stale_limit_s` 视为陈旧 |

每 tick 全部读取不短路；任一点读失败 / quality 非 `good` / 非有限值，
胶水把 `quality_good=false` 交给核，核按 stale 停机降级（不产假数）。

## 输出点位（points.publish）

| 点位 | 含义 |
| --- | --- |
| `app.water-utility-pack.pump_1_cmd`..`pump_4_cmd` | 每台泵指令：0=hold，1=start，2=stop |
| `app.water-utility-pack.target_pumps` | 应用指令后的目标运行台数 0..4 |
| `app.water-utility-pack.dry_run` | 低低液位防干转保护标志（0/1） |
| `app.water-utility-pack.leak_rate_pct` | 漏损率估算 %；无效时为 `-1.0` 哨兵 |
| `app.water-utility-pack.leak_valid` | 漏损率有效位（0/1） |
| `app.water-utility-pack.alarm_mask` | 水质报警位：bit0 浊度 / bit1 余氯 / bit2 pH |
| `app.water-utility-pack.flags` | 0x01 dry_run / 0x02 stale / 0x04 input_invalid / 0x08 config_error / 0x10 leak_invalid |

水位低于 `level_low_low_m` 时全部泵 STOP、`dry_run=1`，优先级高于恒压；
否则 `pressure < setpoint-deadband` 启动一台停机泵（累计运行时长最短者），
`pressure > setpoint+deadband` 停止一台运行泵（累计运行时长最长者），
死区内保持。等时长并列取编号最小者（确定性）。水质越限只报警不改泵指令。

## 配置项（`wu_config_t` / `wu_default_config`，默认值为合成示例）

| 字段 | 默认 | 含义 |
| --- | --- | --- |
| `pressure_setpoint_kpa` | 350.0 | 恒压设定压力，须 > 0 |
| `pressure_deadband_kpa` | 20.0 | 死区，须 >= 0 且 < 设定值（阈值带 [330,370] kPa） |
| `pressure_min_kpa` / `pressure_max_kpa` | 0.0 / 1000.0 | 压力输入合理域，min < max |
| `level_low_low_m` | 1.0 | 低低液位防干转限，严格低于才触发 |
| `turbidity_min_ntu` / `turbidity_max_ntu` | 0.0 / 1.0 | 浊度报警带 |
| `residual_cl_min_mg_l` / `residual_cl_max_mg_l` | 0.3 / 4.0 | 余氯报警带 |
| `ph_min` / `ph_max` | 6.5 / 8.5 | pH 报警带（须在 [0,14]） |
| `stale_limit_s` | 60 | 数据年龄上限，> 0 |

配置校验失败（设定压力<=0、死区>=设定值、任一限值 min>=max、压力输入域
min>=max、pH 越出 [0,14]、`stale_limit_s==0` 等）→ 核拒绝该步，
`reason=config_error`，四泵 STOP、target=0、漏损哨兵 invalid、alarms=0。

## 漏损率估算口径

`leak_rate_pct = (supply_m3 - billed_m3) / supply_m3 * 100.0`，
手算示例：`supply=10000, billed=8500 -> (10000-8500)/10000*100 = 15.0%`。
当 `supply_m3 <= 0` 或 `billed_m3 < 0` 或 `billed_m3 > supply_m3` 时
`leak_valid=0`、输出 `-1.0` 哨兵并置 `WU_FLAG_LEAK_INVALID`，不产出假
百分比；该域错误只作废漏损估算，不阻断泵控制。该式仅为**估算口径**，
假设供/售水量同周期、同口径累计；管网蓄水变化、计量误差、未计费用水、
抄表/结算时滞都会造成偏差，**不是法定漏损认定或产销差审计结论**。

## 如何换品牌 Profile / 改阈值

- **换品牌/协议**：不改 C 核与胶水，把南向适配器/点位映射按厂商手册
  改到上面 17 个合成点名即可；`profiles/*.yaml` 是 `edge_point_mapping`
  占位，替换前先上站核对地址/功能码/寄存器类型/scale/单位，再
  `hx schema validate` / `hx schema gen`。两份 Profile 分别覆盖流量/压力/
  液位/水质变送器与 4 泵 VFD 状态/运行时长/启停。
- **改阈值**：修改 `water_utility.c` 的 `wu_default_config`，或产品配置
  注入自定义 `wu_config_t` 传给 `wu_evaluate()`；核不写死现场阈值。
- **改漏损口径**：只改 `wu_evaluate()` 漏损段并同步测试独立推导；保持
  无效域输出哨兵 + `leak_valid=0` 的 fail-closed 语义。
- **二开路径**：把胶水里的合成点位换成真实 tag/设备映射；将
  `pump_*_cmd` 输出接到真实 VFD/PLC 写点（需另增下行适配器与回读确认）；
  多水池/多泵组时扩展配置与数组并重跑手算对账与 fake-host 场景。

## 诚实边界

- **未真机、未接真实水厂设备、未接真实泵/VFD/PLC**：测试与 CI 使用
  合成点位 + fake host，仅验证决策逻辑与协议胶水形态。
- 两份 Modbus Profile 为 **UNCHECKED 占位**，地址/scale/寄存器类型/
  功能码/unit 均无真机证据，上站须按厂商手册逐项核对；`entry_sha256`
  为 64 个 0 占位，打包/签名时填充；种子**不进 product 闭包**。
- 指令仅是 `points.publish` 点位（`pump_*_cmd` 0/1/2），**未下发到真实
  泵/VFD，也不做闭环确认**；真实接线须自行实现下行写点与状态回读。
- 默认压力/液位/水质阈值只是便于手算演示的合成值，**不是饮用水标准、
  不是现场整定值**；上线前按当地水质标准、传感器校准与管网工况重设。
- 漏损率仅为估算口径（见上），不做分区 DMA 夜间最小流量、不做计量
  器具误差修正、不做时序趋势与告警抑制。
- 数据内容不作控制安全认证：防干转仅凭液位单点，真实工程应加独立硬
  接线保护/冗余液位开关与泵保护（过载/缺相/低流量）联锁。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：水务厂站管网恒压供水 4 泵启停轮换、低液位防干转、供/售水漏损率估算与水质越限报警。
- 不支持：不接真实水厂设备/泵/VFD/PLC，不实现 Modbus 协议栈；指令仅 publish 点位、不做下行写点或闭环确认；漏损率仅为估算口径，非执法/法定认定。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 17 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `water-utility-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实水厂设备。

## 本地验证

```sh
# 纯核 + 测试（-Werror）
gcc -std=c11 -Wall -Wextra -Werror \
  catalog/seeds/water-utility-pack/water_utility.c \
  catalog/seeds/water-utility-pack/water_utility_test.c -lm \
  -o /tmp/wu_test && /tmp/wu_test
# ASAN + UBSAN
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/water-utility-pack/water_utility.c \
  catalog/seeds/water-utility-pack/water_utility_test.c -lm \
  -o /tmp/wu_test_asan && /tmp/wu_test_asan
# fake host 三 tick
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'water-utility-pack'))"
```
