# ess-pv-pack（种子 .eapp）

工商业储能 + 分布式光伏的完整 .eapp 种子（native，ABI v2）：
与 `iems-demand-control` 的区别是**没有峰谷时段表**，主线是
**防逆流吸收 → 光伏限发、需量削峰、VPP 可调容量上报**。

- 纯决策核：`ess_pv.h` / `ess_pv.c`（无 IO、无时钟、无全局写状态）
- 宿主胶水：`ess_pv_app.c`（ABI v2，resolve / read / publish / log）
- 手算对账测试：`ess_pv_test.c`（gcc-run 直接跑，期望值由规格手推）
- 设备映射 Profile：`profiles/pcs-brand-a.yaml` / `pcs-brand-b.yaml` /
  `pv-brand-c.yaml`（三个品牌占位，`UNCHECKED`）
- manifest：`manifest.json`（`entry_sha256` 为 64 个 0 占位，打包时填充）

## 输入点位（`tags.read`，每 tick 全读 5 个不短路）

| 点位 | 含义 | 符号 / 单位 |
| --- | --- | --- |
| `GRID_KW` | 关口瞬时功率 | 正=从电网购电，负=逆流上网，kW |
| `PV_KW` | 光伏当前发电功率 | >= 0，kW |
| `DEMAND_KW` | 窗口需量统计值 | >= 0，kW |
| `SOC_PCT` | 储能 SOC | 0..100，% |
| `PCS_ONLINE` | PCS 在线标志 | 非 0 在线；读失败则 `inputs_valid=false` 且离线 |

任一读失败 / quality 非 `good` / 非有限数 → `inputs_valid=false`，
决策核输出全零并报 `invalid`（fail-closed）。壳层 `age_ms=0`：本 tick
读到的质量由 host quality 字段判定；陈旧检查（`age_ms > stale_limit_ms`）
在决策核里，由直接调用核或将来接线真实时间戳时生效。

## 输出点位（`points.publish`）

| 点位 | 含义 |
| --- | --- |
| `app.ess-pv-pack.pcs_target_kw` | 带符号 PCS 目标：正=放电，负=充电 |
| `app.ess-pv-pack.pv_limit_kw` | 光伏有功限发值（>= 0，kW）；等于 `PV_KW` 表示不限发 |
| `app.ess-pv-pack.vpp_up_kw` | VPP 可上调容量（剩余放电空间，受防逆流头寸约束） |
| `app.ess-pv-pack.vpp_down_kw` | VPP 可下调容量（剩余充电空间） |

每 tick 日志一行，含 `ess-pv-pack` 与 `reason=<name>`（`standby` /
`demand_shave` / `anti_reverse_absorb` / `anti_reverse_cap` /
`pv_curtail` / `soc_limit` / `offline` / `invalid` / `config_error`）。

## 配置项（`ess_pv_config_t`，默认见 `ess_pv.c` 的 `ess_pv_default_config`）

| 字段 | 默认 | 含义 |
| --- | --- | --- |
| `anti_reverse_margin_kw` | 10 | 防逆流裕度：动作后关口购电 >= 该值 |
| `demand_limit_kw` | 400 | 需量上限（kW） |
| `soc_min_pct` | 10 | 放电下限；`soc <= soc_min` 时放电能力为 0 |
| `soc_max_pct` | 95 | 充电上限；`soc >= soc_max` 时充电能力为 0 |
| `max_charge_kw` | 100 | 最大充电功率（正幅值） |
| `max_discharge_kw` | 100 | 最大放电功率（正幅值） |
| `ramp_kw_per_step` | 50 | 非保护动作的爬坡限速（保护动作绕过） |
| `deadband_kw` | 2 | 非保护动作先作用于 `desired`：`\|desired\| < deadband` 时 `desired_eff=0`，再经爬坡回待机 |
| `stale_limit_ms` | 5000 | 输入样本最大可接受年龄；超过即 `invalid` |

## 二开路径

1. **换品牌**：只改 `profiles/` 下对应 YAML 的 `address`
   （`unit_id` / `fc` / `addr` / `reg_type` / `count`）、`scale`、`unit`、
   `min`/`max`；寄存器宽度须一致（U16/I16=1，U32/I32/F32=2）。
   改完跑：
   `hx schema validate <yaml>` 与
   `hx schema gen <yaml> -o <gen-dir>`，并按厂商手册逐项核对地址。
2. **改阈值**：编辑 `ess_pv.c` 中的 `ess_pv_default_config`（壳层使用该
   默认配置），或在直接调用 `ess_pv_evaluate` 时传入自己的
   `ess_pv_config_t`（越界配置会被 `ess_pv_config_valid` 拒绝并
   fail-closed 为 `config_error`）。
3. **改策略**：决策核 `ess_pv_evaluate` 固定求值顺序（配置/输入校验 →
   离线 → SOC 与防逆流上限 → 死区 → 爬坡 → 光伏限发 → VPP → 需量削减 →
   reason），纯函数可直接单测。
4. **VPP 上报**：`vpp_up_kw` = 从当前 target 到
   `min(cap_dis, grid - margin)` 的上调空间；`vpp_down_kw` = 从当前
   target 到 `-cap_chg` 的下调空间；上下都再钳到 `cap_dis + cap_chg`。
   离线 / 无效 / 配置错时上报 0，不虚报可调容量。

## 验证

```sh
gcc -std=c11 -Wall -Wextra -Werror catalog/seeds/ess-pv-pack/ess_pv.c \
  catalog/seeds/ess-pv-pack/ess_pv_test.c -lm -o /tmp/ess_pv_test && /tmp/ess_pv_test
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  catalog/seeds/ess-pv-pack/ess_pv.c catalog/seeds/ess-pv-pack/ess_pv_test.c \
  -lm -o /tmp/ess_pv_test_asan && /tmp/ess_pv_test_asan
python3 -c "import sys; sys.path.insert(0,'catalog'); import eapp_harness; print(eapp_harness.run_scenario('.', 'ess-pv-pack'))"
python3 catalog/check_catalog.py   # 17 seeds；计数上限 16 待父代理整合时上调
```

## 诚实边界

- **未真机**：没有真实 PCS / 光伏逆变器台架或 Modbus 录波证据；
  手算对账与 fake-host 四 tick 只是逻辑证据。
- **Profile UNCHECKED**：三份品牌 YAML 的地址 / scale / reg_type 都是
  占位，不代表任何厂商真实寄存器表；上站前按厂商手册填写并重新
  `hx schema validate/gen`。
- **`entry_sha256` 占位**：64 个 0，打包 / 签名时填充。
- **不进 products 闭包**：种子独立于 `products/` 构建，也不进 iems
  主二进制。
- **壳层 `age_ms=0`**：数据新鲜度在壳层靠 host quality 判坏；`stale`
  检查只在决策核（`age_ms > stale_limit_ms`）生效，接线真实时间戳前
  壳层不声称做过陈旧判定。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：工商业储能+分布式光伏的防逆流吸收、光伏限发、需量削峰与 VPP 可调容量上报（无峰谷时段表）。
- 不支持：不声称真机 PCS/光伏逆变器闭环，不含峰谷时段表，不接真实品牌设备；壳层 `age_ms=0` 时陈旧判定仅在决策核生效。
- 依赖：宿主 tag 输入（manifest `capabilities.tags.read` 的 5 个点位）、`config/edge_point_mapping.yaml` 点位契约、profiles 下三份 UNCHECKED Modbus 品牌模板。
- 实测状态：verification_level=L2_SIM_E2E；catalog/seeds/index.json 证据为 gcc-run 单测 + eapp-host-run fake-host 场景 `ess-pv-pack`；未真机，profiles 为 UNCHECKED 模板，未接真实 PCS/光伏逆变器。
