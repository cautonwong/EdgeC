# TAIQU-001 台区算法包规格（五栏）

包路径：`examples/extension_apps/taiqu-algo/`（.eapp / 可选组件形态，不进 iems 主二进制）。

## 1. 业务规则（输入 → 输出的判断）

输入为一个台区一段窗口（典型 15 分钟 × 7 天 = 672 点）的纯数据：

- 每间隔：三相电流 Ia/Ib/Ic（mA）、台区总表供电量 supply_wh、分户表计电量和
  user_sum_wh、有效标志 valid；
- 每分户表：meter_id、相别（0/1/2/3=未知）、是否在运、每间隔电量 wh（可为负，
  表示倒送/反向）；
- 全部阈值、权重、技术线损模型参数来自配置结构 `taiqu_config_t`
  （`config/default.conf` 为同名 key=value 样例），算法内不写死业务阈值。

三组判断：

1. **三相不平衡**：逐间隔不平衡度 ε = max|Iφ − Iavg| / Iavg，与既有
   `domain/dcu_grid/include/dcu_power_quality.h` 的瞬时口径一致（本包补时序统计，
   不替代换相求解）。低负荷间隔（Iavg < `min_avg_ma`）屏蔽不计入统计并单独计数。
   输出电流加权平均 ε、最大 ε、越 warn/alarm 阈值的间隔占比、重相/轻相（众数）、
   建议转移电流 (重相均值 − 轻相均值)/2、中性线电流估计均值/最大值
   （120° 相量、同功率因数假设：|In| = sqrt(Ia²+Ib²+Ic²−IaIb−IbIc−IcIa)）。
2. **台区线损**：逐间隔线损 = supply − user_sum；技术线损模型 =
   `fixed_loss_wh` + supply × `tech_loss_permille`/1000；残差 = 线损 − 技术线损。
   输出总线损率、残差率（均以总供电量为分母）、负线损间隔数、数据覆盖率。
3. **异常用电**（逐表）：零电量、后半窗较前半窗骤降、单间隔尖峰、夜间电量占比过高、
   恒定值卡死、反向电量间隔数；每项带证据量与配置权重分，总分排序输出 Top-K，
   并给出分相电量占比与未知相别电量占比。

每组给出 OK/WARN/ALARM 判定，总体取最高级；覆盖率低于 `min_coverage_permille`
时置 `data_insufficient` 标志（不掩盖已检出的告警）。

## 2. 不变量

- 纯定点整数运算：电流 mA、电量 Wh、比率 ‰（千分比）；无浮点、无堆分配、无全局
  可写状态；输出缓冲由调用方提供。
- 比率除法四舍五入（half away from zero），口径在头文件写明；同输入必同输出。
- 输入有界并校验：间隔数 ≤ 10080、表数 ≤ 4096、电流 0..2,000,000 mA、
  供电/分户和 0..1,000,000,000 Wh/间隔、分户 −1,000,000..1,000,000 Wh/间隔；
  越界返回错误码，不截断、不溢出（int64 中间量在界内不溢出）。
- 无效间隔（valid=0）不进入任何统计，只影响覆盖率。
- 不改 iems/DCU 主二进制、不改 module-registry；包可独立构建运行。

## 3. 可观测输出

- 库 API：`taiqu_analyze()` 填充 `taiqu_report_t` 与异常数组。
- 入口程序 `taiqu-algo`：读 CSV（格式见包 README）+ 可选 `--config`，
  输出 key=value 报告行与 `anomaly meter=... score=... flags=0x...` 行。
- `.eapp` 描述：`manifest.json`（ABI v2，entry `bin/taiqu-algo`）。

## 4. 验收判据

- 手算向量：Ia/Ib/Ic = 120/100/80 A → ε = 200‰（与既有瞬时口径 20.0% 一致）；
  平衡 100/100/100 → ε = 0、中性线 0；单相 90/0/0 → ε = 2000‰。
- 合成回归（`tools/regression.py`，确定性种子）：三场景——
  clean（技术线损 3%、相间均衡）判定 OK 且无线损/不平衡告警；
  unbalanced（A 相注入重载）不平衡 ALARM、重相 = A；
  loss_theft（注入 8% 未计量电量 + 骤降/零电量/卡死/尖峰/夜间/反向表各一）
  残差率落在注入值 ±6‰ 内、注入表全部命中对应标志、clean 场景无表达 warn 分。
  期望区间登记在 `fixtures/baseline.json`，漂移即红。
- C 单测 `tests/test_taiqu_algo.c` 入 ctest；合成回归入
  `ci/scripts/check_eapp_ci.py`（CI 与本地 arch gates 共用同一脚本，parity 不变），
  其 `--selftest` 含篡改基线必须变红的负例。

## 5. 非目标

- 不做换相决策（已有 `dcu_solve_phase_switch_plan`）、不做谐波/暂态（已有电能质量引擎）。
- 不接协议栈/点表：数据由宿主以数组或 CSV 喂入；宿主 ABI 集成（point 订阅）不在本包。
- 不声称真实台区精度：合成数据只证明算法对已知注入的检出与数值口径，
  真机/真实台区数据校准（技术线损参数、阈值）是部署期工作。
- 异常标志是嫌疑线索（score 排序），不是窃电定性结论。
