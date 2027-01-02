# marine-pack（船舶混动/岸电能量管理种子 .eapp）

船舶混合电力（发电机 / 岸电 / 蓄电池）监测与建议型能量管理种子
（native，ABI v2）：纯 C11 决策核 + ABI v2 宿主胶水 + 手算对账测试 +
两份 `UNCHECKED` 设备映射 Profile。指令仅 publish 建议值，不直控设备。

## 边界诚实声明（重要）

- **非船级社认证 / 非型式认可**：本种子仅为二开范例，未经任何船级社
  （CCS/DNV/ABS/...）认证或型式认可，不可作为船舶入级/合规证据。
- **不进推进 / 操舵 / 动力定位 / 安全系统控制**：输出不含也不得接入
  推进、操舵、DP 或安全系统控制回路，只做监测/建议点位发布。
- **不做发电机并车同步与岸电联锁控制**：仅做岸电/发电机状态判读与
  联锁一致性校验（不一致即 fail-closed），不输出并车、同步或岸电
  联锁/切换命令。
- **指令仅 publish 建议值不直控**：`battery_power_kw`、`load_shed_tier`
  等只是建议值点位，宿主/二开方自行决定是否下发与如何保护。
- **未真机、未接真实品牌设备**：没有真实发电机/岸电/电池 BMS/流量计
  台架，证据为手算对账测试 + fake-host 场景；两份 Profile 全部
  `UNCHECKED`（地址/scale/reg_type 为占位，上站按厂商手册填写）。
- **燃油 / SFC 为估算口径**：`voyage_fuel_l` 按流量计 `FUEL_FLOW_LPH`
  积分，`sfc_g_per_kwh` 依赖流量计读数与 `fuel_density_kg_per_l` 配置
  （默认 0.85 kg/L，占位值），不是计量/结算级口径。
- **`entry_sha256` 占位**：64 个 0，打包/签名时填充。
- **不进 products 闭包**：种子独立于 `products/`，不进任何产品二进制。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：船舶混动/岸电能量监测与建议型管理：发电机/岸电/蓄电池 mode 判定、电池建议功率、建议切负载等级与航次燃油/电能/航程估算。
- 不支持：非船级社认证/型式认可，不进推进/操舵/动力定位/安全系统控制，不做并车同步与岸电联锁控制；指令仅建议值，不直控设备。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 10 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `marine-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实船舶品牌设备。

## 输入点位（`tags.read`，每 tick 全读 10 个不短路）

| 点位 | 含义 | 单位 / 约束 |
| --- | --- | --- |
| `GENSET_KW` | 发电机当前输出功率 | kW，0..1.5×额定 |
| `SHORE_CONNECTED` | 岸电接入标志 | 必须是 0 或 1 |
| `SHORE_KW` | 岸电输入功率 | kW，>=0；未接入时须为 0 |
| `LOAD_KW` | 全船负载功率 | kW，>=0 |
| `BATTERY_SOC_PCT` | 电池 SOC | %，0..100 |
| `FUEL_FLOW_LPH` | 燃油流量 | L/h，0..10000；发电机 0 时须为 0 |
| `SPEED_KN` | 航速 | kn，0..50 |
| `DT_S` | 本 tick 时长 | s，>0 且 <= `max_dt_s` |
| `VOYAGE_RESET` | 航次累计清零标志 | 必须是 0 或 1 |
| `DATA_AGE_S` | 样本年龄 | s，0..`max_age_s` |

任一读失败 / quality 非 `good` / 非有限数 / 越界 / 联锁不一致 /
配置非法 / 状态污染 → fail-closed：`valid=false`、`mode=invalid`、
`alarm=data_invalid`、`load_shed_tier=0`、其余数值 0；`voyage_*` 输出
状态中既有值不推进、不清零；`fuel_per_nm` / `sfc_g_per_kwh` 输出 `-1`。

## 输出点位（`points.publish`）

| 点位 | 含义 |
| --- | --- |
| `app.marine-pack.mode` | 0=invalid,1=shore,2=genset,3=hybrid_assist,4=battery_only,5=shore_genset |
| `app.marine-pack.genset_load_pct` | 发电机负载率 = `GENSET_KW / genset_rated_kw * 100` |
| `app.marine-pack.battery_power_kw` | 电池建议功率：+放电 / -充电（建议值） |
| `app.marine-pack.shore_import_kw` | 岸电输入功率（未接入为 0） |
| `app.marine-pack.load_shed_tier` | 建议切除非重要负载等级：0/1/2（仅建议） |
| `app.marine-pack.voyage_fuel_l` | 航次累计燃油（估算，L） |
| `app.marine-pack.voyage_energy_kwh` | 航次累计负载用电（kWh） |
| `app.marine-pack.voyage_distance_nm` | 航次累计航程（nm） |
| `app.marine-pack.fuel_per_nm` | 每海里燃油（L/nm）；无航程为 -1 |
| `app.marine-pack.sfc_g_per_kwh` | 发电机比油耗（g/kWh，估算）；无发电量为 -1 |
| `app.marine-pack.alarm` | 0=ok,1=warn,2=critical,3=data_invalid |
| `app.marine-pack.valid` | 1=本 tick 有效，0=fail-closed |

每 tick 一行日志，含 `marine-pack` 与符号名 `mode=`/`alarm=`。

## 配置项（`marine_config_t`，默认见 `marine.c` 的 `marine_default_config`）

| 字段 | 默认 | 校验 / 含义 |
| --- | --- | --- |
| `genset_rated_kw` | 1000 | >0，发电机额定功率 |
| `shore_capacity_kw` | 500 | >0，岸电容量 |
| `soc_reserve_pct` | 30 | 0<=reserve<charge_target，SOC 储备下限 |
| `soc_charge_target_pct` | 80 | <=100，充电目标 |
| `battery_max_charge_kw` | 100 | >0，最大充电功率 |
| `battery_max_discharge_kw` | 150 | >0，最大放电功率 |
| `assist_load_pct` | 85 | 0<assist<shed，辅助/充电余量阈值（%） |
| `shed_load_pct` | 95 | <=110，建议切负载阈值（%） |
| `fuel_density_kg_per_l` | 0.85 | >0，燃油密度（占位估算口径） |
| `max_age_s` | 60 | >0，最大样本年龄 |
| `max_dt_s` | 3600 | >0，最大 tick 步长 |

全部字段必须有限；任一非法或 config 为 NULL → fail-closed。

## 决策规则（`marine_evaluate`，纯函数）

1. 校验 config / state（四个累积量须有限且 >=0）/ 输入范围与联锁；
   任一失败即 fail-closed 且 `next_state` 不推进。
2. `VOYAGE_RESET=1` 先清零四个累积量，再按 `dt/3600` 积分燃油、负载
   能量、发电机能量（内部，不 publish，供 SFC）、航程。
3. `genset_load_pct = genset / rated * 100`；mode：接入岸电且 genset=0
   → shore；接入且 genset>0 → shore_genset（`load_pct > assist` 则
   hybrid_assist）；未接入且 genset>0 → `load_pct > assist` ? hybrid_assist
   : genset；未接入且 genset=0 → battery_only。
4. 电池建议：hybrid_assist 在 `soc>reserve` 时放电
   `min(max_discharge, genset - rated*assist/100)` 否则 0；shore 在
   `load>shore_cap` 时 `soc>reserve` 则放电 `min(max_discharge,
   load-shore_cap)`，否则 `load<=shore_cap` 且 `soc<charge_target` 时
   充电 `min(max_charge, shore_cap-load)`（取负）；genset 在
   `soc<charge_target` 时充电 `min(max_charge, rated*assist/100-genset)`
   （差额为正才充）；shore_genset 为 0；battery_only 在 `soc>reserve`
   时放电 `min(max_discharge, load)`，否则 0。
5. `load_shed_tier`：genset/hybrid_assist/shore_genset 时
   `load_pct>=shed`→2、`assist<load_pct<shed`→1；shore 时
   `load>shore_cap+max_discharge`→2、`shore_cap<load<=...`→1；
   battery_only 时 `load>max_discharge || soc<=reserve`→2、
   `soc<=reserve+10`→1；其余 0。
6. `alarm`：tier=2 或 `load_pct>100` 或 (battery_only 且
   `soc<=reserve`) → critical；否则 tier=1 或 battery_only 或
   `soc<=reserve` 或 (`genset>0` 且 `FUEL_FLOW_LPH=0`，流量计疑似失效)
   → warn；否则 ok。
7. `fuel_per_nm = distance>0 ? fuel/distance : -1`；
   `sfc_g_per_kwh = genset_energy>0 ? fuel*density*1000/genset_energy : -1`。

## 二开路径（不超过一页）

1. **换品牌**：修改 `profiles/*.yaml` 的 `address`（`unit_id`/`fc`/`addr`/
   `reg_type`/`count`）、`scale`、`min`/`max`（保持 `reg_type` 宽度与
   `count` 一致、全部 `access: RO`），南向适配器把设备寄存器映射到
   下列输入 tag 名；**决策核 `marine.c/.h` 不改**。改完跑
   `hx schema validate <yaml>` 与 `hx schema gen <yaml> -o <gen-dir>`，
   并按厂商手册逐项核对地址。两份示例 Profile 均为 `UNCHECKED` 占位
   （`marine-genset-brand-a.yaml` handles 7001..7010，
   `marine-battery-bms-brand-b.yaml` handles 8001..8010，互不冲突）。
2. **改阈值**：编辑 `marine.c` 的 `marine_default_config`（默认配置，
   壳层使用），或在直接调用 `marine_evaluate` 时传入自己的
   `marine_config_t`（越界配置会被 `marine_config_valid` 拒绝并
   fail-closed）。
3. **改策略**：`marine_evaluate` 为纯函数，固定求值顺序；状态
   `marine_state_t` 由调用方持有，可单测/回放。
4. **验证**：

```sh
gcc -std=c11 -Wall -Wextra -Werror catalog/seeds/marine-pack/marine.c \
  catalog/seeds/marine-pack/marine_test.c -lm -o /tmp/marine_test && /tmp/marine_test
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  catalog/seeds/marine-pack/marine.c catalog/seeds/marine-pack/marine_test.c \
  -lm -o /tmp/marine_test_asan && /tmp/marine_test_asan
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'marine-pack'))"
python3 catalog/check_catalog.py
```
