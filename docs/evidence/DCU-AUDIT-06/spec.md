# DCU-AUDIT-06 五栏规格：Class 15 累加平均按桶聚合（消除 double-long 饱和）

> 状态：本阶段只写规格，不改产品代码、不构建、不跑测试。2026-12-01 最终拍板桶语义：A3 统计周期定报告窗 `window_s`，内部桶 `bucket_s = min(15min, window_s)`，本单只实现 15min 桶；`sum = Σ 桶均值`，打开桶实时计入。实现等 edgec 验证完 AUDIT-07 的 main 后再开 worktree。
> 决策：2026-12-01 operator 拍板选项 A（跟 iems-v3 一致：15min/1h 周期聚合，wire 仍 double-long）；验收谓词见 `docs/plans/2026-11-30-dcu-audit-task-pool.md` AUDIT-06 与审计 §4 P1-1。
> 标准：`docs/698_parsed.md` 7.3.15 累加平均接口类（`:4612-4669`）；表167 属性说明（`:4629-4650`）；表168 方法说明（`:4652-4669`）；OI 统计周期单位表（`:6732-6749`）；表164 统计频率说明（`:4582`）；表45 TI 数据类型（`:2133-2152`）。
> 现状：`cmd/dcu/dcu_698_stat.c:54-87` 每个样本直接累加；`:117-122` `_scale_i32_x100` 在 INT32_MAX 饱和；`:149-159` Class 15 A2 编码；`:215-236` TI 换算；`:309-333` M3 解码把 TI 秒当周期。采样入口：`cmd/dcu/dcu_node.c:272-281`（`_node_ingest_sample`）、`:308-315`（`_node_record_telemetry`）。
> 依赖：AUDIT-07（同 `dcu_698_stat.c`，串行）；AUDIT-07 合入 main 并验证后实现，本单不碰 `_put_stat_ts` 与 Class 16 无效时标。
> 工作树/构建：worktree `/home/power/worktrees/dcu-AUDIT-06`，分支 `dcu/AUDIT-06-stat-aggregation`，tip `33ff421c`（已合 main `823cf7d3`，含 AUDIT-07）；初稿基线 `bf13eb59`。实现阶段 build 根 `/tmp/edgec-build/dcu-AUDIT-06`，本阶段不使用。

## 0. 决策与显式假设（先行）

### D1 选项 A（operator 已拍板）

Class 15（OI `0x2110..0x2114`）的累加和/平均值按桶聚合后再累加：先求每个桶内样本的均值，再对这些桶均值累加、求平均。wire 仍为 `structure{OAD, double-long 累加和×100, double-long 平均值×100}`，不引入新数据类型、不改 ACL/对象表。

依据：标准表167（`:4631-4650`）只规定 A3＝`{OAD，统计周期 unsigned，统计频率 TI}`；A2 的累加和/平均值为 instance-specific（`:4637-4642`），标准未要求逐样本和。审计算例（`docs/evidence/DCU-AUDIT-2026-11-30/audit.md` §4 P1-1）：220.0 样本按 5 s 采样一个月约 518400 个样本，逐样本未缩放和约 1.14e8，×100 后为 1.14e10，超过 double-long 上限。

### D2 打开桶实时计入 sum/avg

`sum`/`avg` 包含当前打开桶的实时均值，不采用“桶关闭后才可见”的闭桶语义。对齐 iems_v3 `BufferAverage`（`/home/edge/iems_v3/src/ems/utils.c:72-112` 的 `get_avg_value_from_array`：窗口未满/未关闭时当前均值即参与输出）。

状态：已完成桶均值和 `closed_sum`、已完成桶数 `closed_buckets`、当前桶键 `open_key`、当前桶样本和 `open_sum`、当前桶样本数 `open_n`。

- `sum = closed_sum + (open_n > 0 ? open_sum / open_n : 0)`
- `avg = (closed_buckets + (open_n > 0 ? 1 : 0)) > 0 ? sum / (closed_buckets + (open_n > 0 ? 1 : 0)) : 0`
- 收到属于更晚桶键的样本：先关闭打开桶（`closed_sum += open_sum / open_n`，`closed_buckets += 1`），再用该样本打开新桶。

代价：打开桶内 `sum` 会随新样本变化（可能下降），这是接受的实时语义；交换条件是主站任意时刻能读到当前桶的实时均值。

### D3 M3 改报告窗重置该条目的运行期统计

M3 对已存在 OAD 重配且 `window_s` 改变：保留 `active`/`src_oad`，更新 `window_s`，并重置 `count`/`sum`/`avg`/`min`/`max`/时标与桶累加状态（打开桶与已完成桶都清）。`window_s` 相同时幂等，不动运行期数据。理由：不同报告窗的桶均值不可混合累加（串账）。

TI 变化不改变 `window_s`（TI 只作采样间隔元数据），因此 TI-only 重配不重置运行期数据。Class 14/16 的 M3 重配保持现状：只更新 `window_s`，不重置运行期数据（它们不使用桶聚合）。

### D4 count 保持“被接受样本数”语义

Class 15 条目的 `count` 仍是被接受样本的计数（与现状及 Class 14/16 一致），不改成桶数。AUDIT-05/D3-07c 用 `entries[0].count` 证明样本到达采样缝；本单不得改变这一含义。已完成桶数是新的内部状态，不作为测试契约字段。

### D5 avg 是桶均值之均值，不得由 count 反算

`avg` 的分母是桶数（已完成桶加当前打开桶，若其有样本），不是样本数 `count`。任何新测试都不得写 `avg == sum / count`。既有断言审查：

- `tests/test_dcu_698_stat.c:154-155` 的 `entries[0].sum`/`avg` 属于 Class 16（逐样本语义，不变），不是 Class 15 的 avg 契约。
- `tests/test_dcu_698_stat.c:182-194` 的 Class 15 线期望 `66575/22192` 由 §3 的桶推导得到（保持原值），不是因为 `avg = sum/count`。
- `tests/test_dcu_node_pipeline.c:108-113` 的 `stat_count()` 与 `:142,202,233,271,473,480` 只用 `count` 作样本到达证据；`docs/evidence/DCU-AUDIT-05/` 同样只用 count。没有 `avg = sum/count` 假设。

### D6 报告窗与内部桶

- **A3 统计周期定报告窗**：`window_s = max(cycles, 1) × OI 基准单位秒数`（A1）。
- **内部桶**：`bucket_s = min(15min, window_s)`，即 `min(900, window_s)`。默认 15min 桶；`window_s < 15min` 时桶等于 `window_s`。1h 桶需要显式配置，本单不实现，只实现 15min 桶。
- **15min 桶是内部实现**，不改 wire/ACL/对象表。`sum`/`avg` 的线上类型与结构不变。
- **累加范围**：累计从上次 M1 或 M3 重置开始的所有桶均值；本单不新增按 `window_s` 边界的自动轮转/清零。报告窗的轮转由 M1 或后续单独规格管理。
- **存储**：条目沿用现有 `dcu_stat_entry_t.period_s` 字段存 `window_s`；`bucket_s` 由 `window_s` 内部推导，不新增对外配置字段。
- **残余风险**：连续运行多个报告窗且不 M1 时 `sum` 会继续增长，最终仍可能饱和（wire ×100、按 220.0 样本估算：2110 cycles=1 约 67.8 天、2110 cycles=15 约 2.78 年、2111 cycles=1 约 2.78 年、2113 cycles=1 约 2.82 年）；报告窗轮转/复位不在本单（AUDIT-28 另行立项），需后续单或主站 M1 负责。

### A1 显式假设：window_s = 统计周期(cycles) × OI 基准单位秒数

> **显式假设：window_s = 统计周期(cycles) × OI 基准单位秒数，bucket_s = min(15min, window_s)（标准 OI 表 `docs/698_parsed.md:6732-6749` 给出每个 OI 的统计周期单位；表 167 只给字段，未写周期与 TI 的算术关系）。** `verify.md` 必须引用本条并独立复核。

| OI（Class 14/15/16 同行） | 基准单位 | 秒 | 标准行号（C14/C15/C16） |
| --- | --- | --- | --- |
| 2100 / 2110 / 2120 | 分 | 60 | `:6732/:6737/:6742` |
| 2101 / 2111 / 2121 | 时 | 3600 | `:6733/:6738/:6743` |
| 2102 / 2112 / 2122 | 日 | 86400 | `:6734/:6739/:6747` |
| 2103 / 2113 / 2123 | 月 | 2592000 | `:6735/:6740/:6748`，30 天见 A2 |
| 2104 / 2114 / 2124 | 年 | 31536000 | `:6736/:6741/:6749`，365 天见 A2 |

- 统计频率 TI 只是采样间隔（`:4582` 统计频率＝采样点取值周期；表167 A3 字段见 `:4643-4650`），不参与 `window_s` 或 `bucket_s`。
- `cycles == 1` 表示一个 OI 基准单位；`cycles > 1` 表示多个基准单位（如 2110 cycles=15 为 15 分钟报告窗）。
- 标准未写 `cycles` 与 OI 单位的明文乘法，也未写 15min 桶；前者按 OI 名称与单位表解释，后者是本单的实现决策（D6）。
- 标准歧义记录（不改变本单执行）：标准未明确 `cycles` 的语义，也未给月/年的固定秒数；本单按“基准单位个数”和 A2 的固定天数执行，若评审确认应按日历月/年或其它读法，停下回报。

### A2 显式假设：月/年按固定 30d/365d

> **显式假设：2113/2103/2123 的月报告窗 = 30 天 = 2,592,000 s；2114/2104/2124 的年报告窗 = 365 天 = 31,536,000 s。** 不做日历月/年对齐，不做本地时区边界；`verify.md` 必须引用本条。

标准只说“月/年”单位，没有固定秒数。固定天数让窗口与桶键可复现、可测试，且不需要新日历机制。日/月/年单位带来的本地时区对齐问题（epoch 对齐不等于本地 00:00）列入非目标。

## 1. 业务规则（Business Rules）

1. **适用范围**：Class 15 条目（OI `0x2110..0x2114`，`s_stat` 索引 5..9）。Class 14（0..4）与 Class 16（10..14）的 ingest/encode 语义不变。
2. **window_s 解码（M3，C14/C15/C16 共用路径）**：按 OI 查 A1 的基准单位秒数 `base_s`；`window_s = max(cycles, 1) × base_s`，超过 `UINT32_MAX` 饱和。`window_s` 存入现有 `period_s` 字段。TI 字段仍按 M3 形状解码与校验，但不参与窗口或桶。`cycles == 1` 是 2110=60s、2111=3600s、2112=86400s、2113=2592000s、2114=31536000s。该修复对 C14/C16 的 `period_s` 回读值同样生效，但 C14/C16 编码与 ingest 不使用 `window_s`，行为不变。
3. **bucket_s 推导**：`bucket_s = min(900, window_s)`。默认 15min 桶；`window_s < 15min` 时桶等于 `window_s`；1h 桶需要显式配置，本单不实现。
4. **桶键与聚合（仅 Class 15 条目）**：桶键 `k = ts_s / max(bucket_s, 1)`（epoch 秒整数除法，UTC 对齐）。对每个匹配 `src_oad` 的 Class 15 条目：
   - 首个被接受样本：打开桶 `k`（`open_key = k`，`open_sum = value`，`open_n = 1`），`count = 1`，`min = max = value`，时标按现状更新。
   - `k` 等于当前打开桶：`open_sum += value`，`open_n++`，`count++`，`min`/`max`/时标按现状更新。
   - `k` 大于当前打开桶：先关闭打开桶（`closed_sum += open_sum / open_n`，`closed_buckets += 1`），再用本样本打开桶 `k`（`open_key = k`，`open_sum = value`，`open_n = 1`）；`count++`；跳过的桶键不产生零值、不计数。
   - `k` 小于当前打开桶（时标回退/乱序）：该样本对**这个 Class 15 条目**整体丢弃，不改 `count`、`sum`、`avg`、`min`/`max`、时标与桶状态。同一 src 同时配置在 Class 14/16 的条目仍按各自原语义处理该样本。
   - 打开桶不因读请求而关闭；只有更晚桶键的样本或 M1/M3 配置变更会结束它。
5. **派生值**：按 D2 公式计算 `sum`/`avg`，打开桶实时参与。`avg` 是桶均值的均值（桶等权），不是 `sum / count`。`count > 0` 时 `sum`/`avg` 至少反映打开桶的实时均值；`count == 0` 时都为 0。
6. **编码不变**：Class 15 A2＝`array<structure(3){OAD, double-long 累加和×100, double-long 平均值×100}>`；`_scale_i32_x100` 的 `llround` 与 INT32 饱和保护保留不动；structure 数、tag、元素长度不变；未配置 OI 仍返回空数组 `01 00`；已配置无样本条目仍编码一项 `0/0`（现状）。
7. **M1 复位**：清 `count`/`sum`/`avg`/`min`/`max`/时标，并清打开桶与已完成桶状态；保留配置。
8. **M3 添加/更新、M4 删除**：按 D3；TI-only 重配幂等；M4 删除与数组搬移语义不变。
9. **Class 14/16 不变**：逐样本 `count`/`sum`/`avg`/`min`/`max`；Class 14 的 elapsed/count 与 Class 16 的极值时标按现状；Class 16 的无样本/非公历时标保持 AUDIT-07 的表49 无效值 `1C FF FF FF FF FF FF FF`。
10. **资源**：零动态内存、无新增全局数组/线程；固定静态容量 `DCU_STAT_MAX_ENTRIES` 不变。

## 2. 不变量（Invariants）

1. **无数据不伪造**：Class 15 条目 `count == 0` 时 `sum == 0`、`avg == 0`、无打开桶、`closed_buckets == 0`；A2 该项编码 `0/0`。M1 后与 M3 改窗口后同。未配置 OI 仍为 `01 00`。
2. **count 不含糊**：`count` 恒为被接受样本数（不含被时标回退丢弃的样本）；`count` 递增只说明样本被接受，不直接等于桶数。
3. **不串账（归属唯一）**：每个被接受样本只计入一个桶键；`closed_sum` 只在关闭时接收该桶样本均值；`k < open_key` 的样本不改变该 Class 15 条目的任何字段；跳过的桶键不产生零值。
4. **平均值定义闭合**：`avg` 的分母是桶数（`closed_buckets + (open_n > 0 ? 1 : 0)`），分子是同一组桶均值之和；`avg != sum / count`（除非每个桶恰好一个样本）；无除零、无 inf/nan。
5. **窗口切换不串账**：M3 改 `window_s` 后，旧配置下的任何样本与桶不得进入新累加；`window_s` 不变时 M3 幂等（含 TI-only 重配）。
6. **不饱和**：四个审计向量的线上累加和分别为 `63,360,000`（2113 月窗）、`88,000`（2111 小时窗）、`22,000`（2110 cycles=15）、`60,000`（2110 cycles=1）；都不得出现 `INT32_MAX`。`_scale_i32_x100` 的饱和保护保留，不删除。
7. **wire/ACL/对象表零改动**：`_put_u32`、DOUBLE_LONG tag、structure 3、每项长度、ACL 掩码、对象行、属性/方法编号、错误码全部不变。
8. **Class 14/16 不回归**：逐样本统计与 Class 16 时标语义逐字节不变（见 §1.9）。
9. **静态与边界**：零动态内存；每 OI 8 条容量不变；`window_s` 计算 uint32 饱和；`cycles==0` 按 1 个基准单位；`bucket_s` 不小于 1；ingest 内 `bucket_s == 0` 按 1 处理，不除零。

## 3. 可观测输出（Observable Outputs）

除注明外，Class 15 A2 经 `dcu_north_resolve_axdr` 读取对应 OAD（2110 → `0x21100200`，2111 → `0x21110200`，2113 → `0x21130200`）；`window_s` 经 `dcu_698_stat_get_entries().period_s` 观测，`bucket_s` 由行为推断。

| # | 场景 | 期望 |
| --- | --- | --- |
| O1 | **月窗（2113 cycles=1）**：window=30d=2,592,000，bucket=15min=900；从 30 天对齐的基时 `1700352000` 起，按 5 s 间隔喂 2880 个桶 × 180 个 220.0 样本（共 518400 个） | `sum`=2880×220=633,600，wire `63,360,000`；`avg`=220，wire `22,000`；`count == 518400`；`period_s == 2,592,000`。旧实现逐样本和 11.4e9，饱和 `INT32_MAX`。 |
| O2 | **小时窗（2111 cycles=1）**：window=3600，bucket=900；从 900 s 对齐的基时 `1700002800` 起，喂 4 个桶 × 180 个样本（共 720 个） | `sum`=4×220=880，wire `88,000`；`avg`=220，wire `22,000`；`count == 720`；`period_s == 3600`。旧实现逐样本和 158,400，wire `15,840,000`。 |
| O3 | **15min 窗（2110 cycles=15）**：window=900，bucket=900；从 900 s 对齐的基时 `1700000100` 起，喂 1 个桶 × 180 个样本 | `sum == avg == 220`，wire `22,000/22,000`；`count == 180`；`period_s == 900`。旧实现逐样本和 39,600，wire `3,960,000`。 |
| O4 | **分钟窗（2110 cycles=1）**：window=60，bucket=60；60 s 对齐的 base 下 `100@base`、`300@base+10` 同桶（实时均值 200），`400@base+60` 关闭该桶并打开新桶（400） | `sum == 600`，wire `60,000`；`avg == 300`，wire `30,000`；`count == 3`；`period_s == 60`。旧实现逐样本 `800/266.67`，wire `80,000/26,667`。 |
| O5 | **窗口/桶解码**：2110 cycles=1 → window 60、bucket 60；2110 cycles=15 → 900/900；2110 cycles=60 → 3600/900；2111 cycles=1 → 3600/900；2112 cycles=1 → 86400/900；2113 cycles=1 → 2,592,000/900（A2）；2114 cycles=1 → 31,536,000/900（A2）；同一 cycles 下 TI 5 s 与 TI 15 min 的 window/bucket 相同 | 证明 OI 单位与 cycles 生效、15min 桶封顶、TI 不参与；旧实现把窗口解成 TI 秒（5 s）。 |
| O6 | **桶边界**（bucket=900，用 2111 cycles=1 配置）：`100@base`、`200@base+60` → `sum/avg == 150`、`count == 2`；`300@base+900` → 关闭首桶（150）并打开新桶，`sum == 450`、`avg == 225`、`count == 3`；`500@base+960` → 新桶实时均值 400，`sum == 550`、`avg == 275`、`count == 4`；`400@base+1800` → 关闭第二桶（400）并打开第三桶，`sum == 950`、`avg == 316.67`、`count == 5` | 最终 A2 为累加和 `95,000`、平均值 `31,667`（×100 后，`llround`）。 |
| O7 | **时标回退**（bucket=900）：`220@base`；`1000@base-900`（更早桶键）→ 丢弃，`count == 1`、`sum/avg == 220`、该条目字段不变；`240@base+60` → 同桶实时均值 230，`count == 2`；`300@base+900` → 关闭首桶（230）并打开新桶，`sum == 530`、`avg == 265`、`count == 3` | 最终 A2 为 `53,000/26,500`；1000 从未参与。 |
| O8 | **桶空洞**（bucket=900）：`10@base`、`20@base+300`（同一桶，实时均值 15）；`30@base+2700`（跳过两个桶键）→ 只关闭首桶（15）并打开新桶，`sum == 45`、`avg == 22.5`；`40@base+3600` → 关闭含 30 的桶（30）并打开新桶，`sum == 85`、`avg == 28.33` | 最终 A2 为 `8,500/2,833`；跳过的桶不产生 0 值。 |
| O9 | **count=0 / 窗口切换**：配置后不喂样本 → `count == 0`，A2 该项 `0/0`；喂数后 M1 → `count == 0`、`0/0`；M3 同 `window_s` 重配 → 数据保留；M3 只改 TI（`window_s` 不变）→ 数据保留；M3 改 cycles（`window_s` 变）→ `period_s` 更新、`count == 0`、`0/0` | 旧配置的已完成/打开桶都不进入新累加。 |
| O10 | **Class 16 时标回归（AUDIT-07，不重复改）**：未采样 `0x2120` 项编码 `1C FF FF FF FF FF FF FF`；有公历样本编码 `date_time_s` | 本单零改动，回归保持绿。 |
| O11 | **Class 14/16 数值回归**：既有 3 样本向量 `(220.5@1700000000, 235.25@+60, 210.0@+120)` 对 `0x2100`/`0x2120` | Class 14 elapsed=120、count=3；Class 16 count=3、sum=665.75、avg≈221.9167、min/max 与时标逐字节不变。 |
| O12 | **wire/ACL 零 diff** | `git diff` 不触及 `cmd/dcu/dcu_698_object_model.c`/`dcu_698_appconn.c`/`dlt698_codec.h`；Class 15 元素 tag/长度/结构与 D5-05b 一致。 |

### 既有三样本用例推导（Class 15 期望保持 66575/22192）

`tests/test_dcu_698_stat.c::test_stat_interval_avg_extremum_ingest_and_axdr` 用 `_encode_m3_c15_16(p, src, cycles=1, TI=分/15)` 配 `0x2110`。新语义下 `window_s = 1 × 60 = 60 s`，`bucket_s = min(900, 60) = 60 s`（TI=15min 只是采样元数据，不参与窗口/桶）：

- `ts1 = 1700000000`，`ts1 mod 60 = 20`，桶键 `28333333`，区间 `[1699999980, 1700000040)`。
- `ts2 = 1700000060`，桶键 `28333334`，区间 `[1700000040, 1700000100)`。
- `ts3 = 1700000120`，桶键 `28333335`，区间 `[1700000100, 1700000160)`。

三个样本各占一个 60 s 桶，且打开桶实时计入：

1. `ts1` 后：`closed_sum=0`、`closed_buckets=0`、`open={220.5, n=1}`；`sum = avg = 220.5`。
2. `ts2` 时先关闭桶 28333333（均值 220.5，`closed_sum=220.5`、`closed_buckets=1`），再打开 28333334（235.25）；`sum = 220.5 + 235.25 = 455.75`，`avg = 455.75 / 2 = 227.875`。
3. `ts3` 时先关闭桶 28333334（均值 235.25，`closed_sum=455.75`、`closed_buckets=2`），再打开 28333335（210.0）；`sum = 455.75 + 210.0 = 665.75`，`avg = 665.75 / 3 = 221.91666...`。

线上：`sum × 100 = 66,575`；`avg × 100 = 22,191.666...`，`llround` 得 `22,192`。因此既有期望 `66575/22192` 保持不变；初稿按错误周期边界得到的另一组期望不再使用。该值与逐样本和恰好相等，因为每个样本各占一个桶；这不是 `avg = sum/count` 契约。

## 4. 验收判据（Acceptance Criteria）

1. **规格先行**：本文件先落盘并评审；实现、测试与 `verify.md` 引用同一规格、A1、A2 与 D6。
2. **红测试先行**：在 AUDIT-07 合入并验证后的新 main 上先加测试并跑红，原始输出存 `docs/evidence/DCU-AUDIT-06/red.log`。四个向量：
   - `test_class15_month_bucket_sum`（O1，2113 cycles=1）：旧实现 `sum == INT32_MAX`，期望 `63,360,000`；`period_s` 期望 2,592,000；
   - `test_class15_hour_window_buckets`（O2，2111 cycles=1）：旧实现 `period_s == TI 秒`（5）且 `sum == 15,840,000`，期望 3600 与 `88,000`；
   - `test_class15_quarter_hour_window`（O3，2110 cycles=15）：旧实现 `period_s == 5` 且 `sum == 3,960,000`，期望 900 与 `22,000`；
   - `test_class15_minute_window`（O4，2110 cycles=1）：旧实现 `period_s == 5`、`80,000/26,667`，期望 60、`60,000/30,000`；
   - 另加 O6/O7/O8/O9 的边界用例（桶边界、时标回退、空洞、count=0/TI-only/窗口切换）。
3. **修复后绿**：`test_dcu_698_stat` 全绿，原始输出存 `green.log`；focused 运行存 `focused.log`。
4. **既有断言保持不变**：三样本 Class 15 期望经 §3 推导保持 `66575/22192`；Class 14/16 断言与其时标断言不得改。其他已有测试不改。
5. **focused ctest**：`ctest --test-dir /tmp/edgec-build/dcu-AUDIT-06 -R '^(test_dcu_698_stat|test_dcu_node_pipeline|test_dcu_698_p4_matrix|test_dcu_698_catalog)$' --output-on-failure` 全绿；`test_dcu_node_pipeline` 的 `count` 断言保持绿（D4）。输出存 `tests.log`。
6. **变异守卫（红/绿）**：`ci/mutation_guards.tsv` 新增两行，`run_mutation_guards.py --build <build> --only <name>` 必须报变异红 rc=8、恢复绿 rc=0，输出存 `mutation.log`：
   - `DCU-AUDIT-06-class15-period-aggregation`：把 Class 15 分支变异回逐样本累加（绕过桶关闭与打开桶均值），O1 用例变红；
   - `DCU-AUDIT-06-period-oi-unit`：把 `window_s = max(cycles,1) × OI 基准秒` 变异为 TI 秒（旧行为），O2/O3 用例变红。
   find/replace 字符串按实现落地后的真实代码选取，必须在文件内唯一；runner 的恢复逐字节比较必须通过。
7. **守卫**：`check_no_dynamic_memory.py`、`check_build_warnings.py`（干净构建 0 warning，仓库源文件任何 warning 失败）、`run_guard_selftest.py`（含 mutation anchor 校验）全绿；输出存 `guard_selftest.log`。
8. **ASAN**：`-DENABLE_ASAN=ON` 下 `test_dcu_698_stat` 0 报告（含 518400 样本的月窗向量）；输出存 `asan.log`。环境不具备时记录未跑原因。
9. **wire/ACL/对象表零改动证据**：`diffstat` 只含 `cmd/dcu/dcu_698_stat.c/.h`、`tests/test_dcu_698_stat.c`、`ci/mutation_guards.tsv`、`docs/evidence/DCU-AUDIT-06/*`；无对象模型/ACL/编码器 diff；Class 15 A2 布局断言（tag、偏移、len=19）保持绿。
10. **/verify 对照**：baseline（修复前父提交）与 treatment（本分支）跑同一四向量命令，原始产物留存；只给 `VERIFIED/NOT VERIFIED/INCONCLUSIVE`。`verify.md` 至少独立推导：`2880 × 220 × 100 = 63,360,000`（2113 月窗，A1/A2）；`4 × 220 × 100 = 88,000` 且 `880 / 4 × 100 = 22,000`（2111 小时窗）；`220 × 100 = 22,000`（2110 cycles=15 单桶）；`665.75 / 3 × 100 → 22,192`（三样本，每样本一个 60 s 桶）。推导引用 A1/A2/D6，不得从实现输出反推。
11. **不跑全量**：本单只跑 focused 与相关守卫；全量 CI 留给 6 小时统一窗口与集成验证。构建根 `/tmp/edgec-build/dcu-AUDIT-06`，不在 worktree 内建 `build/`。

## 5. 非目标（Non-Goals）

- 不改 `_put_u32`、DOUBLE_LONG tag、structure 数、×100 标度或 `_scale_i32_x100` 的饱和保护本身；不改任何 wire 类型。
- 不改 ACL、对象表、属性/方法编号、OI 集合；不新增 OI 或对象行。15min 桶是内部实现。
- 不实现 1 小时桶；需要时显式配置并另立规格。本单只实现 `min(15min, window_s)`。
- 不实现按 `window_s` 边界的自动轮转/清零；累计从上次 M1/M3 重置开始，报告窗轮转由 M1 或后续单管理。
- 不做日历月/年对齐与本地时区边界：月/年按 A2 的固定 30d/365d；桶键按 epoch 秒整数除法。
- 不让 TI 参与窗口/桶计算；TI 只是采样间隔元数据。
- 不改 Class 14/16 的逐样本统计；不改 Class 16 无样本/非公历时标（AUDIT-07 已修，勿重复改）；不改事件 A6 时标。
- 不持久化统计配置或运行期状态；不新增动态内存、线程、全局状态或配置项。
- 不改 `dcu_node.c` 采样缝、采样节奏、`src_oad` 映射与 AUDIT-05 终端计量点绑定。
- 本阶段不改代码、不改测试、不动 `ci/mutation_guards.tsv`；实现从 edgec 验证完 AUDIT-07 的 main 开始。
