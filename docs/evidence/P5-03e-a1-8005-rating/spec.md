# P5-03e-A1 五栏规格：8005 合同、PCS 额定与符号

独立预期来源（不从实现反推）：

- v3 站点额定：`/home/edge/iems_v3/config/ems_cfg.json:12` `cab_power=100`（kW/柜），
  `/home/edge/iems_v3/config/dev_group_cfg.json` 有 5 个 Group（Cabinet1..5），
  总功率算法 `/home/edge/iems_v3/src/ems/strategy/strategy_basic.c:87-103`
  `single_cab_max_power * valid_cab_num`。因此站点额定 = 100 × 5 = 500 kW。
  `Pmlmax=1000` 是变压器容量，不是 PCS 额定，不放宽 8005。
- 8005 合同：`cmd/iems/iems_driver_adapter.c` 点表 `PCS_CONTROL`（8005）`min=-500`、
  `max=500` kW。
- 符号：v3 `jsonct.h:244` `PcsActivePower` 注释「正充负放」；`deviceLayer.c:556-567`
  `BATT_CHADIS_POWER_LIMIT` 注释「正充负放」。EdgeC 8005 与策略端口
  （`iems_strategy_port.h`）内部约定「正放负充」。

## 1. 业务规则

| # | 输入 → 输出 |
| --- | --- |
| R1 | 转换输入 v3 `ems_cfg.json` 的 `cab_power`（整数 kW/柜）与 `dev_group_cfg.json` 的柜数（列表项数）都有效且 `cab_power>0` 时，转换产物 `ems_cfg.json` 写入 `PcsRatingKw = cab_power × 柜数`。100×5 → 500；120×5 → 600。任一输入缺失或 `cab_power<=0` 时不写该键。 |
| R2 | 运行时 `ems_cfg.json` 的 `PcsRatingKw` 必须为正整数；present 且 ≤0 由 loader 拒绝（fail closed）。缺键合法，表示未配置。 |
| R3 | 组合根在创建 node 之前加载 typed ems 设置，把 `PcsRatingKw` 作为 `iems_node_config_t.max_pcs_power_kw` 传入；未配置时传 0。组合根不再硬编码 500。 |
| R4 | node 创建时 `max_pcs_power_kw<=0` 取 v3 唯一默认 500 kW；大于 8005 点表 `max` 时显式夹到 `max`，计数并写 WARN，不拒绝启动。 |
| R5 | 8005 ingress 量程只从点表 metadata 取（无 -500/500 字面 fallback）。每次实际夹值使 `hardware_clamp_count` 加一；8005 命令在 ingress 被夹后不再触发额定夹。 |
| R6 | dispatch 到 node 额定时再夹一次：绝对值超过 `max_pcs_power_kw` 时显式夹并计数。 |
| R7 | 符号：内部合同（sink 命令、dispatch、PCS controller、execution 写、DataHub 8005 shadow）正=放电、负=充电，同一拍同号、不反转。v3 `PcsActivePower`/`BATT_CHADIS_POWER_LIMIT` 正=充电、负=放电；未来任何把 8005 暴露到 v3 点的边界必须且只能在该边界取反一次。本切片不新增 v3 暴露点。 |
| R8 | 8005 仍只有 `iems_node_apply_pcs_command` 一个 execution sink 与 `_iems_node_publish_pcs_control` 一个 shadow 发布点；不新增写点，不放宽量程。 |

## 2. 不变量

| # | 不变量 |
| --- | --- |
| I1 | PCS 额定只有一个来源：配置 `PcsRatingKw`（有键）或 node 的唯一默认 500；app/node 不各自硬编码。 |
| I2 | 创建完成后 `0 < node->cfg.max_pcs_power_kw <= iems_get_tag_meta(8005)->max`。 |
| I3 | `iems_get_tag_meta(8005)->min/max` 恒为 -500/500。 |
| I4 | 8005 execution 写点与 shadow 发布点各只有一个；egress 守卫 rc=0。 |
| I5 | 同一 accepted beat 的 execution 值与 8005 shadow 值相等，且等于 PCS controller 最终 `current_active_kw`。 |
| I6 | 内部命令符号在 sink 到执行端全程不反转；反转只在未来 v3 暴露边界一处。 |

## 3. 可观测输出

| # | 输出 |
| --- | --- |
| O1 | 启动日志 `IEMS Node Aggregate Root assembled successfully (Max Power: <kW> kW, source: <config\|default 500>)`；额定超合同时有 WARN 行含原值与 8005 max。 |
| O2 | `iems_node_get_pcs(node)->hardware_clamp_count`：boot 夹、8005 ingress 夹、dispatch 额定夹都计数（c17 的 envelope 夹同字段）。 |
| O3 | `iems_get_tag_meta(8005)->min == -500`、`->max == 500`。 |
| O4 | 500 kW node 收 600 kW：execution=500、shadow=500、计数+1；收 400 kW：400、计数不变。 |
| O5 | 符号：+120 kW 命令 → execution/shadow/PCS current 均为 +120；-80 kW → 均为 -80。 |
| O6 | 转换产物 `ems_cfg.json` 的 `PcsRatingKw`（100×5 → 500）。 |
| O7 | `python3 ci/scripts/check_iems_command_egress.py --root .` 与 `--selftest` rc=0。 |

## 4. 验收判据

| # | 判据 |
| --- | --- |
| A1 | converter 测试：`cab_power=100` × 5 柜 → `PcsRatingKw=500`；`cab_power=120` × 5 → 600；缺 `dev_group`/缺 `cab_power`/`cab_power=0` → 无该键。 |
| A2 | app 装配：ems `PcsRatingKw=420` → `iems_node_get_pcs(node)->hardware_max_charge/discharge_kw == 420`；无键 → 500。 |
| A3 | app/node 装配：评级 600 或 800 → 有效额定 500、`hardware_clamp_count` 加一、WARN；不拒绝启动。 |
| A4 | sink：500 node 收 600 → exec/shadow 500、`hardware_clamp_count` +1；400 → 400、计数不变。 |
| A5 | 符号两个方向（O5）断言通过。 |
| A6 | `test_iems_tag_catalog` / `test_iems_protocol_routes` 仍绿；8005 min/max 仍 -500/500。 |
| A7 | focused 测试 rc=0；至少 5 条变异先红后恢复绿；egress、budget、warnings 守卫 rc=0。 |

## 5. 非目标

- 不放宽 8005 到 1000；不新增 8005 execution 写点或 shadow 发布点。
- 不实现 v3 8005 暴露点本身（当前没有；反转规则留给暴露切片，如 B1/A3）。
- 不改物理 PCS 寄存器模板、部署 sign/scale 或 `iems_execution_adapter.c` 的 native passthrough。
- Go catalog `PCS_CONTROL` 单位写 W（应为 kW）记录为 out of scope：`go/pkg/tags/{iems,smart_box,tags}.go`。
- 不动 SOC 98/5、EnProtect 门控、EV/PCS producer、write_enable 打开路径。
