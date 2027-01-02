# coldchain-pack — 冷库 / 冷链群控种子

面向冷库/冷链群控的二开种子：最多 8 间冷库的压缩机群控（需求迟滞、轮换错峰、
谷电预冷、峰时抬设定、`min_on`/`min_off` 防短周期）、化霜避峰调度（同时仅一间、
PEAK 推迟与强制化霜）与温度越限记录面。纯 C11 核心，零堆分配、无文件/网络 IO、
无可写全局，全部静态有界（`COLDCHAIN_MAX_ROOMS = 8`）；温度用 deci-°C（0.1°C）
整数，持续时间用整数秒，全程整数运算。

## 边界诚实声明（重要）

- **未真机、未接真实冷库控制器/传感器**：没有真机台架或真实冷库/传感器联调，
  证据仅为 host 单元测试（手算对账 + 负向）与 ASAN/UBSAN 运行。
- **品牌 Profile 为 UNCHECKED，且无品牌适配代码**：种子里没有冷库控制器品牌
  适配实现；`manifest.json` 不声明任何品牌 profile。真实接入由南向适配器/点位
  映射把每个品牌的温度、门磁、故障、有效位映射到下方 5 个输入点位。
- **温度越限记录面仅为内存累计面**：`excursion_s`、`alarm_episodes`、
  `max_temp_dc`、`sensor_bad_s` 与 `excursion_total_s` 都是易失内存累计，重启
  丢失。**本种子不替代食品安全合规 / HACCP 记录系统**：无持久化、无时间戳
  完整性保证、无审计签名、无不可篡改存储；合规留档须由上位系统另行实现。
- `manifest.json` 的 `entry_sha256` 为 64 个 0 打包占位；本种子不进 `products/`
  产品闭包，不改 `products/`。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：冷库/冷链群控的压缩机轮换错峰、谷电预冷、峰时抬设定、避峰化霜与温度越限内存记录面。
- 不支持：不替代食品安全合规/HACCP 记录系统（无持久化、无时间戳完整性、无审计签名），不声称真机冷库控制器/传感器联调，也不含品牌适配 C 代码。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 5 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 设备模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `coldchain-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实冷库控制器/传感器。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 manifest（native，C，最小 capabilities） |
| `coldchain.h` | 公共类型、错误码、配置/输入/输出与记录面接口 |
| `coldchain.c` | 纯 C11 核心：迟滞需求、启停优先级、化霜调度、越限记录 |
| `coldchain_test.c` | host 测试 main（gcc-run），手算对账 A/B/C/D/E + 负向 |
| `coldchain_app.c` | .eapp 宿主壳层（SDK resolve/read/publish/log，2 房间打包演示） |
| `README.md` | 本说明 |

## 构建与运行

```bash
PKG=catalog/seeds/coldchain-pack
gcc -std=c11 -Wall -Wextra -Werror $PKG/coldchain.c $PKG/coldchain_test.c \
    -o /tmp/test_coldchain
/tmp/test_coldchain

gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    $PKG/coldchain.c $PKG/coldchain_test.c -o /tmp/test_coldchain_san
/tmp/test_coldchain_san
```

CI 接线：`ci/scripts/check_eapp_ci.py::coldchain_pack()`（manifest schema +
普通构建运行 + ASAN/UBSAN 构建运行）。

fake-host 端到端：`eapp-host-run` 场景 `coldchain-pack`（`coldchain_app.c`
+ `coldchain.c` + `sdk/c/edge_app_sdk.c`），3 tick 断言轮换启动、越限累计
不报警与坏质量传感器 bad 降级：
`python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'coldchain-pack'))"`。

## 输入点位 / 输出点位

- 输入点位（`tags.read`，宿主每 tick 映射进 `coldchain_tick()` 参数）：
  - `COLDCHAIN_TARIFF`：电价时段 `VALLEY` / `FLAT` / `PEAK`；
  - `COLDCHAIN_ROOM_TEMP_DC`：每间温度（deci-°C，有效范围 `[-600, 600]`）；
  - `COLDCHAIN_DOOR_MASK`：每间门磁开关位掩码；
  - `COLDCHAIN_FAULT_MASK`：每间压缩机故障位掩码；
  - `COLDCHAIN_VALID_MASK`：每间传感器有效位掩码（0 或越界温度判坏值）。
- 输出点位（`points.publish`，对应 `coldchain_output_t`）：

| 点位 | 含义 |
| --- | --- |
| `app.coldchain-pack.run_mask` | 压缩机运行命令位掩码（化霜/坏值/故障间为 0） |
| `app.coldchain-pack.defrost_mask` | 化霜命令位掩码（同时最多 1 位） |
| `app.coldchain-pack.alarm_high_mask` | 温度越限告警位掩码（连续超限超过延迟+门宽限） |
| `app.coldchain-pack.degraded_mask` | 降级位掩码 = 坏值位 \| 故障位 |
| `app.coldchain-pack.running_count` | 当前运行压缩机数（≤ `max_running`） |
| `app.coldchain-pack.excursion_total_s` | 所有间累计有效温度越限秒数 |

## 配置项（`coldchain_config_t`）

| 字段 | 含义与约束 |
| --- | --- |
| `room_count` | 冷库间数，`1..8` |
| `setpoint_dc` | 设定值（deci-°C），`floor_dc <= setpoint_dc <= alarm_high_dc` |
| `band_dc` | 需求迟滞半带，`>0`；需求置位线 `eff+band`，清除线 `eff-band` |
| `floor_dc` | 谷电预冷有效设定硬下限 |
| `alarm_high_dc` | 越限告警温度线（有效温度严格大于才计越限） |
| `precool_delta_dc` | 谷电预冷下调量，`>=0`；VALLEY 时 `eff=max(floor, setpoint-delta)` |
| `peak_raise_dc` | 峰时抬设定量，`>=0` 且 `setpoint+peak_raise <= alarm_high_dc`；PEAK 时 `eff=setpoint+raise` |
| `max_running` | 同时运行压缩机上限，`1..room_count` |
| `max_starts_per_tick` | 每 tick 最多启动数，`1..room_count`（化霜启动不占此额度） |
| `min_on_s` / `min_off_s` | 最短运行/最短停机秒数（`>=0`；初始视为久停可立即启） |
| `defrost_interval_s` | 化霜周期（`>0`），自上次化霜结束累积 |
| `defrost_duration_s` | 化霜持续秒数（`0 < duration < interval`） |
| `defrost_max_defer_s` | PEAK 推迟化霜的最大逾期秒数（`>=0`） |
| `alarm_delay_s` / `door_grace_s` | 越限告警延迟与门开额外宽限秒数（`>=0`）；告警条件 `continuous > delay + (door_open ? grace : 0)` |

配置非法时 `coldchain_init` 返回 `COLDCHAIN_ERR_CONFIG`，不产出可执行状态；
`dt_s <= 0` 返回 `COLDCHAIN_ERR_DT`，非法 tariff 返回 `COLDCHAIN_ERR_TARIFF`，
两者均不修改状态且输出清零。

## 如何换品牌 / 改阈值

- **换冷库控制器/传感器品牌**：本种子不含品牌适配代码。由南向适配器与点位映射
  （如 `targets/*/mappings` 的设备点位表）把厂商寄存器的温度（换算到 0.1°C）、
  门磁、故障与有效位映射到上述 5 个输入点位；核心代码无需改动。当前无任何
  经真机核验的品牌 Profile（全部为 UNCHECKED 空集）。
- **改阈值（设定/回差/告警线/时间参数）**：宿主构造 `coldchain_config_t`
  传入 `coldchain_init()`（产品侧配置注入），或修改宿主自己的默认配置常量；
  核心不读配置文件，无全局默认表。谷电预冷/峰时抬设定只由 `precool_delta_dc`、
  `floor_dc`、`peak_raise_dc` 与每 tick 传入的 `tariff` 决定。改动后建议同步
  更新 `coldchain_test.c` 的手算期望并重跑普通 + ASAN/UBSAN。

## 调度语义要点

- 需求迟滞锁存每间独立；坏值清需求、不累加 excursion、不更新 `max_temp_dc`。
- 启动候选：有需求、未运行、非坏值、非故障、非化霜、`off_s >= min_off_s`；
  优先级 `excess = temp - (eff+band)` 降序，并列按轮换游标环形距离升序，
  每次启动后游标移到该间下一间。
- 启动选择先于“需求清且满 `min_on_s`”的正常停机，故正常停机释放的容量下一
  tick 才可复用；坏值/故障强制停机在同一 tick 释放容量供其他间按 `max_starts`
  补启。
- 化霜：等待中的间计时继续累积；到期多间取最逾期者、并列取低序号；PEAK 下
  推迟到 `elapsed >= interval + max_defer` 强制；同一 tick 若已有一间化霜结束，
  PEAK 下不在该 tick 叠加下一间强制化霜（顺延至下一 tick）。
- 门开宽限只延长告警判定，不减少 `excursion_s` / `excursion_total_s` 累加。

## 手算对账摘要（`coldchain_test.c`）

- A 轮换错峰：4 间 temps `[50,60,40,35]` 全有需求，逐 tick run_mask
  `0b0010 -> 0b0011 -> 0b0111`（满 3 间），tick4 满员 `starts=0`；tick5 idx1
  降到 5 清需求后停（`0b0101`），tick6 idx3 补启（`0b1101`）。
- B 时段设定：FLAT eff=20（带内 15 不启）、VALLEY eff=0（15>10 启）、
  PEAK eff=40（45 带内不新启，55>50 启）。
- C 化霜避峰：PEAK 下 elapsed 120/180 推迟，240 强制 idx0（`0b01`），
  tick5 结束为 `0`，tick6 idx1 强制 `0b10`；FLAT 下 tick2 idx0（`0b01`）、
  tick3 idx0 结束且 idx1（计时累积到 180）启动（`0b10`）。
- D1 传感器坏值：运行间 `valid=0` 或 `temp=999` → 命令关、坏值/降级位置位、
  excursion 不增、`max_temp` 不记录坏值、其他间可补启。
- D2 门开温升：关门 `continuous` 第 6 tick 达 360>300 告警；开门第 16 tick
  达 960>900 告警，此前 tick15=900 不告警；两情形 excursion 分别为 360/960 秒，
  `alarm_episodes=1`。
- D3 压缩机故障降级：故障运行间命令关并置 fault/degraded；等待间下一 tick
  按 `max_starts` 补启；全部故障 `run_mask=0`。
- D4 配置错误/坏 tick：9 类非法配置 init 拒绝；`dt=0` 与非法 tariff 返回错误
  且状态逐字节不变，随后正常 tick 与无错误对照实例输出/状态完全一致。
- E 防短周期：`dt=30` 下停机后 `off_s=30<60` 不启、`off_s=60` 可启；
  `run_s=30<min_on=60` 时即使需求清除也不提前停。

## 本地验证

```sh
gcc -std=c11 -Wall -Wextra -Werror \
    catalog/seeds/coldchain-pack/coldchain.c \
    catalog/seeds/coldchain-pack/coldchain_test.c -o /tmp/test_coldchain
/tmp/test_coldchain
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    catalog/seeds/coldchain-pack/coldchain.c \
    catalog/seeds/coldchain-pack/coldchain_test.c -o /tmp/test_coldchain_san
/tmp/test_coldchain_san
python3 catalog/check_catalog.py --root .
python3 ci/scripts/check_eapp_ci.py --selftest
```
