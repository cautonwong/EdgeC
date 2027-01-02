# ev-station-pack — 充电场站能量管理种子（OCPP 转换子集 + 多品牌桩接入）

面向充电场站的能量管理二开种子：OCPP 1.6J 消息转换子集（6 个动作）、
多品牌桩 Profile 占位、变压器容量约束多桩功率分配、峰谷时段封顶、
计费电量累计与 VPP 可调容量上报。纯 C11 核心，零堆分配、无文件/网络 IO、
无可写全局，全部静态有界（最多 16 台桩），整数瓦（W）/瓦时（Wh）全程整数运算。

## 边界诚实声明（重要）

- **OCPP 仅消息转换子集，不是认证实现**：只支持 CALL/CALLRESULT/CALLERROR
  帧编解码和 6 个动作（BootNotification、StartTransaction、StopTransaction、
  MeterValues、RemoteStartTransaction、RemoteStopTransaction），JSON 子集
  为手写有界解析器（整数、基础字符串转义；MeterValues 仅取
  `Energy.Active.Import.Register`/`Wh` 整数）。**无 WebSocket、无 TLS、
  无鉴权/安全 profile、无完整 OCPP profile 协商、无固件管理**。
- **品牌 Profile 为 UNCHECKED 占位**：`brand-a-ac7kw`、`brand-b-dc60kw`
  是自拟占位名，字段（额定功率/枪数/OCPP 版本串/quirk 标志）未经真实
  厂商手册或真机验证，`ev_profile_verification_name()` 明确返回
  `UNCHECKED`。
- **未接真实桩/CSMS**：没有真实充电桩或 OCPP 后端联调；证据口径为
  同进程 loopback 模拟——模拟桩/模拟 CSMS 用 JSON 帧字符串经真实
  编解码器进入管理器，测试期望值按规格独立手算对账。
- `entry_sha256` 为打包占位；本种子不进产品闭包，不改 `products/`。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：充电场站能量管理：OCPP 1.6J 消息转换子集、变压器约束多桩功率分配、峰谷封顶、计费电量与 VPP 可调容量上报。
- 不支持：OCPP 仅为 6 个动作的转换子集，无 WebSocket/TLS/鉴权/完整 profile/固件管理，非认证实现；不接真实充电桩或 CSMS，不实现 Modbus 协议栈。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 2 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 站内总表/充电桩控制器模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `ev-station-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实桩/CSMS。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 manifest（native，C，最小 capabilities） |
| `ev_station.h` | 公共类型、错误码、状态机/分配/VPP/OCPP 接口 |
| `ev_station.c` | 纯 C11 核心：帧编解码、状态机、分配、时段、计费、VPP |
| `ev_station_test.c` | host 测试 main（gcc-run），loopback 场景 + 负向 |
| `ev_station_app.c` | .eapp 宿主壳层（SDK resolve/read/publish/log，固定 02:00 演示配置） |

## 构建与运行

```bash
PKG=catalog/seeds/ev-station-pack
gcc -std=c11 -Wall -Wextra -Werror $PKG/ev_station.c $PKG/ev_station_test.c \
    -o /tmp/test_ev_station
/tmp/test_ev_station

gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    $PKG/ev_station.c $PKG/ev_station_test.c -o /tmp/test_ev_station_san
/tmp/test_ev_station_san
```

CI 接线：`ci/scripts/check_eapp_ci.py::ev_station_pack()`（manifest schema +
普通构建运行 + ASAN/UBSAN 构建运行）。

fake-host 端到端：`eapp-host-run` 场景 `ev-station-pack`（`ev_station_app.c`
+ `ev_station.c` + `sdk/c/edge_app_sdk.c`），3 tick 断言正常分配/VPP、
低余量边界与坏质量 fail-safe 全零：
`python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'ev-station-pack'))"`。

## 输入点位 / 输出点位

- 输入点位（`tags.read`）：`EV_TRANSFORMER_CAPACITY_W`（变压器容量 W）、
  `EV_OTHER_LOAD_W`（场站其他负荷 W）。当前核以配置结构体
  `ev_station_config_t` 传入，宿主接线时映射这两个点位。
- 输出点位（`points.publish`）：
  - `app.ev-station-pack.total_alloc_w`：场站当前总分配功率（W）；
  - `app.ev-station-pack.total_energy_wh`：场站累计计费电量（Wh）；
  - `app.ev-station-pack.vpp_up_w`：`Σ max(0, alloc − guarantee)`；
  - `app.ev-station-pack.vpp_down_w`：可上调量，受变压器硬约束：
    `min(Σ max(0, min(request, rated) − alloc), raw_available − total_alloc)`；
    可突破峰谷时段封顶，但不超过变压器可用功率
    `capacity − other_load − margin`。

## 配置项与如何改阈值

`ev_station_config_t`：`transformer_capacity_w`（必须 >0）、`other_load_w`、
`safety_margin_w`（必须 < 容量，否则 `ev_station_init` 返回 `EV_ERR_CONFIG`）、
`heartbeat_timeout_ms`（>0，`now − last_seen > timeout` 判掉线并释放分配）。

- 可用功率：`raw = max(0, capacity − other_load − margin)`；
  `hour = (now_ms / 3600000) % 24`；`available = raw * cap_pct[hour] / 100`。
- 时段表：`ev_station_set_tariff_hour(st, hour, EV_TARIFF_PEAK/FLAT/VALLEY, cap_pct)`
  改每小时的时段标签与功率上限比例（1..100）；默认峰 50%、平 80%、谷 100%。
- 每桩阈值：`ev_station_set_request(st, pile_id, request_w)`（需求）、
  `ev_station_set_guarantee(st, pile_id, guarantee_w)`（保底）。
- 分配合计：先给每台 Charging 桩 `min(guarantee, min(request, rated))`，
  剩余按 `residual = eff_request − guarantee` 比例水填充，整数取整余数按
  桩槽位序逐瓦分配；非 Charging 桩分配为 0。

## 如何换品牌 Profile

在 `ev_station.c` 的 `EV_PROFILES[]` 增加一条（名称、额定 W、枪数、
OCPP 版本串、quirk 位、`EV_PROFILE_UNCHECKED`），改桩用
`ev_station_add_pile(st, pile_id, "your-profile")`。接入真实品牌前必须
按其手册/真机核验字段并把验证状态升级（当前仅有 UNCHECKED）。

## 负向与 fail-closed 口径

- 畸形帧（截断 JSON、未知动作、消息类型非法、缺字段、负电量、超长帧）
  返回明确错误码，状态与分配不变。
- 心跳超时：桩置 Offline 并释放其功率，其余桩重分配且总和 ≤ 可用。
- 超容量请求：单桩分配 ≤ `min(request, rated)` 且总分配 ≤ 可用。
- 表底倒退（`meterStop < meterStart`、`MeterValues`/`meterStart`/`meterStop`
  小于上次）拒绝、不累计假电量；非法状态迁移拒绝且状态不变。
