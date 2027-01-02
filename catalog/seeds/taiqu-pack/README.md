# taiqu-pack（种子 .eapp）

配电台区单窗口实时整合面（ABI v2 native，核心零改动）：线损率 / 三相
不平衡度 / 光伏群调（过电压限发 + 功率因数调节指令）/ 有序充电
（变压器容量约束分配）。纯核 `taiqu_pack.c/.h` 为定点整数、无堆分配、
无全局可写状态、输出缓冲调用方提供；宿主胶水 `taiqu_pack_app.c` 走
SDK（resolve/read/publish/log，坏质量 fail-closed）；测试
`taiqu_pack_test.c` 为 gcc-run 手算对账（独立推导，非实现输出）。

## 与 taiqu-algo 的分工

- `examples/extension_apps/taiqu-algo`（TAIQU-001）：**时序窗口统计**、
  技术线损残差、异常用电分析（零/突降/尖峰/夜间/卡死/反向），输入是
  多时间窗数组。
- 本包 `taiqu-pack`：**单窗口实时整合面**——由当前窗口的供/售电量、三相
  电流、并网点电压与逆变器/充电桩状态，一次求出线损率、不平衡度、逐台
  逆变器指令与充电桩分配。不重复造时序统计，也不做技术线损模型。

## 输入点位（tags.read）

| 点位 | 含义 | 单位 / 口径 |
| --- | --- | --- |
| `TAIQU_SUPPLY_WH` | 关口/配变总供电量 | Wh（int64） |
| `TAIQU_USER_WH` | 分户电量（演示口径：1 个聚合表） | Wh（int64） |
| `TAIQU_IA_MA` / `TAIQU_IB_MA` / `TAIQU_IC_MA` | 三相电流 | mA，0..2000000 |
| `TAIQU_PV_VOLTAGE_DV` | 光伏并网点电压 | dV（0.1 V），有效域 1000..3000 |
| `TAIQU_PV_RATED_W` | 逆变器额定功率 | W，1..100000000 |
| `TAIQU_BASE_LOAD_W` | 台区基础负荷 | W，>= 0 |
| `TAIQU_CHARGE_DEMAND_W` | 充电桩需求功率 | W，0..100000000 |

## 输出点位（points.publish）

| 点位 | 含义 |
| --- | --- |
| `app.taiqu-pack.loss_rate_permille` | 线损率 ‰（1000 = 100%）；不可信时 0 |
| `app.taiqu-pack.unbalance_permille` | 三相不平衡度 ‰（120/100/80 A = 200） |
| `app.taiqu-pack.pv_limit_w` | 逆变器 Volt-Watt 限发指令 W |
| `app.taiqu-pack.pv_pf_permille` | 功率因数指令 ‰（**负号 = 吸收无功**；1000 = 单位 PF） |
| `app.taiqu-pack.charge_alloc_w` | 充电桩分配功率 W |
| `app.taiqu-pack.status_code` | 0 = 正常；1 = 输入坏质量/读失败/核心报错（其余五点发布 0） |

正常 tick 日志含 `reason=ok` 与关键数值；异常 tick 日志含
`reason=invalid`，发布六点中仅 `status_code=1`，不产出假数。

## 配置项（`taiqu_pack_config_t`，默认值）

| 字段 | 默认 | 含义 |
| --- | --- | --- |
| `min_coverage_permille` | 800 | 有效表计覆盖率下限（‰） |
| `v_watt_start_dv` (V1) | 2420 | Volt-Watt 开始限发电压（dV） |
| `v_watt_stop_dv` (V2) | 2530 | Volt-Watt 限到 0 的电压（dV） |
| `v_pf1_dv` / `pf1_permille` | 2350 / -980 | 第一段 PF 指令（2350 < V <= 2420） |
| `v_pf2_dv` / `pf2_permille` | 2420 / -950 | 第二段 PF 指令（V > 2420） |
| `transformer_rated_w` | 100000 | 配变额定容量 W |
| `reserve_permille` | 100 | 容量预留 ‰ |
| `policy` | `PRIORITY` | 充电分配策略：`PRIORITY`（priority 降序）或 `FAIR`（按需求比例） |

配置校验：`0<=min_coverage<=1000`；`1000<=v_pf1<v_pf2<=V1<V2<=3000`；
`pf1/pf2 ∈ [-1000,-800]`；`transformer_rated_w>0`；`0<=reserve<=900`；
`policy` 合法。任一不合规返回 `ERR_CONFIG`，输出与两个输出数组全部清零
（fail-closed）。

## 改阈值与策略路径

- 改阈值/容量/策略：修改 `taiqu_pack.c` 中 `taiqu_pack_config_default`
  或由调用方传入自定 `taiqu_pack_config_t`；算法核不写死业务阈值。
- 改 Volt-Watt 曲线/功率因数曲线：在 `taiqu_pack.c` 的光伏群调段按
  `cfg->v_watt_start_dv/v_watt_stop_dv/v_pf1_dv/pf1_permille/v_pf2_dv/
  pf2_permille` 调整；功率因数负号语义 = 吸收无功。
- 改充电分配策略：新增 `taiqu_pack_policy_t` 枚举值并在
  `taiqu_pack.c` 的 `eval_charge_alloc` 分配段（含
  `charge_alloc_priority` / `charge_alloc_fair`）实现；不变量固定为
  `sum(alloc) <= avail`、`alloc_i <= demand_i`、并计入
  `charge_alloc_total_w`。
- 改演示接线为真实数组：在 `taiqu_pack_app.c` 的 `on_event` 中把单个
  `meter/inverter/charger` 替换为从 tag/配置构建的真实数组
  （上限 512 表 / 128 逆变器 / 128 充电桩，超过返回 `ERR_RANGE`）。

## 算法口径摘要

- 线损：coverage 四舍五入；`valid=0` 缺失；`valid` 但 `wh<0` 或
  `wh>1e9` 为坏表（`meters_bad++`，不计入电量和）。`supply<=0` 或
  coverage 不足或 `meters_valid==0` => `loss_valid=0`、
  `LOSS_INSUFFICIENT`、rate 0；否则
  `rate = round((supply-sum)*1000/supply)`，负值时
  `NEGATIVE_LOSS`（`loss_valid` 仍 1）。
- 不平衡：任一电流 <0 或 >2e6 => `UNBALANCE_INVALID`、值 0、
  `heavy=-1`；Iavg=0 => valid、值 0、`heavy=-1`；否则
  `round(max|3I-sum|*1000/sum)`，heavy 并列取低序号。
- 光伏：坏台（valid=0、rated<=0 或 >1e8、V 不在 1000..3000）指令无效、
  `PV_CMD_INVALID`，其余台不受影响；V<=V1 满发，V>=V2 限 0，中间
  向下取整（保守限发）；PF 分段见上。
- 充电：`cap = rated*(1000-reserve)/1000` 向下取整，`avail = cap-base`；
  `avail<0` => 0 + `CHARGE_OVERLOAD`；`base<0` => `ERR_RANGE`；在线且
  demand<0 或 >1e8 为坏桩（`CHARGE_BAD`）；离线不算坏；PRIORITY 按
  priority 降序、并列 index 升序；FAIR 按比例向下取整，余数逐瓦按
  index 升序补给。

## 验证

```sh
# 纯核手算对账（-Werror，295 checks）
gcc -Wall -Wextra -Werror -O2 \
  catalog/seeds/taiqu-pack/taiqu_pack.c \
  catalog/seeds/taiqu-pack/taiqu_pack_test.c -o /tmp/tp_test && /tmp/tp_test
# ASAN + UBSAN
gcc -Wall -Wextra -Werror -fsanitize=address,undefined -g \
  catalog/seeds/taiqu-pack/taiqu_pack.c \
  catalog/seeds/taiqu-pack/taiqu_pack_test.c -o /tmp/tp_test_asan && /tmp/tp_test_asan
# fake host 三 tick（catalog/eapp_harness.py）
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'taiqu-pack'))"
```

## 诚实边界

- **未真机验证**：全部断言来自 x86_64 合成手算对账与 fake host，不是
  台区真机/现场台架，也不声称计量精度或并网认证。
- **未接真实逆变器与充电桩**：指令只是 `point_publish` 点位（Volt-Watt
  限发 W / 功率因数 permille / 充电分配 W），下行 Modbus/698 适配器不在
  本种子内，也不做闭环确认。
- **演示口径**：`taiqu_pack_app.c` 用 1 个聚合分户表 + 1 台逆变器 +
  1 个充电桩 + 默认配变配置演示；生产接入必须替换为真实的分户/逆变器/
  充电桩数组及整定后的配置（见上）。
- **状态语义**：`status_code=1` 只表示输入坏质量/读失败/核心报错；
  核心内部的数据降级（如 flags 位、单台逆变器指令无效、充电过载）仍
  发布 `status_code=0`，由各点位值与 flags 日志体现。
- `entry_sha256` 为 64 个 0 占位，打包/签名时填充；种子不进 product 闭包。
- `limits.heapKb=64` 只覆盖宿主胶水/SDK 的小额分配；纯核零堆（无
  malloc、无全局可写状态）。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：配电台区单窗口实时整合：线损率、三相不平衡度、光伏 Volt-Watt/功率因数指令与有序充电分配。
- 不支持：不做时序窗口统计/技术线损残差/异常用电分析（由 taiqu-algo 承担），不接真实逆变器/充电桩或下行 Modbus/698 适配器，不声称计量精度或并网认证。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 9 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 模板（台区表计与光伏逆变器）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `taiqu-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实台区设备。
