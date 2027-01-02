# carbon-metering-pack（能耗监测 + 碳计量上报包）

能耗 / 碳排放计量原生 .eapp 种子（ABI v2 native，核心零改动）：从宿主点位读
5 路合成累计表计量 + 合成时钟，在应用内按配置的 TOU 时段累积峰/平/谷电量与
水/气/热用量，按**可配置占位因子**换算碳排放，生成上报包并缓存，通过手写
MQTT 3.1.1 QoS0 发到 `edgec/carbon/report`。

- 纯核：`carbon_metering.h` / `carbon_metering.c`（无 SDK、无堆、无文件、无锁、
  无可写全局；状态由调用方持有）
- 宿主胶水：`carbon_metering_app.c`（ABI v2 点位读写 + 手写 MQTT QoS0）
- 测试：`carbon_metering_test.c`（gcc-run 手算对账 + 负向，打印证据，末行 `PASS`）
- manifest：`manifest.json`（`entry_sha256` 为 64 个 0 占位，打包时填充）

> **⚠ 碳排放因子是占位值（PLACEHOLDER）**：默认配置里的 `0.5 kg/kWh`（电）、
> `0.25 kg/m3`（水）、`2.0 kg/m3`（气）、`50.0 kg/GJ`（热）只是为了让种子可
> 运行、测试可手算，**不是现行官方因子，也不是权威标准数字**。上线前必须把
> `cm_default_config`（或产品配置注入的 `cm_config_t`）替换为当地最新官方发布
> 的排放因子；上报 JSON 的 `factor_source` 固定为 `"placeholder-config"`，提醒
> 下游该包不是权威核算结果。
>
> 默认 TOU 示例（谷 00-06、平 07-09/12-17/21-23、峰 10-11/18-20）同样仅为示例，
> 上线前须按当地电价 / 分时表重整定。默认 `max_delta_per_sample` 须按表计量程
> 与采样周期重整定。

## 输入 / 输出点位

输入（`tags.read`，每 tick 全部读取，不短路）：

| 点位 | 含义 | 合成示例 |
| --- | --- | --- |
| `ELEC1_KWH` | 电表 1 累计读数 kWh（通道 0） | 合成累计值 |
| `ELEC2_KWH` | 电表 2 累计读数 kWh（通道 1） | 合成累计值 |
| `WATER_M3` | 水表累计读数 m³（通道 2） | 合成累计值 |
| `GAS_M3` | 气表累计读数 m³（通道 3） | 合成累计值 |
| `HEAT_GJ` | 热表累计读数 GJ（通道 4） | 合成累计值 |
| `EPOCH_S` | 合成时钟（Unix 秒），`ts_ms = EPOCH_S * 1000` | 本地日基线 `1798732800` = 2027-01-01 00:00 +08 |

输出（`points.publish`，依次发布）：

| 点位 | 含义 |
| --- | --- |
| `app.carbon-metering-pack.carbon_kg_total` | 累计碳排 kg（Σ delta × factor） |
| `app.carbon-metering-pack.elec_peak_kwh` | 电峰段累计 kWh |
| `app.carbon-metering-pack.elec_flat_kwh` | 电平段累计 kWh |
| `app.carbon-metering-pack.elec_valley_kwh` | 电谷段累计 kWh |
| `app.carbon-metering-pack.queued_reports` | 当前上报队列深度（发送后） |
| `app.carbon-metering-pack.dropped_reports` | 队列满丢最旧包的累计次数 |

某输入点读失败或 quality 非 `good`：该通道以 `quality_good=0` 喂 `cm_sample`
（计入 `rejected_bad`），不产生假增量。`EPOCH_S` 坏时整 tick 不采样、不生成
报告，只发布当前累计并 log warn（fail-closed）。

## 配置项（`cm_config_t` / `cm_default_config`）

- `channel[8]`：`{enabled, kind(ELEC/WATER/GAS/HEAT), factor_kg_per_unit, max_delta_per_sample}`；
  默认通道 0/1 电、2 水、3 气、4 热，5-7 disabled。
- `tou[24]`：本地小时 -> `VALLEY/FLAT/PEAK`（默认见上；改电价表只改此表）。
- `tz_offset_min`：本地时区偏移分钟，默认 `+480`（UTC+8），合法范围 `[-720, 840]`。
- 报告队列容量编译期固定 `CM_REPORT_QUEUE_CAP = 16`。
- 因子替换路径：调用方传自定义 `cm_config_t` 给 `cm_init()`（产品侧配置注入），
  或修改 `cm_default_config`；无论哪种，`factor_source` 都只是固定标签
  `"placeholder-config"`，不代表真实标准来源，上线前应改为可追溯的官方因子来源
  标识并同步评审。

## 上报 JSON 与 topic

MQTT 3.1.1 手写 QoS0：`CONNECT(client_id="edgec-carbon-metering-pack")` ->
逐包 `PUBLISH` 到 `topic="edgec/carbon/report"` -> `PINGREQ/PINGRESP` ->
`DISCONNECT`。socket 连接/收发超时 2 s。环境变量：
`EDGEC_CARBON_MQTT_HOST`（默认 `127.0.0.1`）、`EDGEC_CARBON_MQTT_PORT`（默认
`1883`）、`EDGEC_CARBON_MQTT_DISABLE=1` 跳过发送只入队。

JSON 字段名固定（数值 `%.4f`）：

```json
{"schema":"carbon-metering-pack/v1","seq":1,"ts_ms":1798770600000,
 "elec_peak_kwh":20.0000,"elec_flat_kwh":10.0000,"elec_valley_kwh":14.0000,
 "elec_total_kwh":44.0000,"water_m3":3.0000,"gas_m3":1.5000,
 "heat_gj":0.2000,"carbon_kg_total":35.7500,"dropped_reports":0,
 "rejected_jump":0,"rejected_clock":0,"rejected_bad":0,
 "factor_source":"placeholder-config"}
```

`queued` 是生成时队列深度（含本包），在 C 结构体中，不进入 JSON。

## 断网缓存与重传语义

- 队列容量 16（编译期固定）。`cm_make_report()` 生成新包并入队；队列满时丢弃
  **最旧**包、`dropped_reports++`，新包入队（丢弃计数随后续包上报）。
- `cm_queue_peek()` 只看队头不弹出；`cm_queue_pop()` 仅在发送成功后调用。
- 胶水层每次成功建立连接后，一次连接内发完队列中全部包（逐包 send 成功后
  pop）；`PINGREQ/PINGRESP` 后 `DISCONNECT`。connect/send 失败不 pop，队列保留，
  下 tick 重传（传输胶水层 at-least-once）。
- **QoS0 边界**：QoS0 没有 broker ack / 持久会话，send 成功只表示已写入本地
  socket，不保证 broker 或下游收到；重复上报由下游按 `seq` 去重。不是 exactly-once。
- `EDGEC_CARBON_MQTT_DISABLE=1` 时只入队不发送（用于离线演练）。

## 负向语义表（fail-closed，均不更新基线与累计，只计对应计数器）

| 情况 | 状态码 | 计数 | 说明 / 恢复 |
| --- | --- | --- | --- |
| 首样本 | `CM_SAMPLE_BASELINE` | — | 只建基线，不计增量 |
| `delta == 0` | `CM_SAMPLE_ACCEPTED` | — | 正常接受，更新 ts 与基线 |
| `delta < 0` 或 `delta > max_delta_per_sample` | `CM_SAMPLE_REJECTED_JUMP` | `rejected_jump` | 表计回滚/更换/跳变；基线保持旧值，下一正常样本与旧基线比对恢复 |
| `ts_ms <=` 该通道上次接受 ts | `CM_SAMPLE_REJECTED_CLOCK` | `rejected_clock` | 时钟回拨/重复时间戳 |
| quality 非 good、读数非有限或 `<0`、通道越界/disabled | `CM_SAMPLE_REJECTED_BAD` | `rejected_bad` | 坏数据拒绝 |
| 配置非法（enabled 通道 factor 非有限或 `<=0`、`max_delta` 非有限或 `<=0`、kind 非法、任意 TOU 小时值非法、tz 越界 `[-720,840]`、无 enabled 通道） | `cm_init != CM_INIT_OK` | — | state 置 invalid；后续 sample/report 全部拒绝 |
| `cm_report_json` 缓冲不足（含无 NUL 余量） | 返回 `-1` | — | 绝不静默截断，不写入缓冲 |
| 空队列 peek/pop | 返回 `-1` | — | — |

## 如何换表计品牌

南向表计品牌/协议不走本种子：由南向适配器/点位映射把该品牌的累计读数映射到
上面 6 个合成点（5 路累计量 + `EPOCH_S`）即可，纯核与胶水不用改。换表量程/采样
周期时同步调整对应通道 `max_delta_per_sample`；换当地电价表只改 `tou[24]`；
换当地官方碳因子只改 `factor_kg_per_unit` 并重新评审因子来源标识。

## 边界诚实

- **未真机、未接真实表计、未接真实 MQTT broker、未接真实碳平台**：测试与 CI
  使用合成点位 + loopback fake broker；`manifest.json` 的 `egress` 只声明
  `localhost`，真实部署必须把实际 broker 主机加入 allowlist。
- 默认因子为 **PLACEHOLDER**、非现行官方因子、非权威标准数字；上线前须按最新
  官方发布因子替换并评审。
- 6 个点位均为合成点位；`entry_sha256` 为 64 个 0 占位，打包/签名时填充；种子
  不进 product 闭包。
- **区间末端归桶近似**：增量按样本时刻所在本地小时归入 TOU 桶；若采样周期跨越
  时段边界，整段增量会归到末样本时刻的时段（近似）。建议采样周期显著小于时段
  边界间隔（如 15 分钟以内），需要精确分时计量应在表计侧提供分时累计值。
- 热值/水/气等按配置因子直接乘增量；不做法定碳核算、不处理因子按年/按区域
  切换；不做多租户/多站点聚合。
- `cm_report_json` 数值固定 `%.4f`，极小增量可能显示为 0；核心内累计仍是 double。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：能耗监测与碳计量上报场景，按配置化 TOU 时段累计电/水/气/热用量与碳排，并经手写 MQTT QoS0 断网缓存上报。
- 不支持：不接真实表计或真实 MQTT broker/碳平台，不做法定碳核算、因子按年/区域切换、多租户/多站点聚合；不实现 Modbus 协议栈，默认碳因子仅为 PLACEHOLDER 占位。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 5 路累计表 + EPOCH_S）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 表计模板、egress 仅 localhost。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host（loopback fake broker）场景 `carbon-metering-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实表计/平台。

## 本地验证

```sh
# 纯核 + 测试（-Werror，打印手算证据，末行 PASS）
gcc -std=c11 -Wall -Wextra -Werror \
  catalog/seeds/carbon-metering-pack/carbon_metering.c \
  catalog/seeds/carbon-metering-pack/carbon_metering_test.c -lm -o /tmp/cmt && /tmp/cmt
# ASAN + UBSAN
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/carbon-metering-pack/carbon_metering.c \
  catalog/seeds/carbon-metering-pack/carbon_metering_test.c -lm -o /tmp/cmt_asan && /tmp/cmt_asan
# manifest schema
python3 -c "import sys; sys.path.insert(0,'catalog'); import check_catalog; print(check_catalog.manifest_schema_errors('catalog/seeds/carbon-metering-pack/manifest.json'))"
# 单独 harness 场景（fake host + loopback fake broker）
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'carbon-metering-pack'))"
# catalog 全量（sprint 上限 32，种子登记后应全过）
python3 catalog/check_catalog.py
```
