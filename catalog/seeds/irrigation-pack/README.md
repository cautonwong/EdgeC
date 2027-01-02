# irrigation-pack（农业灌溉南向接入种子 .eapp）

农业灌溉轮灌控制 + 光伏提水 + 防冻/雨量跳过/防淹/防破管保护的纯 C11
决策核种子（native，ABI v2），附三份品牌 Profile 占位。核心是单步纯函数：
零堆、无文件/网络 IO、无时钟、无可写全局、静态有界（最多 8 区）、全整数运算。

## 边界诚实声明

- **未真机**：未接真实土壤墒情传感器、气象站、水泵、阀门或光伏阵列；
  `irrigation_test.c` 的手算对账只是逻辑证据，不是田间闭环证据。
- **Profile UNCHECKED**：`profiles/` 三份品牌 YAML 的地址/scale/reg_type/
  fc 都是占位，不代表任何厂商真实寄存器表，且**无品牌适配 C 代码**；
  上站前须按厂商手册逐项核对并重新 `hx schema validate/gen`。
- **`entry_sha256` 占位**：manifest 中为 64 个 0，打包/签名时填充。
- **不进 `products/` 闭包**：种子独立于 `products/` 构建，不进任何产品主二进制。
- **水量/能量为估算面**：`volume_total_l` 由配置流量 `flow_l_per_min × 运行秒数`
  推得，`pv_energy_wh` / `grid_energy_wh` 由 `pv_power_w` 与 `pump_rated_w`
  按每 tick 时长估算；**不是计量表计**，不能作为水费/电费结算依据。
- `.eapp` 宿主壳层 `irrigation_app.c` 为演示口径（`MOISTURE_DP` 单 tag 打包
  4 区 10-bit 墒情，1 tick = 60 s），未声称已打包集成；manifest 的
  `tags.read` 命名是宿主接线契约。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：农业灌溉多区轮灌调度、墒情迟滞确认、雨量/预报跳过、防冻、光伏提水暂停与防淹/防破管保护。
- 不支持：不接真实土壤传感器/气象站/水泵/阀门/光伏阵列，无品牌适配 C 代码；水量/能量为估算面，不是计量表计或水费/电费结算依据。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 8 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下三份 UNCHECKED Modbus 模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `irrigation-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实田间设备。

## 文件表

| 文件 | 作用 |
| --- | --- |
| `irrigation.h` | 配置/输入/状态/输出结构、状态码与每条语义注释 |
| `irrigation.c` | 纯 C11 决策核（阈值迟滞+确认、轮灌调度、光伏门、保护、记账） |
| `irrigation_test.c` | 手算对账 host 测试（9 场景，断言失败打印并 exit 非零） |
| `irrigation_app.c` | .eapp 宿主壳层（SDK resolve/read/publish/log，4 区打包演示） |
| `manifest.json` | ABI v2 native manifest（最小权限 tags/points，limits 有界） |
| `profiles/soil-sensor-brand-a.yaml` | 土壤传感器品牌 A 点位映射占位（handle 6101 起） |
| `profiles/weather-station-brand-b.yaml` | 气象站品牌 B 点位映射占位（handle 6201 起） |
| `profiles/pump-valve-brand-c.yaml` | 水泵/阀门品牌 C 点位映射占位（handle 6301 起） |
| `README.md` | 本文件 |

## 构建与运行

```sh
# 普通构建
gcc -std=c11 -Wall -Wextra -Werror \
  catalog/seeds/irrigation-pack/irrigation.c \
  catalog/seeds/irrigation-pack/irrigation_test.c \
  -o /tmp/irrigation_test && /tmp/irrigation_test

# ASAN/UBSAN 构建
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  catalog/seeds/irrigation-pack/irrigation.c \
  catalog/seeds/irrigation-pack/irrigation_test.c \
  -o /tmp/irrigation_test_asan && /tmp/irrigation_test_asan

# catalog 校验 + CI 全量 eapp 门禁
python3 catalog/check_catalog.py
python3 ci/scripts/check_eapp_ci.py
```

fake-host 端到端：`eapp-host-run` 场景 `irrigation-pack`（`irrigation_app.c`
+ `irrigation.c` + `sdk/c/edge_app_sdk.c`），5 tick 断言确认启动、阀故障降级
与坏质量 fail-safe：
`python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'irrigation-pack'))"`。

## CI 接线说明

- `catalog/seeds/index.json` 登记一条 `irrigation-pack`（`eapp-native` /
  `runnable`），`verify` 两项：`manifest-schema` 与 `gcc-run`（两源文件
  `irrigation.c` + `irrigation_test.c`，无外部库）。
- `ci/scripts/check_eapp_ci.py` 新增 `irrigation_pack()`（镜像
  `ev_station_pack()` 形态）：manifest schema 校验 + `gcc` 普通构建运行 +
  `gcc -fsanitize=address,undefined` 构建运行，并在 `main()` 检查列表与成功
  消息中各加一项；未改任何既有函数行为。
- 守卫/门禁逻辑未改，未改 `products/`。

## 输入点位（`tags.read`）

| 点位 | 含义 | 单位 / 符号 |
| --- | --- | --- |
| `IRRIGATION_MOISTURE_DP` | 土壤墒情（每区） | deci-%，有效 `[0,1000]` |
| `IRRIGATION_VALID_MASK` | 墒情采样有效位图（bit i=区 i） | 位图 |
| `IRRIGATION_VALVE_FAULT_MASK` | 阀故障位图 | 位图 |
| `IRRIGATION_PUMP_FAULT` | 泵故障 | 布尔 |
| `IRRIGATION_RAIN_DMM` | 本 tick 雨量 | deci-mm（0.1 mm） |
| `IRRIGATION_AIR_TEMP_DC` | 气温 | deci-°C（0.1 °C） |
| `IRRIGATION_PV_POWER_W` | 光伏当前功率 | W |
| `IRRIGATION_FORECAST_RAIN` | 预报有雨标志 | 布尔 |

`tags.write = []`。测试接口传的是上述语义的整型结构 `irrigation_input_t`
（`valid_mask` 对应 `IRRIGATION_VALID_MASK` 等）。

## 输出点位（`points.publish`）

| 点位 | 含义 |
| --- | --- |
| `app.irrigation-pack.valve_mask` | 阀门开启位图（bit i=区 i 阀开） |
| `app.irrigation-pack.pump_on` | 泵运行（运行区数 > 0） |
| `app.irrigation-pack.running_count` | 当前运行区数 |
| `app.irrigation-pack.degraded_mask` | 降级区位置位（坏值/阀故障/泵故障/未上升闭锁） |
| `app.irrigation-pack.alarm_mask` | 报警区位置位（泵故障/超时停/封顶/未上升闭锁） |
| `app.irrigation-pack.volume_total_l` | 各区当日水量之和（L，估算面） |
| `app.irrigation-pack.pv_energy_wh` | 累计光伏提水电量（Wh，整数累加） |

输出结构还经 `irrigation_output_t.zones[i]` 暴露每区 `volume_today_l`、
`bad_s`、`alarm_episodes`、`run_s`、`off_s`、`dry_confirm` 等记录。
（`grid_energy_wh` 在核心输出结构内暴露，未列入 publish 点位。）

## 配置项（`irrigation_config_t`）

修改阈值：直接改 `irrigation.c` 的 `irrigation_default_config`，或调用方
传自己的 `irrigation_config_t`（非法配置由 `irrigation_config_valid` /
`irrigation_init` 拒绝，后续 tick 返回 `IRRIGATION_ERR_CONFIG` 且状态不变）。

| 字段 | 范围 | 含义 |
| --- | --- | --- |
| `zone_count` | 1..8 | 轮灌区数 |
| `start_moisture_dp` | `0 < start < stop <= 1000` | 启动墒情阈值（deci-%） |
| `stop_moisture_dp` | `start < stop <= 1000` | 停止墒情阈值（deci-%） |
| `confirm_ticks` | >= 1 | 低于 start 连续确认 tick 数 |
| `max_concurrent` | 1..zone_count | 同时运行上限（泵容量约束） |
| `max_starts_per_tick` | 1..zone_count | 每 tick 最多启动区数 |
| `min_on_s` | >= 0 | 正常停最短运行时间（强制停不受限） |
| `min_off_s` | >= 0 | 再启动最短停歇时间 |
| `max_run_s` | > 0 | 单次连续灌溉上限 |
| `daily_volume_cap_l` | > 0 | 每区每日水量上限（L） |
| `flow_l_per_min` | > 0 | 每区流量（L/min，共享配置） |
| `rain_skip_dmm` | >= 0 | 跳过启动的日雨量阈值；0=禁用 |
| `frost_temp_dc` | 任意 deci-°C | 防冻阈值（`<=` 触发强制停） |
| `pump_rated_w` | > 0 | 泵额定功率（W） |
| `pv_min_w` | `0 <= pv_min_w <= pump_rated_w` | 光伏直接提水最小功率门 |
| `grid_assist` | 布尔 | 允许市电补足（门常开） |
| `no_rise_timeout_s` | > 0 | 开机后墒情无上升判定超时 |
| `no_rise_min_dp` | >= 0 | 期望最小上升量（deci-%） |
| `max_jump_dp` | > 0 | 单 tick 墒情跳变上限（超过判坏值） |

## 如何换品牌

1. 只改 `profiles/` 对应 YAML 的 `address`（`unit_id`/`fc`/`addr`/
   `reg_type`/`count`）、`scale`、`unit`、`min`/`max`；**点位 `name` 不变**
   （与 manifest `tags.read` 契约一致），寄存器宽度须一致（U16/I16=1，
   U32/I32/F32=2，U64/I64/F64=4）。
2. 改完运行：
   `hx schema validate <yaml>` 与 `hx schema gen <yaml> -o <gen-dir>`，
   并按厂商手册逐项核对地址；当前三份均为 UNCHECKED 占位。

## 决策与降级语义摘要

- **坏值 fail-closed**：采样无效/越界/跳变 -> 该区阀关、需求与确认清零、
  `sensor_bad+degraded` 置位、`bad_s += dt`、不更新 prev、不做阈值决策；
  全部区坏值 -> `pump_on=0`。
- **迟滞 + 确认**：`moisture < start` 连续 `confirm_ticks` 才置需求；
  `moisture >= stop` 清需求并清确认；`start <= moisture < stop` 清确认但
  保持需求（运行中回升过 start 不停，到 stop 才停）。
- **雨量/预报跳过**：`rain_today_dmm` 逐 tick 累加；达到 `rain_skip_dmm`
  （>0 时）或 `forecast_rain` 为真时**仅禁止新启动**；已运行区继续到
  stop/上限（本种子的明确选择）。`new_day` 清 `rain_today_dmm`。
- **防冻**：`air_temp_dc <= frost_temp_dc` 禁止新启动并强制停已运行区，
  需求保留。
- **轮灌**：候选 = 健康、有需求、未运行、未闭锁、`off_s >= min_off_s`
  （初始视为久停）；墒情最低优先，并列按 ring cursor 环距离，每次启动后
  cursor 移到该区+1；每 tick 启动数 <= `max_starts_per_tick`，运行总数
  <= `max_concurrent`。保护性关阀先于启动选择，腾出的容量同 tick 可复用。
- **光伏门**：`pv_power_w >= pv_min_w || grid_assist` 才允许泵运行；门关时
  禁止新启动、已运行区暂停（阀关、`paused_mask`、需求保留、`off_s` 从暂停
  起计，恢复仍受 `min_off_s` 约束）。能量按整数分子累加后 `/3600` 取整；
  水量按每运行区 `flow_l_per_min * dt_s` 累加后 `/60`。
- **泵故障**：全阀关、`pump_on=0`、`alarm+degraded` 全体置位、需求保留、
  故障期间禁止启动；清除后按正常调度恢复。单区阀故障仅该区阀关+降级，
  其余区继续轮灌。
- **停机**：正常停需需求已清且 `run_s >= min_on_s`。强制停（不受
  `min_on_s` 约束）：`max_run_s` 到 -> 停+alarm 记 episode+需求与确认清零
  （须重新确认）；日水量封顶 -> 停+`blocked_mask` 当日禁启+alarm 记
  episode；no-rise 超时且墒情未超过启动时墒情 + `no_rise_min_dp` -> 停+
  当日闭锁+degraded+alarm。
- **`irrigation_new_day()`**：清 `rain_today_dmm`、各区当日水量/`blocked`/
  no-rise 闭锁/alarm episode 计数；累计能量不清（核心无时钟，宿主在日界调用）。
