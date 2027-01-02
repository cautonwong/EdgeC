# basestation-energy-pack（种子 .eapp）

基站市电 / 油机 / 蓄电池 / 光伏混合供电监测原生 .eapp 种子（ABI v2
native）：

- 纯决策核：`basestation_energy.h` / `basestation_energy.c`（纯 C11，无 IO、
  无时钟、无堆、无可写全局；状态由调用方 `basestation_energy_state_t` 持有）
- 宿主胶水：`basestation_energy_app.c`（ABI v2，resolve / read / publish / log）
- 手算对账测试：`basestation_energy_test.c`（期望值按规格手推，含负向）
- manifest：`manifest.json`（`entry_sha256` 为 64 个 0 占位，打包时填充）

## 输入点位（`tags.read`，每 tick 全读 8 个不短路）

| 点位 | 含义 | 符号 / 单位 |
| --- | --- | --- |
| `GRID_AVAILABLE` | 市电可用 | 非 0=可用 |
| `LOAD_KW` | 负载功率 | >= 0，kW |
| `PV_KW` | 光伏发电功率 | >= 0，kW |
| `BATTERY_SOC_PCT` | 蓄电池 SOC | 0..100，% |
| `FUEL_PCT` | 油机油箱余量（**选百分比口径**，0..100 %） | % |
| `GENSET_RUNNING` | 油机运行反馈 | 非 0=运行 |
| `NOW_S` | 时钟秒数；小时 = `fmod(now_s, 86400)/3600` | s（本地换算由调用方给） |
| `DATA_AGE_S` | 输入样本年龄 | >= 0，s |

照 ess 坏质量口径：任一读失败 / host quality 非 `good` / 非有限数 →
`quality_good=false` → 决策核 fail-closed（`valid=false`、
`alarm=data_invalid`、`genset_cmd=hold`、`backup_hours=-1` 哨兵、其余数值 0）。
越界（SOC 不在 0..100、load/pv/fuel/now/age 为负或超界、`age > max_age_s`）
同样 fail-closed，且不推进油机计时状态。

## 输出点位（`points.publish`，依次发布）

| 点位 | 含义 |
| --- | --- |
| `app.basestation-energy-pack.mode` | 枚举数值：`0=invalid, 1=grid, 2=battery, 3=genset, 4=pv_surplus` |
| `app.basestation-energy-pack.backup_hours` | 后备时长估算 h；`pv>=load` 或超上限→ `999.0` 哨兵，故障→ `-1.0` 哨兵 |
| `app.basestation-energy-pack.usable_kwh` | `max(soc-reserve,0)/100*capacity` |
| `app.basestation-energy-pack.net_load_kw` | `max(load-pv,0)` |
| `app.basestation-energy-pack.battery_power_kw` | +放电 / -充电，kW |
| `app.basestation-energy-pack.grid_import_kw` | 市电购电功率，>= 0；断市电恒 0 |
| `app.basestation-energy-pack.genset_cmd` | 枚举数值：`0=hold, 1=start, 2=stop`（仅 publish，不直控） |
| `app.basestation-energy-pack.alarm` | 枚举数值：`0=ok, 1=warn, 2=critical, 3=data_invalid` |
| `app.basestation-energy-pack.valid` | 1=本 tick 输出有效；0=fail-closed |

模式口径：`pv>=load` → `pv_surplus`；市电在其余 → `grid`；断市电且油机
反馈运行 → `genset`（battery 功率记 0，不建模油机给电池充电）；断市电、
油机未运行且 `pv<load` → `battery`。每 tick 日志一行，含
`basestation-energy-pack` 与 `mode= mode / genset_cmd= / alarm=` 符号名。

## 决策规则（与测试逐条对应）

1. **后备时长估算**：`usable=(soc-reserve)/100*capacity`；
   `net=max(load-pv,0)`；`net>0` 时 `backup=min(usable/net, 999.0)`，
   `usable=0` 时 `backup=0`；`net=0` 时 `backup=999.0` 有限哨兵（不除零、
   不输出 inf/nan）。例：capacity=100, soc=60, reserve=20, load=5, pv=1
   → usable=40, net=4, backup=10.0 h。
2. **油机启停**（防频繁启停）：`grid_available=0` 且未运行：`soc<=start`
   且已停 `>= min_off` → `START`，否则 `HOLD`；运行中：`soc>=stop` 且已
   运行 `>= min_run` → `STOP`，否则 `HOLD`；市电恢复且油机运行满
   `min_run` → `STOP`，未满 → `HOLD`（市电在时绝不 `START`）。首 tick 或
   反馈跳变时计时从 0 开始（保守）。例：start=30, soc=28, 已停 600s,
   min_off=300 → START；已停 60s → HOLD。stop=80, soc=85, 已运行 3600s,
   min_run=1800 → STOP；已运行 600s → HOLD。
3. **峰谷/光伏**（时段为 `[start,end)` 左闭右开，`start>end` 表示跨午夜；
   峰谷窗口不得重叠）：
   - 市电在、峰时段、`soc>reserve`：`discharge=min(net, max_discharge)`，
     `battery=+discharge`，`grid_import=net-discharge`。例：load=6, pv=1,
     max_discharge=4, soc=70 → battery=+4, grid_import=1。
   - 市电在、谷时段、`soc<valley_target`：`charge=max_charge`（**剩余可充
     功率口径**：功率上限直接取 `battery_max_charge_kw`，不按能量/时长
     积分，宿主每 tick 重算，SOC 到目标即停），`battery=-charge`，
     `grid_import=net+charge`；有光伏盈余时盈余先充、市电补足差额。例：
     load=3, pv=0, max_charge=3, soc=40, target=80 → battery=-3,
     grid_import=6。
   - 市电在、平时段：`battery=0`，`grid_import=net`；有光伏盈余时
     `grid_import=0`，盈余优先充电 `charge=min(max_charge, surplus)`，
     受 `soc<100`（SOC 上限）约束。例：load=2, pv=4, max_charge=3,
     soc=50 → battery=-2, grid_import=0。
   - 峰时段不充电；`pv>=load` 时峰段电池功率 0。
4. **告警**：`grid_available=0` 时 `backup<critical → CRITICAL`，
   `critical<=backup<warn → WARN`，否则 OK；`fuel_pct<=fuel_warn_pct`
   至少 WARN（市电在/断均适用）；`soc<=reserve` 市电在时至少 WARN、断市电
   时至少 WARN（默认 critical>0 时 backup=0 已级联 CRITICAL）。例：
   capacity=100, soc=25, reserve=20, load=10, pv=0 → backup=0.5 h,
   critical=2 → CRITICAL。

## 配置项（`basestation_energy_config_t`，默认见 `basestation_energy.c`）

| 字段 | 默认 | 含义 |
| --- | --- | --- |
| `battery_capacity_kwh` | 100 | 电池容量 kWh（> 0） |
| `soc_reserve_pct` | 20 | 保留 SOC 下限，`soc<=reserve` 无可放容量 |
| `soc_genset_start_pct` | 30 | 断市电启动油机 SOC 阈值（reserve < start） |
| `soc_genset_stop_pct` | 80 | 油机停机 SOC 阈值（start < stop <= 100） |
| `min_genset_run_s` | 1800 | 最短运行时间 s（防频繁启停） |
| `min_genset_off_s` | 300 | 最短停机时间 s（防频繁启停） |
| `battery_max_charge_kw` | 3 | 最大充电功率（> 0） |
| `battery_max_discharge_kw` | 4 | 最大放电功率（> 0） |
| `valley_charge_target_soc_pct` | 80 | 谷段充电目标 SOC（reserve..100） |
| `peak_start_hour` / `peak_end_hour` | 18 / 22 | 峰时段 hour 窗口 |
| `valley_start_hour` / `valley_end_hour` | 0 / 6 | 谷时段 hour 窗口 |
| `backup_warn_hours` | 6 | 后备时长 WARN 线（> 0） |
| `backup_critical_hours` | 2 | 后备时长 CRITICAL 线（>= 0 且 <= warn） |
| `max_age_s` | 60 | 输入样本最大年龄 s（> 0） |
| `fuel_warn_pct` | 20 | 油量低告警百分比（0..100） |

配置错误（capacity<=0、start>=stop、reserve>=start、min_run/min_off<0、
max_charge/discharge<=0、峰谷窗口非法/重叠、warn/critical 倒置等）：
`basestation_energy_config_valid()` 返回 false，`basestation_energy_evaluate()`
返回 invalid 决策（不产出指令）。

## 换品牌 / 改阈值路径

- **换品牌/采集接入**：本包只读上述 8 个合成点位，不绑定 Modbus/品牌。
  由南向适配器/点位映射把真实市电、油机、蓄电池 BMS、光伏逆变器和时钟
  映射到这 8 个点位即可，决策核与壳层不改。
- **改阈值/容量/峰谷窗口**：编辑 `basestation_energy.c` 的
  `basestation_energy_default_config`，或直接调用
  `basestation_energy_evaluate()` 时传入自定义 `basestation_energy_config_t`；
  越界配置会被校验拒绝并 fail-closed。上站前按站点电池容量、油机额定功率、
  当地峰谷电价时段重新整定默认值。
- **改策略**：决策顺序固定（配置校验 → 输入校验 → 后备估算 → 功率/模式 →
  油机指令 → 告警 → next_state），纯函数可直接单测。

## 本地验证

```sh
gcc -std=c11 -Wall -Wextra -Werror \
  catalog/seeds/basestation-energy-pack/basestation_energy.c \
  catalog/seeds/basestation-energy-pack/basestation_energy_test.c \
  -lm -o /tmp/bs_energy_test && /tmp/bs_energy_test
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/basestation-energy-pack/basestation_energy.c \
  catalog/seeds/basestation-energy-pack/basestation_energy_test.c \
  -lm -o /tmp/bs_energy_test_asan && /tmp/bs_energy_test_asan
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'basestation-energy-pack'))"
python3 catalog/check_catalog.py
```

## 边界诚实

- **未真机、未接真实设备**：没有真实市电、油机、蓄电池 BMS 或光伏逆变器
  台架/录波证据；市电、油机、蓄电池、光伏、时钟全部是**合成点位**，测试与
  fake-host 断言仅证明逻辑与状态机口径。
- **指令仅 publish 不直控设备**：`genset_cmd` 与 `battery_power_kw` 只是点位
  输出，不通过任何执行器直接启停油机或控制 PCS/逆变器；实际控制需下游
  执行层自行校验与闭环。
- **SOC / 后备时长为估算口径**：后备时长 = 可用电量（按 SOC 线性折算，
  未建模放电倍率/温度/老化/效率）/ 净负载，不是放电承诺；`pv>=load` 用
  999.0 哨兵表示当前净负载下无电池缺口，并非“无穷大”真实续航。SOC 与油量
  读数为合成值，不做法定计量。
- `entry_sha256` 为 64 个 0 占位，打包/签名时填充；本包是独立种子，**不进
  `products/` 闭包**，不进任何产品主二进制。
- 小时归属按 `fmod(now_s,86400)` 整点窗口判定，`now_s` 若为 UTC epoch 需由
  调用方做本地时区平移；不处理多次峰谷窗口、需求响应、真实油机功率建模或
  电池充放电效率曲线。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：基站市电/油机/蓄电池/光伏混合供电站点的后备时长估算、油机防频繁启停、峰谷削峰填谷与断站分级告警监测。
- 不支持：不直控油机/电池/光伏设备（指令仅 publish 点位），不做真实油机功率建模、电池充放电效率曲线、多次峰谷窗口或需求响应；不声称 Modbus 协议栈实现。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 8 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 模板（上站前须按厂商手册核对）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `basestation-energy-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实油机/电池/光伏/市电。
