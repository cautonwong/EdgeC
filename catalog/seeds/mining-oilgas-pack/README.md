# mining-oilgas-pack（种子 .eapp）— 油气/矿山站场用能与气体报警决策核

油气/矿山站场能量与气体报警种子：抽油机（pumpjack）、压缩机（compressor）、
通风机（vent fan）三路负荷聚合、需量上限余量/建议削减（仅建议）、
累计电量与峰值保持、CH4（%LEL）/H2S（ppm）分级报警。纯 C11 决策核：
无堆分配、无文件/网络 IO、无时钟、无可写全局。

## 边界诚实声明（重要）

- **占位种子，不是现场验证设备**：所有阈值/地址/scale 均为示例占位，
  全部为合成数据，无真实设备/真实站点证据；`entry_sha256` 为 64 个 0
  打包占位；**不进 `products/` 闭包**，不参与产品构建。
- **Profile 为 UNCHECKED 占位**：`profiles/` 下四份 YAML 的地址、scale、
  reg_type、功能码均未经厂商手册/真机核验，上站前必须按厂商手册逐项
  填写并重新 `hx schema validate/gen`。
- **不是防爆设备，不能替代安全仪表系统（SIS）**：本种子不声称任何
  防爆/功能安全认证；气体输出仅为**报警面**（level 0/1/2/3），
  **没有任何联锁、跳闸、切断或控制写**（`tags.write=[]`，全部 Profile
  点位仅 RO）。现场安全联锁必须由独立 SIS/硬接点承担。
- **阈值必须按现场法规与自身安全评估重定**：默认 CH4 20/40 %LEL、
  H2S 10/20 ppm、需量 120 kW、stale 5000 ms 只是示例，不得直接作为
  现场报警定值。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：油气/矿山站场抽油机/压缩机/通风机负荷聚合、需量余量/建议削减、累计电量峰值与 CH4/H2S 分级报警。
- 不支持：仅报警面，无联锁/跳闸/切断或控制写；不是防爆设备，不能替代安全仪表系统（SIS）；不接真实设备/站点，不实现 Modbus 协议栈。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 5 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下四份 UNCHECKED Modbus 模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `mining-oilgas-pack`；未真机，profiles 为 UNCHECKED 模板，全部为合成数据。

## 文件与构建

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 native manifest（最小权限） |
| `mining_oilgas.h` | 公共类型/原因枚举/默认配置/接口 |
| `mining_oilgas.c` | 纯 C11 决策核 |
| `mining_oilgas_test.c` | 手算对账 + 负向测试（gcc-run） |
| `mining_oilgas_app.c` | .eapp 宿主壳层（SDK resolve/read/publish/log，1 tick = 60 s） |
| `profiles/*.yaml` | 四份设备映射占位（UNCHECKED，全 RO） |

```sh
PKG=catalog/seeds/mining-oilgas-pack
gcc -std=c11 -Wall -Wextra -Werror $PKG/mining_oilgas.c \
    $PKG/mining_oilgas_test.c -o /tmp/test_mining_oilgas && /tmp/test_mining_oilgas
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    $PKG/mining_oilgas.c $PKG/mining_oilgas_test.c \
    -o /tmp/test_mining_oilgas_san && /tmp/test_mining_oilgas_san
```

CI 接线：`ci/scripts/check_eapp_ci.py::mining_oilgas_pack()`（manifest
schema + 普通构建运行 + ASAN/UBSAN 构建运行）。

fake-host 端到端：`eapp-host-run` 场景 `mining-oilgas-pack`
（`mining_oilgas_app.c` + `mining_oilgas.c` + `sdk/c/edge_app_sdk.c`），3 tick
断言正常聚合、需量超限建议削减+气体报警边界与坏质量 fail-closed：
`python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'mining-oilgas-pack'))"`。

## 输入点位（`tags.read`）

| 点位 | 含义 | 单位/约束 |
| --- | --- | --- |
| `PUMPJACK_KW` | 抽油机功率 | kW，>=0；离线时按键不计入 |
| `COMPRESSOR_KW` | 压缩机功率 | kW，>=0；离线时按键不计入 |
| `VENT_FAN_KW` | 通风机功率 | kW，>=0；离线时按键不计入 |
| `CH4_PCT_LEL` | 甲烷浓度 | %LEL，>=0；>100 判超量程（level=2，仍 valid） |
| `H2S_PPM` | 硫化氢浓度 | ppm，>=0；>100 判超量程（level=2，仍 valid） |

核的 `mining_oilgas_input_t` 另含三个 online 标志、`gas_online`、
`age_ms`、`inputs_valid`（host 质量）与 `dt_s`。

## 输出点位（`points.publish`）

| 点位 | 含义 |
| --- | --- |
| `app.mining-oilgas-pack.total_kw` | 在线负荷合计（离线负荷排除） |
| `app.mining-oilgas-pack.energy_kwh` | 累计电量：`+= total_kw*dt_s/3600` |
| `app.mining-oilgas-pack.peak_kw` | 峰值保持：`max(peak, total_kw)` |
| `app.mining-oilgas-pack.headroom_kw` | 带符号余量 `demand_cap_kw - total_kw` |
| `app.mining-oilgas-pack.shed_advisory_kw` | `max(0, total_kw - cap)`，**仅建议，不执行控制** |
| `app.mining-oilgas-pack.gas_alarm_level` | `max(ch4_level, h2s_level)`：0 正常/1 警告/2 报警/3 未知故障 |

核输出还含 `ch4_level`、`h2s_level`、`degraded`（任一负荷离线）、
`overrange`（气体超量程）与 `reason`（`ok` / `degraded_offline` /
`invalid` / `config_error`）。

## 配置项（`mining_oilgas_config_t`，默认见 `mining_oilgas.c`）

| 字段 | 默认 | 约束 |
| --- | --- | --- |
| `demand_cap_kw` | 120 | >0，有限 |
| `ch4_warn_pct_lel` | 20 | >=0，< `ch4_alarm_pct_lel` |
| `ch4_alarm_pct_lel` | 40 | > warn，<=100 |
| `h2s_warn_ppm` | 10 | >=0，< `h2s_alarm_ppm` |
| `h2s_alarm_ppm` | 20 | > warn |
| `stale_limit_ms` | 5000 | >0；`age_ms > stale_limit_ms` 判陈旧 |

## 手算示例（对账口径）

默认配置 `cap=120 kW`。tick1：30+50+20=100 kW，`dt=360 s` ->
`energy=100*360/3600=10.0 kWh`，`peak=100`，`headroom=20`，`advisory=0`，
CH4=10→0、H2S=5→0、overall=0，reason `ok`。tick2：40+60+30=130 kW，
`dt=180 s` -> `energy += 130*180/3600=6.5` 共 `16.5 kWh`，`peak=130`，
`headroom=-10`，`advisory=10`，CH4=25→1、H2S=5→0、overall=1。

分级边界为含端点（`>=`）：CH4 20→1、40→2；H2S 10→1、20→2。
风扇离线时其功率排除（如 30+50+离线999=80 kW），`degraded=true`、
reason `degraded_offline`，电量只按 80 kW 累计。

## 负向与 fail-closed 口径

- **配置错**（任一约束不满足或非有限）：`reason=config_error`、
  `valid=false`、`gas_alarm_level=ch4_level=h2s_level=3`、
  total/headroom/advisory=0，`energy/peak` 冻结在 state 原值不推进。
- **输入无效**（`inputs_valid=false`、任何非有限值、任一负荷 kW<0、
  CH4/H2S<0、`age_ms > stale_limit_ms`、`gas_online=false`、
  `dt_s<=0` 或 `dt_s>3600`）：`reason=invalid`、`valid=false`、
  气体等级=3（坏气体数据绝不报“正常”），其余同上冻结。
- 气体超量程（CH4>100 %LEL 或 H2S>100 ppm）**不是 invalid**：
  该气体 level=2、`overrange=true`、`valid=true`（fail toward alarm）。

## 如何换品牌 Profile / 改阈值

- **换品牌**：只改 `profiles/<file>.yaml` 的 `address`（`unit_id`/`fc`/
  `addr`/`reg_type`/`count`）、`scale`、`unit`、`min`/`max`；寄存器宽度
  须一致（U16/I16=1，U32/I32/F32=2）。本种子全部点位保持 `access: RO`，
  不得添加 RW/联锁控制点。改完 `hx schema validate <yaml>` 与
  `hx schema gen <yaml> -o <gen-dir>` 并按厂商手册逐项核对。
- **改阈值**：直接调用核时传入自己的 `mining_oilgas_config_t`，或改
  `mining_oilgas_default_config`（宿主使用默认配置）；越界配置被
  `mining_oilgas_config_valid` 拒绝并 fail-closed 为 `config_error`。
  现场定值必须依据适用法规与自身安全评估，不得沿用示例值。
