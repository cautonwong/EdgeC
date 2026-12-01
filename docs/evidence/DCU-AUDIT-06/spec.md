# DCU-AUDIT-06 五栏规格：Class 15 累加平均按统计周期聚合（消除 double-long 饱和）

> 状态：本阶段只写规格，不改产品代码、不构建、不跑测试。实现等 AUDIT-07 合入 main 后，从新 main 开 worktree。
> 决策：2026-12-01 operator 拍板选项 A（跟 iems-v3 一致：15min/1h 周期聚合，wire 仍 double-long）；验收谓词见 `docs/plans/2026-11-30-dcu-audit-task-pool.md` AUDIT-06 与审计 §4 P1-1。
> 标准：`docs/698_parsed.md` 7.3.15 累加平均接口类（`:4612-4669`）；表167 属性说明（`:4629-4650`）；表168 方法说明（`:4652-4669`）；表45 TI 数据类型（`:2133-2152`）。
> 现状：`cmd/dcu/dcu_698_stat.c:54-87` 每个样本直接累加；`:117-122` `_scale_i32_x100` 在 INT32_MAX 饱和；`:149-159` Class 15 A2 编码；`:215-236` TI 换算；`:309-333` M3 解码把 TI 秒当 `period_s`、丢弃统计周期倍数。采样入口：`cmd/dcu/dcu_node.c:272-281`（`_node_ingest_sample`）、`:308-315`（`_node_record_telemetry`）。
> 依赖：AUDIT-07（同 `dcu_698_stat.c`，串行）；AUDIT-07 合入后实现，本单不碰 `_put_stat_ts` 与 Class 16 无效时标。
> 工作树/构建：worktree `/home/power/worktrees/dcu-AUDIT-06`，分支 `dcu/AUDIT-06-stat-aggregation`，基线 main `bf13eb59`；实现阶段 build 根 `/tmp/edgec-build/dcu-AUDIT-06`，本阶段不使用。

## 0. 决策与显式假设（先行）

### D1 选项 A（operator 已拍板）

Class 15（OI `0x2110..0x2114`）的累加和/平均值按统计周期聚合后再累加：每个统计周期先对周期内样本求均值，再用这些周期均值累加、求平均。wire 仍为 `structure{OAD, double-long 累加和×100, double-long 平均值×100}`，不引入新数据类型、不改 ACL/对象表。

依据：标准表167（`:4631-4650`）只规定 A3＝`{OAD，统计周期 unsigned，统计频率 TI}`；A2 的累加和/平均值为 instance-specific（`:4637-4642`），标准未要求逐样本和。审计算例（`docs/evidence/DCU-AUDIT-2026-11-30/audit.md` §4 P1-1）：220.0 样本按 5 s 采样一个月约 518400 个样本，逐样本未缩放和约 1.14e8，×100 后为 1.14e10，超过 double-long 上限。

### D2 只累计已完成统计周期

`sum`/`avg` 只由**已完成**统计周期组成；当前打开的周期在关闭前不进入 `sum`/`avg`。周期关闭发生在收到属于更晚周期键的样本时：关闭时把该周期样本均值累加进已完成累加和，并把已完成周期数加一。

理由：累加和语义是已完成周期的累加，避免把未完成周期的部分均值当成结果；下一条属于更晚周期键的样本到达即关闭上一周期（审计按 5 s 采样，关闭延迟不超过一个采样间隔）。若产品要求实时包含当前周期，需要另立规格，不在本单。

### D3 M3 改周期重置该条目的运行期统计

M3 对已存在 OAD 重配且 `period_s` 改变：保留 `active`/`src_oad`，更新 `period_s`，并重置 `count`/`sum`/`avg`/`min`/`max`/时标与周期累加状态（未完成周期与已完成周期都清）。`period_s` 相同时幂等，不动运行期数据。理由：不同长度周期的周期均值不可混合累加（串账）。

Class 14/16 的 M3 重配保持现状：只更新 `period_s`，不重置运行期数据（它们不使用周期聚合）。

### D4 count 保持“被接受样本数”语义

Class 15 条目的 `count` 仍是被接受样本的计数（与现状及 Class 14/16 一致），不改成周期数。AUDIT-05/D3-07c 用 `entries[0].count` 证明样本到达采样缝；本单不得改变这一含义。已完成周期数是新的内部状态，仅供 `avg` 推导，不作为测试契约字段。

### A1 显式假设：period = 统计周期 × TI

> **显式假设：period = 统计周期 × TI（标准表 167 只给字段，未写乘法）。** `verify.md` 必须引用本条并独立复核。

- 表167 A3＝`{OAD，统计周期 unsigned，统计频率 TI}`（`:4643-4650`）；表168 M3 参数同形（`:4661-4667`）。标准只给字段名，未写两者的算术关系。
- 表164（Class 14 属性说明）把统计频率解释为“采样点取值周期”（`:4582`）：TI 是采样间隔。
- TI 结构见表45（`:2133-2152`）：单位 0 秒 / 1 分 / 2 时 / 3 日 / 4 月 / 5 年，间隔值 long-unsigned，0 表示无间隔。
- 本单按“统计周期 = 一个统计周期包含的 TI 个数”解释，故 `period_s = 统计周期 × TI 秒`。`cycles == 1` 时 `period_s` 与现状相同。
- 标准歧义记录（不改变本单执行）：OI 名称与目录标注“统计周期单位为分钟/时/日/月/年”（`:6737-6741`），也可读作统计周期以 OI 基准单位计、TI 只作采样间隔。本单按 operator/auditor 已拍板的乘法解释执行；若评审确认应取 OI 基准单位，停下回报，不带歧义实现。
- TI 单位 4/5（月/年）没有固定秒换算，沿用现有 default（乘数 1），不在本单处理（见非目标）。

## 1. 业务规则（Business Rules）

1. **适用范围**：Class 15 条目（OI `0x2110..0x2114`，`s_stat` 索引 5..9）。Class 14（0..4）与 Class 16（10..14）的 ingest/encode 语义不变。
2. **period_s 解码（M3，C14/C15/C16 共用路径）**：`ti_s = _ti_to_seconds(unit, interval)`（秒/分/时/日 = 1/60/3600/86400，未知单位沿用现有 default 1）；`period_s` 取值：
   - 统计周期 > 0 且 `ti_s` > 0：`period_s = 统计周期 × ti_s`，超过 `UINT32_MAX` 饱和；
   - 统计周期 == 0 且 `ti_s` > 0：`period_s = ti_s`（保持现状，避免除零）；
   - `ti_s` == 0（TI 间隔值 0，标准表45“无间隔”）且统计周期 > 0：`period_s = 统计周期`（保持现状回退）；
   - 两者都为 0：`period_s = 1`（新 ingest 需要非零周期；旧解码会给出 0，直接做周期键会除零）。
   - `cycles == 1` 时结果与现状一致（`period_s == ti_s`）；`cycles > 1` 时按乘法取新周期。该修复对 C14/C16 的 `period_s` 回读值同样生效，但 C14/C16 编码不使用 `period_s`，行为不变。
3. **周期键与聚合（仅 Class 15 条目）**：周期键 `k = ts_s / max(period_s, 1)`（epoch 秒整数除法，UTC 对齐）。对每个匹配 `src_oad` 的 Class 15 条目：
   - 首个被接受样本：打开周期 `k`，记录该周期样本和/个数，`count = 1`，`min = max = value`，时标按现状更新；已完成累加和为 0。
   - `k` 等于当前打开周期：样本计入该周期（样本和/个数），`count++`，`min`/`max`/时标按现状更新。
   - `k` 大于当前打开周期：先关闭当前周期（`completed_sum += open_sum / open_n`，`completed_periods += 1`），再用本样本打开周期 `k`；`count++`；跳过的周期键不产生零值、不计数。
   - `k` 小于当前打开周期（时标回退/乱序）：该样本对**这个 Class 15 条目**整体丢弃，不改 `count`、`sum`、`avg`、`min`/`max`、时标与周期状态。同一 src 同时配置在 Class 14/16 的条目仍按各自原语义处理该样本。
4. **派生值**：`sum = completed_sum`；`avg = completed_periods > 0 ? completed_sum / completed_periods : 0`。每个已完成周期等权（与周期内样本数无关）。`count > 0` 但尚无已完成周期时，`sum == avg == 0`。
5. **编码不变**：Class 15 A2＝`array<structure(3){OAD, double-long 累加和×100, double-long 平均值×100}>`；`_scale_i32_x100` 的 `llround` 与 INT32 饱和保护保留不动；structure 数、tag、元素长度不变；未配置 OI 仍返回空数组 `01 00`；已配置无样本条目仍编码一项 `0/0`（现状）。
6. **M1 复位**：清 `count`/`sum`/`avg`/`min`/`max`/时标，并清未完成周期与已完成周期状态；保留配置。
7. **M3 添加/更新、M4 删除**：按 D3；M4 删除与数组搬移语义不变。
8. **Class 14/16 不变**：逐样本 `count`/`sum`/`avg`/`min`/`max`；Class 14 的 elapsed/count 与 Class 16 的极值时标按现状；Class 16 的无样本/非公历时标保持 AUDIT-07 的表49 无效值 `1C FF FF FF FF FF FF FF`。
9. **资源**：零动态内存、无新增全局数组/线程；固定静态容量 `DCU_STAT_MAX_ENTRIES` 不变。

## 2. 不变量（Invariants）

1. **无数据不伪造**：Class 15 条目 `count == 0` 时 `sum == 0`、`avg == 0`、无未完成周期、`completed_periods == 0`；A2 该项编码 `0/0`。M1 后与 M3 改周期后同。未配置 OI 仍为 `01 00`。
2. **count 不含糊**：`count` 恒为被接受样本数（不含被时标回退丢弃的样本）；`count` 递增只说明样本被接受，不直接等于周期数。
3. **不串账（归属唯一）**：每个被接受样本只计入一个周期键；`completed_sum` 只在关闭时接收该周期样本均值；`k < 打开周期` 的样本不改变该 Class 15 条目的任何字段；跳过的周期键不产生零值。
4. **平均值定义闭合**：`completed_periods > 0` 时 `avg == completed_sum / completed_periods`，否则 0；无除零、无 inf/nan。
5. **周期切换不串账**：M3 改 `period_s` 后，旧配置下的任何样本与部分周期不得进入新累加；`period_s` 不变时 M3 幂等。
6. **不饱和**：审计向量（月、5 s、220.0、周期 15 min）的线上累加和为 `63,360,000`，不得出现 `INT32_MAX`；`_scale_i32_x100` 的饱和保护保留，不删除。
7. **wire/ACL/对象表零改动**：`_put_u32`、DOUBLE_LONG tag、structure 3、每项长度、ACL 掩码、对象行、属性/方法编号、错误码全部不变。
8. **Class 14/16 不回归**：逐样本统计与 Class 16 时标语义逐字节不变（见 §1.8）。
9. **静态与边界**：零动态内存；每 OI 8 条容量不变；`period_s` 计算 uint32 饱和；ingest 内 `period_s == 0` 按 1 处理，不除零。

## 3. 可观测输出（Observable Outputs）

除注明外，均经 `dcu_north_resolve_axdr(NULL, 0x21100200u, ...)` 读取 Class 15 A2。

| # | 场景 | 期望 |
| --- | --- | --- |
| O1 | **月向量（15 min）**：M3 配 `0x2110`，src=`0x20000200`，统计周期=1，TI=分/15 → `period_s == 900`。从 900 s 对齐的民用基时 `1700000100` 起，按 5 s 间隔喂 2880 个周期 × 180 个 220.0 样本，再喂 1 个 `base+2880×900` 的 220.0 收周期样本（共 518401 个） | A2 = `array(1)` + `structure(3)` + OAD + `double-long 63,360,000` + `double-long 22,000`；`len == 19`；`entries[0].count == 518401`。旧实现累加和为 `INT32_MAX`（2,147,483,647）。 |
| O2 | **月向量（1 h）**：同 O1，统计周期=1，TI=时/1 → `period_s == 3600`；720 个周期 × 720 个样本 + 1 个收周期样本 | 累加和 `15,840,000`，平均值 `22,000`；`period_s == 3600`。 |
| O3 | **周期解码**：M3 统计周期=1/TI=分15 → 900（保持现状）；统计周期=4/TI=分15 → 3600；统计周期=2/TI=时1 → 7200。行为：3600 s 周期、3600 s 对齐的 `base` 下，`base`、`base+900`、`base+1800`、`base+2700` 四个样本同属一个周期，`sum/avg` 仍为 0；`base+3600` 的样本关闭该周期后 `sum == avg == 四个样本均值` | 证明乘法生效；旧实现把 3600 解成 900。 |
| O4 | **周期边界**：`period_s=900`、900 s 对齐的 `base`；`100@base`、`200@base+60`（同一周期）→ `sum/avg == 0`、`count == 2`；`300@base+900` → 关闭首周期，`sum == avg == 150`、`count == 3`；`500@base+960` → 仍 150、`count == 4`；`400@base+1800` → 关闭第二周期（均值 400），`sum == 550`、`avg == 275`、`count == 5` | A2 此时为累加和 `55,000`、平均值 `27,500`（×100 后）。 |
| O5 | **时标回退**：`period_s=900`、900 s 对齐的 `base`；`220@base`；`1000@base-900`（更早周期键）→ 丢弃，`count == 1`、`sum/avg == 0`、该条目字段不变；`240@base+60` 同周期；`300@base+900` 关闭首周期（均值 230） | `sum == avg == 230`，A2 为 `23,000/23,000`；1000 从未参与。 |
| O6 | **周期空洞**：`period_s=900`、900 s 对齐的 `base`；`10@base`、`20@base+300`（同一周期，均值 15）；`30@base+2700`（跳过两个周期键）→ 只关闭首周期，跳过键不计；`40@base+3600` → 关闭含 30 的周期（均值 30） | `sum == 45`、`avg == 22.5`，A2 为 `4,500/2,250`；跳过的周期不产生 0 值。 |
| O7 | **count=0 / 周期切换**：配置后不喂样本 → `count == 0`，A2 该项 `0/0`；喂数后 M1 → `count == 0`、`0/0`；M3 同 `period_s` 重配 → 数据保留；M3 改 `period_s` → `period_s` 更新、`count == 0`、`0/0` | 旧配置的已完成/未完成周期都不进入新累加。 |
| O8 | **Class 16 时标回归（AUDIT-07，不重复改）**：未采样 `0x2120` 项编码 `1C FF FF FF FF FF FF FF`；有公历样本编码 `date_time_s` | 本单零改动，回归保持绿。 |
| O9 | **Class 14/16 数值回归**：既有 3 样本向量 `(220.5@1700000000, 235.25@+60, 210.0@+120)` 对 `0x2100`/`0x2120` | Class 14 elapsed=120、count=3；Class 16 count=3、sum=665.75、avg≈221.9167、min/max 与时标逐字节不变。 |
| O10 | **wire/ACL 零 diff** | `git diff` 不触及 `cmd/dcu/dcu_698_object_model.c`/`dcu_698_appconn.c`/`dlt698_codec.h`；Class 15 元素 tag/长度/结构与 D5-05b 一致。 |

既有 `tests/test_dcu_698_stat.c::test_stat_interval_avg_extremum_ingest_and_axdr` 的三样本 Class 15 期望（`66575/22192`）是旧的逐样本语义；新语义下前两个样本同属首周期（均值 227.875），第三个样本开启下一周期，故 A2 为累加和/平均值 `22,788/22,788`（`22787.5` 经 `llround`）。该断言按本规格更新，Class 14/16 断言不动。

## 4. 验收判据（Acceptance Criteria）

1. **规格先行**：本文件先落盘并评审；实现、测试与 `verify.md` 引用同一规格与 A1。
2. **红测试先行**：在 AUDIT-07 合入后的新 main 上先加测试并跑红，原始输出存 `docs/evidence/DCU-AUDIT-06/red.log`：
   - `test_class15_month_does_not_saturate`（O1）：旧实现 `sum == INT32_MAX`，期望 `63,360,000`，cmocka 失败；
   - `test_class15_period_decode_multiplies_cycles`（O3）：旧实现 `period_s == 900`，期望 3600；
   - O4/O5/O6/O7 的边界用例（周期边界、时标回退、空洞、count=0/周期切换）。
3. **修复后绿**：`test_dcu_698_stat` 全绿，原始输出存 `green.log`；focused 运行存 `focused.log`。
4. **既有断言更新范围**：只允许改 `test_dcu_698_stat.c` 中 Class 15 的三样本 A2 期望（`66575/22192` → `22788/22788`，理由见 §3 末）；Class 14/16 断言与其时标断言不得改。其他已有测试不改。
5. **focused ctest**：`ctest --test-dir /tmp/edgec-build/dcu-AUDIT-06 -R '^(test_dcu_698_stat|test_dcu_node_pipeline|test_dcu_698_p4_matrix|test_dcu_698_catalog)$' --output-on-failure` 全绿；`test_dcu_node_pipeline` 的 `count` 断言保持绿（D4）。输出存 `tests.log`。
6. **变异守卫（红/绿）**：`ci/mutation_guards.tsv` 新增两行，`run_mutation_guards.py --build <build> --only <name>` 必须报变异红 rc=8、恢复绿 rc=0，输出存 `mutation.log`：
   - `DCU-AUDIT-06-class15-period-aggregation`：把 Class 15 分支变异回逐样本累加（绕过周期关闭），O1 用例变红；
   - `DCU-AUDIT-06-period-cycles-multiply`：把 `period_s = 统计周期 × ti_s` 变异为只取 `ti_s`，O3 用例变红。
   find/replace 字符串按实现落地后的真实代码选取，必须在文件内唯一；runner 的恢复逐字节比较必须通过。
7. **守卫**：`check_no_dynamic_memory.py`、`check_build_warnings.py`（干净构建 0 warning，仓库源文件任何 warning 失败）、`run_guard_selftest.py`（含 mutation anchor 校验）全绿；输出存 `guard_selftest.log`。
8. **ASAN**：`-DENABLE_ASAN=ON` 下 `test_dcu_698_stat` 0 报告（含 518401 样本的月向量）；输出存 `asan.log`。环境不具备时记录未跑原因。
9. **wire/ACL/对象表零改动证据**：`diffstat` 只含 `cmd/dcu/dcu_698_stat.c/.h`、`tests/test_dcu_698_stat.c`、`ci/mutation_guards.tsv`、`docs/evidence/DCU-AUDIT-06/*`；无对象模型/ACL/编码器 diff；Class 15 A2 布局断言（tag、偏移、len=19）保持绿。
10. **/verify 对照**：baseline（修复前父提交）与 treatment（本分支）跑同一月向量命令，原始产物留存；只给 `VERIFIED/NOT VERIFIED/INCONCLUSIVE`。`verify.md` 至少独立推导一个期望值（`2880 × 220 × 100 = 63,360,000`，以及 `227.875 × 100 → 22,788`），推导过程引用 A1，不得从实现输出反推。
11. **不跑全量**：本单只跑 focused 与相关守卫；全量 CI 留给 6 小时统一窗口与集成验证。构建根 `/tmp/edgec-build/dcu-AUDIT-06`，不在 worktree 内建 `build/`。

## 5. 非目标（Non-Goals）

- 不改 `_put_u32`、DOUBLE_LONG tag、structure 数、×100 标度或 `_scale_i32_x100` 的饱和保护本身；不改任何 wire 类型。
- 不改 ACL、对象表、属性/方法编号、OI 集合；不新增 OI 或对象行。
- 不把当前未完成周期实时计入 `sum`/`avg`（D2）；若产品需要，另立规格。
- 不引入本地日历对齐：周期键按 epoch 秒整数除法；日/月/年为单位的周期边界与本地 08:00 偏移问题不在本单；TI 单位 4/5（月/年）无固定秒换算，沿用现有 1 s/单位 default。
- 不改 Class 14/16 的逐样本统计；不改 Class 16 无样本/非公历时标（AUDIT-07 已修，勿重复改）；不改事件 A6 时标。
- 不持久化统计配置或运行期状态；不新增动态内存、线程、全局状态或配置项。
- 不改 `dcu_node.c` 采样缝、采样节奏、`src_oad` 映射与 AUDIT-05 终端计量点绑定。
- 本阶段不改代码、不改测试、不动 `ci/mutation_guards.tsv`；实现从 AUDIT-07 合入后的 main 开始。
