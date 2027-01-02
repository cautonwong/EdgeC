# microgrid-pack（园区微电网 / 源网荷储 种子 .eapp）

native，ABI v2。纯决策核 `microgrid.h` / `microgrid.c`（无 IO、无时钟、无全局写状态），
宿主胶水 `microgrid_app.c`，手算对账测试 `microgrid_test.c`，manifest `manifest.json`
（`entry_sha256` 为 64 个 0 占位），不进 `products/` 闭包。

## 源网荷储结构

```
  电网(PCC) ──[PCC 断路器/并网点]── 园区母线(380V/10kV)
                                      ├── 光伏 PV (≤ pv_capacity_kw)
                                      ├── 储能 ESS (+放/-充, SOC 门)
                                      ├── 一级负荷 critical (不可切)
                                      ├── 二级负荷 tier2 (重要可调, 后切)
                                      └── 三级负荷 tier3 (普通可切, 先切)
```

## 输入（`tags.read`，每 tick 全读 10 个不短路）

| 点位 | 含义 / 符号 |
| --- | --- |
| `PV_KW` | 光伏实际发电，≥ 0，kW |
| `SOC_PCT` | 储能 SOC，0..100，% |
| `ESS_ONLINE` | 储能在线，非 0 为真 |
| `LOAD_CRITICAL_KW` | 一级/关键负荷，≥ 0，不可切 |
| `LOAD_TIER2_KW` | 二级/重要负荷，≥ 0 |
| `LOAD_TIER3_KW` | 三级/普通负荷，≥ 0 |
| `GRID_VOLTAGE_OK` | 电网电压正常，非 0 为真 |
| `GRID_FREQ_OK` | 电网频率正常，非 0 为真 |
| `PCC_BREAKER_CLOSED` | PCC 断路器合位，非 0 为真 |
| `BUS_ENERGIZED` | 母线带电，非 0 为真 |

任一读失败 / quality 非 `good` / 非有限数 → `inputs_valid=false`，决策核全零报
`invalid`（fail-closed）。壳层 `age_ms=0`，新鲜度靠 host quality；`age_ms >
stale_limit_ms` 陈旧判定在决策核生效（核内也校验 pv/负荷 ≥ 0、SOC ∈ [0,100]）。
`bus_energized=false` 是合法输入，走黑启动占位而不是 invalid。

## 输出（`points.publish`，按此顺序）

| 点位 | 含义 |
| --- | --- |
| `app.microgrid-pack.mode_code` | 模式码：0 `grid_connected` / 1 `islanded` / 2 `black_start_placeholder` |
| `app.microgrid-pack.ess_target_kw` | 储能目标：正=放电，负=充电，kW |
| `app.microgrid-pack.pv_limit_kw` | 光伏有功上限（≥ 0，kW） |
| `app.microgrid-pack.shed_kw` | 切负荷总量 = `shed_tier2_kw + shed_tier3_kw` |
| `app.microgrid-pack.pcc_target_kw` | 关口目标：正=购电，负=上送；孤岛时 0 |
| `app.microgrid-pack.vpp_up_kw` | VPP 可上调容量（仅并网） |
| `app.microgrid-pack.vpp_down_kw` | VPP 可下调容量（仅并网） |

每 tick 日志一行，含 `microgrid-pack`、`mode=<name>`、`reason=<name>`。
`reason`：`standby` / `import_limit` / `export_limit` / `island_balance` /
`island_shed` / `island_curtail` / `grid_disturbance_hold` / `resync` /
`black_start_placeholder` / `invalid` / `config_error`。ESS 离线时 ESS 出力归零、
仍用分支 reason，并置 `decision.ess_offline=true` 供日志辨识。

## 配置项（`microgrid_config_t`，默认 `microgrid_default_config`）

| 字段 | 默认 | 含义 |
| --- | --- | --- |
| `pcc_import_limit_kw` | 500 | 购电上限（> 0） |
| `pcc_export_limit_kw` | 100 | 上送上限幅值（> 0） |
| `ess_max_charge_kw` | 200 | 最大充电功率（> 0） |
| `ess_max_discharge_kw` | 200 | 最大放电功率（> 0） |
| `soc_min_pct` | 20 | `soc <= min` 禁放 |
| `soc_max_pct` | 90 | `soc >= max` 禁充 |
| `pv_capacity_kw` | 400 | 光伏装机/限发上限（> 0） |
| `grid_bad_confirm_steps` | 3 | 并网连续坏步确认转孤岛（≥ 1） |
| `grid_good_confirm_steps` | 5 | 孤岛连续好步确认恢复并网（≥ 1） |
| `stale_limit_ms` | 5000 | 输入最大可接受年龄（> 0） |

`microgrid_config_valid`：全部有限；import/export/charge/discharge/pv_capacity > 0；
`0 <= soc_min < soc_max <= 100`；confirm steps ≥ 1；stale > 0。非法配置全零
`config_error`；NULL cfg → `config_error`，NULL input → `invalid`，NULL state 视为初始
并网态。非法输入/配置保持 `state.mode` 与计数不变（坏数据不推进状态机）。

## 模式状态机与计数

- `grid_available = GRID_VOLTAGE_OK && GRID_FREQ_OK && PCC_BREAKER_CLOSED`。
- `!BUS_ENERGIZED` → `BLACK_START_PLACEHOLDER`：ESS=0、PV 限发=0、切 tier2+tier3、
  PCC=0、VPP=0、`black_start_placeholder=true`、计数清零；无论 `black_start_request`
  是否置位都只占位。母线恢复带电：电网可用 → `GRID_CONNECTED`，否则 → `ISLANDED`。
- `GRID_CONNECTED`：grid 好 → `bad=0`；坏 → `bad++`。`bad<3` 保持并网（数值照并网
  协调算，`reason=grid_disturbance_hold`，防误判不切负荷/不孤岛）；`bad>=3` 本步转
  `ISLANDED` 按孤岛算并清零计数。
- `ISLANDED`：grid 好 → `good++`，坏 → `good=0`。`good<5` 保持孤岛；`good>=5` 本步
  转 `GRID_CONNECTED`，`resync_ready=true`、`reason=resync`，数值照并网协调算并清零。
  `resync_ready` 只是状态机就绪标志，**不发合闸指令**（同期检相位/幅值未实现）。
- `invalid` / `config_error` 不改计数：例如并网 `bad=1` → 坏数据 → 仍 `bad=1`，
  再来坏数据才继续累计。

## 功率协调口径

- 并网：`net = critical+tier2+tier3 - pv`。
  - `net > import_limit`：`deficit=net-limit`，ESS 放电 `min(deficit,discharge_cap)`，
    余量先切 tier3 再 tier2，仍余 → `deficit_unresolved=true`；`pcc=net-ess-shed2-shed3`。
  - `net < -export_limit`：`surplus=-net-export_limit`，ESS 充电 `min(surplus,charge_cap)`，
    未吸收部分压 `pv_limit = pv_kw-(surplus-charge)`（下限 0）；`remaining > pv_kw`
    时 `pv_limit=0` 且 `export_unresolved=true`；`pcc = load - min(pv,pv_limit) - ess`。
  - 其余 standby：`ess=0`、`pv_limit=pv_capacity`、`pcc=net`。
  - VPP（仅并网且输入有效）：`vpp_up = max(0, discharge_cap-max(ess,0)) +
    (tier2-shed2) + (tier3-shed3)`；`vpp_down = max(0, charge_cap-max(-ess,0)) + pv_kw`。
- 孤岛：`pcc=0`、`vpp_up=vpp_down=0`（孤岛不上报 VPP）。`net>0`：ESS 放电后先切
  tier3 再 tier2，一级负荷永不切，仍余 → `deficit_unresolved=true`，reason
  `island_shed`/`island_balance`；`net<0`：ESS 充电吸收，`pv_limit=pv-(-net-charge)`
  不低于 0，小于 `pv_kw`（容差 1e-12）才报 `island_curtail`，否则 `island_balance`；
  `net=0`：平衡。
- SOC 门：`discharge_cap = (ess_online && soc>soc_min) ? max_discharge : 0`；
  `charge_cap = (ess_online && soc<soc_max) ? max_charge : 0`。

## 手算对账摘要（默认配置，测试 `microgrid_test.c` 882 checks）

| 用例 | 期望要点 |
| --- | --- |
| G1 并网正常 | net300：ess0 pv_limit400 shed0 pcc300 vpp 400/400 standby |
| G2 购电超限 | net650：ess150 pcc500 vpp 350/250 import_limit |
| G3 购电超限+切三级 | net900：ess200 shed3=200 pcc500 vpp 200/200 import_limit |
| G4 上送超限+充电 | net-200：ess-100 pv_limit400 pcc-100 vpp 300/500 export_limit |
| G5 SOC 满限发 | soc95：ess0 pv_limit300 pcc-100 export_limit |
| G5b 低光伏上送限发 | pv150 load0 soc95：ess0 pv_limit100 pcc-100 export_unresolved=false |
| G6 SOC 低放电门 | soc10：ess0 shed3=150 pcc500 import_limit |
| I1/I1b/I2/I3/I4 | 孤岛切 50 / 纯平衡 / 充 200 / 限发 200 / 一级不切未消解 |
| I2b 孤岛未限发 | pv200 load100 soc50：ess-100 pv_limit200 island_balance |
| T1 防误判 | 坏 1-2 步保持并网 disturbance_hold 数值同 G1；第 3 步孤岛；好 1 步清零 |
| T2 恢复防抖 | 好 1-4 步仍孤岛 vpp0；第 5 步 resync_ready + resync；坏 1 步清零 |
| B1 黑启动占位 | 连 3 步占位不自称成功；母线恢复按电网好/坏进并网/孤岛 |
| N1/N2 负向 | NaN/负值/SOC 101/陈旧 5001/质量坏 → invalid 全零且计数不变 |
| N3/N4 负向 | 配置非法 → config_error 全零；ESS 离线 → ESS 0、切/限发加大、ess_offline=true |

## 诚实边界（必读）

- **未真机**：无真实 PCC/储能 PCS/光伏逆变器/保护装置台架证据；手算对账与 fake-host
  六 tick 只是逻辑证据。未接任何真实品牌设备或真实平台。
- **黑启动仅占位**：`BLACK_START_PLACEHOLDER` 只切负荷并置标志，**不建压、不同期、
  不合闸、不发任何建压/同期/合闸指令**，不冒充黑启动成功。真黑启动需 PCS 构网能力、
  同期装置、保护与接地配合，本种子不实现。
- **同期未实现**：`resync_ready` 仅表示连续好步确认完成，不检同期相位差/幅值差，
  也不下发 PCC 合闸命令。
- **默认限值为示例**：500/100/200/200/20..90/400 仅作可运行示例，上站前必须按并网
  协议（购售电/反送限额）、PCS 额定、光伏装机与 SOC 策略重整定。
- **`entry_sha256` 占位**：64 个 0，打包/签名时填充；不进 `products/` 闭包。
- **壳层 `age_ms=0`**：陈旧判定在决策核；壳层靠 host quality 判坏，未接线真实时间戳。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：园区微电网/源网荷储并网购售电限协调、孤岛功率平衡与三级负荷分级切除、防误判/恢复防抖与 VPP 可调容量上报。
- 不支持：黑启动仅状态机占位（不建压/不同期/不合闸/不发建压或同期指令），同期未实现；不接真实 PCC/PCS/光伏/保护装置，默认限值仅为示例。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 10 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下两份 UNCHECKED Modbus 模板（PCS 与站点功率表）。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `microgrid-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实品牌设备或平台。

## 二开路径

1. **换品牌**：改点位映射/标签名（`PV_KW` 等 10 个 tag 改为现场点表名，或按
   `ess-pv-pack/profiles/` 方式加设备 Profile 把 Modbus 寄存器映射到这些 tag）；
   阈值/符号约定不变，写完跑 manifest schema 与 scenario。
2. **改阈值**：编辑 `microgrid.c` 的 `microgrid_default_config`（壳层使用它），或直接
   调用 `microgrid_evaluate` 时传入自己的 `microgrid_config_t`；越界配置由
   `microgrid_config_valid` 拒绝并 fail-closed 为 `config_error`。
3. **改策略**：`microgrid_evaluate` 纯函数定序（配置/输入校验 → 黑启动占位 →
   模式状态机 → 并网/孤岛协调 → VPP），可直接单测与属性测试。

## 构建与验证

```sh
gcc -std=c11 -Wall -Wextra -Werror catalog/seeds/microgrid-pack/microgrid.c \
  catalog/seeds/microgrid-pack/microgrid_test.c -lm -o /tmp/microgrid_test \
  && /tmp/microgrid_test
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  catalog/seeds/microgrid-pack/microgrid.c catalog/seeds/microgrid-pack/microgrid_test.c \
  -lm -o /tmp/microgrid_test_san && /tmp/microgrid_test_san
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'microgrid-pack'))"
python3 catalog/check_catalog.py      # 全量含本种子 verify（21 seeds）
python3 ci/scripts/check_eapp_ci.py --selftest
```
