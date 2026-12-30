# taiqu-algo 台区算法包（TAIQU-001）

三相不平衡时序统计 + 台区线损 + 异常用电分析。可选组件 / `.eapp` 形态：
独立静态库 `taiqu_algo` + 入口程序 `taiqu-algo` + `manifest.json`，
**不进 iems/DCU 主二进制**，全量构建时才随 `examples/` 一起编。
规格五栏见 `docs/evidence/TAIQU-001/spec.md`。

与既有能力的关系：`domain/dcu_grid` 的电能质量引擎做瞬时不平衡度、换相
求解、谐波与暂态；本包补**窗口时序**分析（典型 15 分钟 × 7 天），
不平衡度口径与之统一（ε = max|Iφ − Iavg| / Iavg）。

## 口径（定点，无浮点）

- 电流 mA、电量 Wh、比率 ‰（permille）；比率除法四舍五入
  （half away from zero）。同输入必同输出，可逐位回归。
- 低负荷间隔（Iavg < `min_avg_ma`）屏蔽出不平衡统计并单独计数，
  避免夜间小电流噪声把 ε 顶满。
- 中性线电流按 120° 相量、同功率因数估计
  |In| = sqrt(Ia²+Ib²+Ic²−IaIb−IbIc−IcIa)，整数开方向下取整；
  功率因数相间差异大时只是估计，不是测量值。
- 线损残差 = (供电 − 分户和) − 技术线损模型
  （`fixed_loss_wh` + 供电 × `tech_loss_permille`/1000）。
  技术线损参数必须按台区校准，默认值 3% 只是起点。
- 异常标志（零电量/骤降/尖峰/夜间占比/卡死/反向）按配置权重打分排序，
  是嫌疑线索，不是窃电定性。
- 无堆分配（库内）、无全局可写状态、输出缓冲调用方提供；
  输入有界校验（间隔 ≤ 10080、表 ≤ 4096 等，见头文件），越界报错不截断。
- 全部阈值/权重在 `taiqu_config_t` / `config/default.conf`，纯数据驱动。
- 夜间窗 `[night_start_hour, night_end_hour)` 可跨零点（如 22..5）；
  入口程序对 CSV/配置值先做范围校验再收窄，截断后才合法的值
  （如 `phase=256`）直接拒绝，不回绕。

## 用法

库 API：`taiqu_config_default()` 后填 `taiqu_interval_t[]` 与
`taiqu_meter_t[]`，调 `taiqu_analyze()`（见 `include/taiqu_algo.h`）。

入口程序读 CSV，输出 key=value 报告：

```text
# taiqu-csv v1
interval,<t>,<ia_ma>,<ib_ma>,<ic_ma>,<supply_wh>,<user_sum_wh>,<valid>
meter,<meter_id>,<phase 0/1/2/3>,<active>,<wh0>,<wh1>,...,<whN-1>
```

```bash
taiqu-algo [--config config/default.conf] [--topk 20] window.csv
```

宿主集成（point 订阅喂窗口、结果 publish）不在本包范围；
`manifest.json` 声明 publish 点位供打包时对齐。

## 合成回归

`tools/gen_synthetic.py` 以固定种子生成三场景（7 天 × 96 点、60 户）：
clean（均衡 + 3% 技术线损）、unbalanced（A 相 1.45×/C 相 0.70×，
手算 ε = 0.40/1.05 = 381‰）、loss_theft（3% 技术 + 8% 未计量，
残差应为 80‰，并注入骤降/零电量/卡死/尖峰/夜间/反向表各一）。
`tools/regression.py --bin <taiqu-algo>` 对照 `fixtures/baseline.json`
区间与注入真值，漂移即红；`--selftest` 证明篡改基线会被拒。
该回归由 `ci/scripts/check_eapp_ci.py` 在 CI 与本地 arch gates 中运行，
C 单测 `tests/test_taiqu_algo.c` 入 ctest。

合成数据只证明对已知注入的检出与数值口径，不声称真实台区精度；
阈值与技术线损参数的现场校准是部署期工作。
