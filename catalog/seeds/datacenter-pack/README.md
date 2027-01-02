# datacenter-pack（数据中心中小机房配电监测种子）

中小机房配电单窗口监测 .eapp 种子（ABI v2 native，核心零改动）：双路市电
（A/B 馈线有功）、UPS 输入/输出、列头柜（PDU）IT 总负载与 4 条三相支路
电流监测；计算 PUE、支路过载与三相不平衡告警，并做**配置化近似的** UPS
后备时间估算。纯 C11 核无堆、无锁、无可写全局、无状态，输出调用方提供。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 manifest（native，C，最小 capabilities，无 egress） |
| `datacenter_pack.h` | 规格/接口：配置、输入、输出、报警位、近似公式 |
| `datacenter_pack.c` | 纯核：PUE / 支路负载与不平衡 / 报警 / 后备时间估计 |
| `datacenter_pack_app.c` | 宿主胶水：读 18 点位、调核、发布 6 点位、log |
| `datacenter_pack_test.c` | gcc-run 手算对账 + 负向（打印手算证据，末行 PASS） |

## 输入点位（`tags.read`，每 tick 全读，不短路）

| 点位 | 含义 | 范围 / 单位 |
| --- | --- | --- |
| `DC_FEED_A_W` / `DC_FEED_B_W` | 双路市电 A/B 馈线有功功率 | W，`[0, 1e9]` |
| `DC_UPS_INPUT_W` | UPS 输入有功功率 | W，`[0, 1e9]`（电池模式可为 0） |
| `DC_UPS_OUTPUT_W` | UPS 输出有功功率（后备时间负载） | W，`(0, 1e9]` |
| `DC_IT_LOAD_W` | 列头柜/IT 总负载（PUE 分母） | W，`(0, 1e9]` |
| `DC_BRANCH{1..4}_I{A,B,C}_A` | 4 条 PDU 支路三相电流 | A，`[0, 2000]` |

## 输出点位（`points.publish`，依次发布）

| 点位 | 含义 |
| --- | --- |
| `app.datacenter-pack.pue` | `(feed_a_w + feed_b_w) / it_load_w`，有效时 `>= 1.0` |
| `app.datacenter-pack.ups_runtime_min` | UPS 后备时间估算（整分钟向下取整，近似） |
| `app.datacenter-pack.max_branch_load_permille` | 4 支路最大 `round(最大相电流/额定*1000)` |
| `app.datacenter-pack.max_unbalance_permille` | 4 支路最大三相不平衡度 permille |
| `app.datacenter-pack.alarm_flags` | `0x01` 过载、`0x02` 不平衡、`0x04` 后备时间低、`0x08` PUE 高 |
| `app.datacenter-pack.status_code` | `0` 正常；`1` 坏质量/读失败/核报错（其余五点发 0） |

## 口径与配置（`dcp_config_t` / `dcp_config_default`）

- **PUE**：总设施功率 = 双路市电之和，IT 负载取列头柜/IT 输出，因此分子
  已含 UPS 与制冷损耗。IT 负载 `<=0`、或市电总和 `<` IT 负载（含双路失电、
  PUE 无意义）时整 tick fail-closed。
- **支路负载**：`round_half_up(max(ia,ib,ic) * 1000 / rated_a)`；超过
  `overload_permille`（默认 1000 = 100%）置过载位。
- **三相不平衡**：`round_half_up(max|3*I_phase - sum| * 1000 / sum)`，
  `sum = ia+ib+ic`；全 0 时不平衡 0 且不报警；超过 `unbalance_limit_permille`
  （默认 200 = 20%）置不平衡位。与 taiqu-pack 同公式。
- **UPS 后备时间近似（明示）**：
  `usable_wh = ups_battery_wh * dod/1000 * aging/1000`；
  `ac_wh = usable_wh * efficiency/1000`；
  `runtime_min = floor(ac_wh * 60 / ups_output_w)`。
  模型假设恒功率负载与恒定有效放电平台，**忽略 Peukert 效应、温度、电池
  老化非线性、逆变器效率曲线与断路器级差**；只是工程估算，不是厂商
  放电曲线或保证后备时间。各系数全部可在配置中调整。
- **配置默认值（示例，上站按实际配电柜/电池组重整定）**：支路额定
  `{32,32,16,16} A`；`overload_permille=1000`；`unbalance_limit_permille=200`；
  `pue_alarm_permille=1500`（PUE `>1.5` 报警，严格大于）；`ups_battery_wh=1000`；
  `ups_dod_permille=800`；`ups_efficiency_permille=950`；
  `ups_aging_permille=900`；`runtime_alarm_min=10`（`0` 关闭报警）。
- **改阈值/容量/电池参数**：改 `dcp_config_default()` 或调用方传入自定义
  `dcp_config_t`；改支路数量/接线把 `DCP_BRANCH_COUNT` 与 app 的点位数组
  同步扩展（当前 4 支路为演示口径）。
- **如何换品牌/协议**：品牌配电表、UPS、PDU 不走本种子；由南向适配器/点位
  映射把读数映射到上述 18 个 `DC_*` 点即可，核心与胶水不改。

## 负向与 fail-closed

- 坏数据：任一输入读失败、quality 非 `good`、NaN/负数/超范围（功率 `>1e9`、
  电流 `>2000 A`）→ 整 tick `status_code=1`，其余五点 0，不产假数。
- 测量不一致：IT 负载 `<=0`、UPS 输出 `<=0`、市电总和 `<` IT 负载（含双路
  失电）→ 核返回 `DCP_ERR_RANGE`，输出全零。
- 配置错误：额定电流不在 `[0.1,2000] A`、阈值/DoD/效率/老化越界或非有限、
  电池容量不在 `(0,1e6] Wh` → 返回 `DCP_ERR_CONFIG`，输出全零。
- 空指针 → `DCP_ERR_NULL`。

## 本地验证

```sh
gcc -std=c11 -Wall -Wextra -Werror -O2 \
  catalog/seeds/datacenter-pack/datacenter_pack.c \
  catalog/seeds/datacenter-pack/datacenter_pack_test.c -lm -o /tmp/dcp && /tmp/dcp
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/datacenter-pack/datacenter_pack.c \
  catalog/seeds/datacenter-pack/datacenter_pack_test.c -lm -o /tmp/dcp_asan && /tmp/dcp_asan
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'datacenter-pack'))"
python3 catalog/check_catalog.py --root . --selftest && python3 catalog/check_catalog.py --root .
```

## 边界诚实

- **未真机、未接真实配电表/UPS/PDU/动环平台**：全部证据来自合成点位、
  手算对账与 fake host；不声称计量精度、UPS 厂商标称时间或 PUE 认证。
- 默认支路额定、告警阈值、电池容量/DoD/效率/老化系数均为示例配置，上站
  必须按现场配电柜与电池铭牌/实测重整定；后备时间只是上述配置化近似。
- `entry_sha256` 为 64 个 0 占位，打包/签名时填充；种子不进 `products/` 闭包。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：中小机房双路市电/UPS/PDU 配电监测、PUE 快照、支路过载与三相不平衡告警、配置化 UPS 后备时间近似。
- 不支持：不做能量累计/TOU 计费、谐波/THD 分析、断路器跳闸控制或电池 BMS 精确模型；后备时间为配置化近似，不是厂商放电曲线或保证时间；不实现 Modbus/SNMP/Redfish 驱动。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 17 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 模板（UPS 与配电柜/PDU）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `datacenter-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实配电表/UPS/PDU/动环平台。
