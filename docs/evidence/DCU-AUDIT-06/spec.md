# DCU-AUDIT-06 五栏规格：Class 15 累加平均按统计周期聚合（消除 double-long 饱和）

> 状态：本阶段只写规格，不改产品代码、不构建、不跑测试。2026-12-01 评审修正两处初稿决策：周期取 OI 基准单位，打开周期实时计入 sum/avg（对齐 iems_v3 BufferAverage）。实现等 AUDIT-07 合入 main 后，从新 main 开 worktree。
> 决策：2026-12-01 operator 拍板选项 A（跟 iems-v3 一致：15min/1h 周期聚合，wire 仍 double-long）；验收谓词见 `docs/plans/2026-11-30-dcu-audit-task-pool.md` AUDIT-06 与审计 §4 P1-1。
> 标准：`docs/698_parsed.md` 7.3.15 累加平均接口类（`:4612-4669`）；表167 属性说明（`:4629-4650`）；表168 方法说明（`:4652-4669`）；OI 统计周期单位表（`:6732-6749`）；表164 统计频率说明（`:4582`）；表45 TI 数据类型（`:2133-2152`）。
> 现状：`cmd/dcu/dcu_698_stat.c:54-87` 每个样本直接累加；`:117-122` `_scale_i32_x100` 在 INT32_MAX 饱和；`:149-159` Class 15 A2 编码；`:215-236` TI 换算；`:309-333` M3 解码把 TI 秒当 `period_s`。采样入口：`cmd/dcu/dcu_node.c:272-281`（`_node_ingest_sample`）、`:308-315`（`_node_record_telemetry`）。
> 依赖：AUDIT-07（同 `dcu_698_stat.c`，串行）；AUDIT-07 合入后实现，本单不碰 `_put_stat_ts` 与 Class 16 无效时标。
> 工作树/构建：worktree `/home/power/worktrees/dcu-AUDIT-06`，分支 `dcu/AUDIT-06-stat-aggregation`，基线 main `bf13eb59`；实现阶段 build 根 `/tmp/edgec-build/dcu-AUDIT-06`，本阶段不使用。

## 0. 决策与显式假设（先行）

### D1 选项 A（operator 已拍板）

Class 15（OI `0x2110..0x2114`）的累加和/平均值按统计周期聚合后再累加：每个统计周期先对周期内样本求均值，再用这些周期均值累加、求平均。wire 仍为 `structure{OAD, double-long 累加和×100, double-long 平均值×100}`，不引入新数据类型、不改 ACL/对象表。

依据：标准表167（`:4631-4650`）只规定 A3＝`{OAD，统计周期 unsigned，统计频率 TI}`；A2 的累加和/平均值为 instance-specific（`:4637-4642`），标准未要求逐样本和。审计算例（`docs/evidence/DCU-AUDIT-2026-11-30/audit.md` §4 P1-1）：220.0 样本按 5 s 采样一个月约 518400 个样本，逐样本未缩放和约 1.14e8，×100 后为 1.14e10，超过 double-long 上限。

### D2 打开周期实时计入 sum/avg

`sum`/`avg` 包含当前打开周期的实时均值，不采用“周期关闭后才可见”的闭周期语义。对齐 iems_v3 `BufferAverage`（`/home/edge/iems_v3/src/ems/utils.c:72-112` 的 `get_avg_value_from_array`：窗口未满/未关闭时当前均值即参与输出）。

状态：已完成累加和 `closed_sum`、已完成周期数 `closed_periods`、当前周期键 `open_key`、当前周期样本和 `open_sum`、当前周期样本数 `open_n`。

- `sum = closed_sum + (open_n > 0 ? open_sum / open_n : 0)`
- `avg = (closed_periods + (open_n > 0 ? 1 : 0)) > 0 ? sum / (closed_periods + (open_n > 0 ? 1 : 0)) : 0`
- 收到属于更晚周期键的样本：先关闭打开周期（`closed_sum += open_sum / open_n`，`closed_periods += 1`），再用该样本打开新周期。

代价：打开周期内 `sum` 会随新样本变化（可能下降），这是接受的实时语义；交换条件是主站任意时刻能读到当前周期的实时均值。

### D3 M3 改周期重置该条目的运行期统计

M3 对已存在 OAD 重配且 `period_s` 改变：保留 `active`/`src_oad`，更新 `period_s`，并重置 `count`/`sum`/`avg`/`min`/`max`/时标与周期累加状态（未完成周期与已完成周期都清）。`period_s` 相同时幂等，不动运行期数据。理由：不同长度周期的周期均值不可混合累加（串账）。

TI 变化不改变 `period_s`（TI 只作采样间隔元数据），因此 TI-only 重配不重置运行期数据。Class 14/16 的 M3 重配保持现状：只更新 `period_s`，不重置运行期数据（它们不使用周期聚合）。

### D4 count 保持“被接受样本数”语义

Class 15 条目的 `count` 仍是被接受样本的计数（与现状及 Class 14/16 一致），不改成周期数。AUDIT-05/D3-07c 用 `entries[0].count` 证明样本到达采样缝；本单不得改变这一含义。已完成周期数是新的内部状态，不作为测试契约字段。

### D5 avg 是周期均值之均值，不得由 count 反算

`avg` 的分母是周期数（已完成周期加当前打开周期，若其有样本），不是样本数 `count`。任何新测试都不得写 `avg == sum / count`。既有断言审查：

- `tests/test_dcu_698_stat.c:154-155` 的 `entries[0].sum`/`avg` 属于 Class 16（逐样本语义，不变），不是 Class 15 的 avg 契约。
- `tests/test_dcu_698_stat.c:182-194` 的 Class 15 线期望 `66575/22192` 由 §3 的周期推导得到（保持原值），不是因为 `avg = sum/count`。
- `tests/test_dcu_node_pipeline.c:108-113` 的 `stat_count()` 与 `:142,202,233,271,473,480` 只用 `count` 作样本到达证据；`docs/evidence/DCU-AUDIT-05/` 同样只用 count。没有 `avg = sum/count` 假设。

### A1 显式假设：period_s = 统计周期(cycles) × OI 基准单位秒数

> **显式假设：period_s = 统计周期(cycles) × OI 基准单位秒数（标准 OI 表 `docs/698_parsed.md:6732-6749` 给出每个 OI 的统计周期单位；表 167 只给字段，未写周期与 TI 的算术关系）。** `verify.md` 必须引用本条并独立复核。

| OI（Class 14/15/16 同行） | 基准单位 | 秒 | 标准行号（C14/C15/C16） |
| --- | --- | --- | --- |
| 2100 / 2110 / 2120 | 分 | 60 | `:6732/:6737/:6742` |
| 2101 / 2111 / 2121 | 时 | 3600 | `:6733/:6738/:6743` |
| 2102 / 2112 / 2122 | 日 | 86400 | `:6734/:6739/:6747` |
| 2103 / 2113 / 2123 | 月 | 2592000 | `:6735/:6740/:6748`，30 天见 A2 |
| 2104 / 2114 / 2124 | 年 | 31536000 | `:6736/:6741/:6749`，365 天见 A2 |

- 统计频率 TI 只是采样间隔（`:4582` 统计频率＝采样点取值周期；表167 A3 字段见 `:4643-4650`），不参与 `period_s`。
- `cycles == 1` 表示一个 OI 基准单位；`cycles > 1` 表示多个基准单位（如 2110 cycles=15 为 15 分钟）。
- 标准未写 `cycles` 与 OI 单位的明文乘法；本单按 OI 名称与单位表解释。
- 标准歧义记录（不改变本单执行）：标准未明确 `cycles` 的语义，也未给月/年的固定秒数；本单按“基准单位个数”和 A2 的固定天数执行，若评审确认应按日历月/年或其它读法，停下回报。

### A2 显式假设：月/年按固定 30d/365d

> **显式假设：2113/2103/2123 的月周期 = 30 天 = 2,592,000 s；2114/2104/2124 的年周期 = 365 天 = 31,536,000 s。** 不做日历月/年对齐，不做本地时区边界；`verify.md` 必须引用本条。

标准只说“月/年”单位，没有固定秒数。固定天数让周期键可复现、可测试，且不需要新日历机制。日/月/年单位带来的本地时区对齐问题（epoch 对齐不等于本地 00:00）列入非目标。

## 1. 业务规则（Business Rules）

1. **适用范围**：Class 15 条目（OI `0x2110..0x2114`，`s_stat` 索引 5..9）。Class 14（0..4）与 Class 16（10..14）的 ingest/encode 语义不变。
2. **period_s 解码（M3，C14/C15/C16 共用路径）**：按 OI 查 A1 的基准单位秒数 `base_s`；`period_s = max(cycles, 1) × base_s`，超过 `UINT32_MAX` 饱和。TI 字段仍按 M3 形状解码与校验，但不参与 `period_s`。`cycles == 1` 是一个基准单位（2110=60s，2111=3600s，2112=86400s，2113=2592000s，2114=31536000s）。该修复对 C14/C16 的 `period_s` 回读值同样生效，但 C14/C16 编码与 ingest 不使用 `period_s`，行为不变。
3. **周期键与聚合（仅 Class 15 条目）**：周期键 `k = ts_s / max(period_s, 1)`（epoch 秒整数除法，UTC 对齐）。对每个匹配 `src_oad` 的 Class 15 条目：
   - 首个被接受样本：打开周期 `k`（`open_key = k`，`open_sum = value`，`open_n = 1`），`count = 1`，`min = max = value`，时标按现状更新。
   - `k` 等于当前打开周期：`open_sum += value`，`open_n++`，`count++`，`min`/`max`/时标按现状更新。
   - `k` 大于当前打开周期：先关闭打开周期（`closed_sum += open_sum / open_n`，`closed_periods += 1`），再用本样本打开周期 `k`（`open_key = k`，`open_sum = value`，`open_n = 1`）；`count++`；跳过的周期键不产生零值、不计数。
   - `k` 小于当前打开周期（时标回退/乱序）：该样本对**这个 Class 15 条目**整体丢弃，不改 `count`、`sum`、`avg`、`min`/`max`、时标与周期状态。同一 src 同时配置在 Class 14/16 的条目仍按各自原语义处理该样本。
   - 打开周期不因读请求而关闭；只有更晚周期键的样本或 M1/M3 配置变更会结束它。
4. **派生值**：按 D2 公式计算 `sum`/`avg`，打开周期实时参与。`avg` 是周期均值的均值（周期等权），不是 `sum / count`。`count > 0` 时 `sum`/`avg` 至少反映打开周期的实时均值；`count == 0` 时都为 0。
5. **编码不变**：Class 15 A2＝`array<structure(3){OAD, double-long 累加和×100, double-long 平均值×100}>`；`_scale_i32_x100` 的 `llround` 与 INT32 饱和保护保留不动；structure 数、tag、元素长度不变；未配置 OI 仍返回空数组 `01 00`；已配置无样本条目仍编码一项 `0/0`（现状）。
6. **M1 复位**：清 `count`/`sum`/`avg`/`min`/`max`/时标，并清打开周期与已完成周期状态；保留配置。
7. **M3 添加/更新、M4 删除**：按 D3；TI-only 重配幂等；M4 删除与数组搬移语义不变。
8. **Class 14/16 不变**：逐样本 `count`/`sum`/`avg`/`min`/`max`；Class 14 的 elapsed/count 与 Class 16 的极值时标按现状；Class 16 的无样本/非公历时标保持 AUDIT-07 的表49 无效值 `1C FF FF FF FF FF FF FF`。
9. **资源**：零动态内存、无新增全局数组/线程；固定静态容量 `DCU_STAT_MAX_ENTRIES` 不变。

## 2. 不变量（Invariants）

1. **无数据不伪造**：Class 15 条目 `count == 0` 时 `sum == 0`、`avg == 0`、无打开周期、`closed_periods == 0`；A2 该项编码 `0/0`。M1 后与 M3 改周期后同。未配置 OI 仍为 `01 00`。
2. **count 不含糊**：`count` 恒为被接受样本数（不含被时标回退丢弃的样本）；`count` 递增只说明样本被接受，不直接等于周期数。
3. **不串账（归属唯一）**：每个被接受样本只计入一个周期键；`closed_sum` 只在关闭时接收该周期样本均值；`k < open_key` 的样本不改变该 Class 15 条目的任何字段；跳过的周期键不产生零值。
4. **平均值定义闭合**：`avg` 的分母是周期数（`closed_periods + (open_n > 0 ? 1 : 0)`），分子是同一组周期均值之和；`avg != sum / count`（除非每个周期恰好一个样本）；无除零、无 inf/nan。
5. **周期切换不串账**：M3 改 `period_s` 后，旧配置下的任何样本与部分周期不得进入新累加；`period_s` 不变时 M3 幂等（含 TI-only 重配）。
6. **不饱和**：审计向量（月、5 s、220.0、2110 cycles=15）的线上累加和为 `63,360,000`；2113 cycles=1 的月向量为 `22,000`；都不得出现 `INT32_MAX`。`_scale_i32_x100` 的饱和保护保留，不删除。
7. **wire/ACL/对象表零改动**：`_put_u32`、DOUBLE_LONG tag、structure 3、每项长度、ACL 掩码、对象行、属性/方法编号、错误码全部不变。
8. **Class 14/16 不回归**：逐样本统计与 Class 16 时标语义逐字节不变（见 §1.8）。
9. **静态与边界**：零动态内存；每 OI 8 条容量不变；`period_s` 计算 uint32 饱和；`cycles==0` 按 1 个基准单位；ingest 内 `period_s == 0` 按 1 处理，不除零。

## 3. 可观测输出（Observable Outputs）

除注明外，Class 15 A2 经 `dcu_north_resolve_axdr` 读取对应 OAD（2110 → `0x21100200`，2111 → `0x21110200`，2113 → `0x21130200`）；`period_s` 经 `dcu_698_stat_get_entries` 观测。

| # | 场景 | 期望 |
| --- | --- | --- |
| O1 | **月向量（2110，15 min）**：M3 配 `0x2110`，src=`0x20000200`，cycles=15，TI=秒/5 → `period_s == 900`。从 900 s 对齐的民用基时 `1700000100` 起，按 5 s 间隔喂 2880 个周期 × 180 个 220.0 样本（共 518400 个） | A2 = `array(1)` + `structure(3)` + OAD + `double-long 63,360,000` + `double-long 22,000`；`len == 19`；`entries[0].count == 518400`。旧实现累加和为 `INT32_MAX`（2,147,483,647）。 |
| O2 | **月向量（2111，1 h）**：M3 配 `0x2111`，cycles=1，TI=秒/5 → `period_s == 3600`；从 3600 s 对齐的基时 `1700002800` 起，720 个周期 × 720 个样本（共 518400 个） | 累加和 `15,840,000`，平均值 `22,000`；`period_s == 3600`；`count == 518400`。旧实现同样饱和为 `INT32_MAX`。 |
| O3 | **周期解码与三个配置**：`period_s` 由 OI 基准单位 × cycles 决定，TI 不影响。2110 cycles=1 → 60；2110 cycles=15 → 900；2110 cycles=60 → 3600；2111 cycles=1 → 3600；2112 cycles=1 → 86400；2113 cycles=1 → 2,592,000（A2）；2114 cycles=1 → 31,536,000（A2）；同一 cycles 下 TI 5 s 与 TI 15 min 的 `period_s` 相同。行为：2110 cycles=1、60 s 对齐的 base 下，`100@base`、`300@base+10` 同属一个周期（实时均值 200，`sum == avg == 200`），`400@base+60` 关闭该周期后 `sum == 600`、`avg == 300`（wire `60,000/30,000`），旧实现为 `80,000/26,667`。2110 cycles=60、3600 s 对齐的 base 下，四个样本 `100/200/300/400` 同属一个周期（实时均值 250），`500@base+3600` 关闭后 `sum == 750`、`avg == 375` | 证明 OI 单位与 cycles 生效、TI 不参与；旧实现把周期解成 TI 秒（5 s）。 |
| O4 | **周期边界（2110 cycles=15，`period_s=900`）**：`100@base`、`200@base+60`（同一周期）→ `sum/avg == 150`、`count == 2`；`300@base+900` → 关闭首周期（150）并打开新周期，`sum == 450`、`avg == 225`、`count == 3`；`500@base+960` → 新周期实时均值 400，`sum == 550`、`avg == 275`、`count == 4`；`400@base+1800` → 关闭第二周期（400）并打开第三周期，`sum == 950`、`avg == 316.67`、`count == 5` | A2 最终为累加和 `95,000`、平均值 `31,667`（×100 后，`llround`）。 |
| O5 | **时标回退**：`period_s=900`、900 s 对齐的 `base`；`220@base`；`1000@base-900`（更早周期键）→ 丢弃，`count == 1`、`sum/avg == 220`、该条目字段不变；`240@base+60` → 同周期实时均值 230，`count == 2`；`300@base+900` → 关闭首周期（230）并打开新周期，`sum == 530`、`avg == 265`、`count == 3` | A2 最终为 `53,000/26,500`；1000 从未参与。 |
| O6 | **周期空洞**：`period_s=900`、900 s 对齐的 `base`；`10@base`、`20@base+300`（同一周期，实时均值 15）；`30@base+2700`（跳过两个周期键）→ 只关闭首周期（15）并打开新周期，`sum == 45`、`avg == 22.5`；`40@base+3600` → 关闭含 30 的周期（30）并打开新周期，`sum == 85`、`avg == 28.33` | 最终 A2 为 `8,500/2,833`；跳过的周期不产生 0 值。 |
| O7 | **count=0 / 周期切换**：配置后不喂样本 → `count == 0`，A2 该项 `0/0`；喂数后 M1 → `count == 0`、`0/0`；M3 同 `period_s` 重配 → 数据保留；M3 只改 TI（`period_s` 不变）→ 数据保留；M3 改 cycles（`period_s` 变）→ `period_s` 更新、`count == 0`、`0/0` | 旧配置的已完成/打开周期都不进入新累加。 |
| O8 | **2113 月向量（A2 假设）**：M3 配 `0x2113`，cycles=1，TI=秒/5 → `period_s == 2,592,000`；从 30 天对齐的基时 `1700352000` 起喂 518400 个 5 s 间隔的 220.0 样本（全部落在同一打开周期） | `sum == avg == 220`，A2 为 `22,000/22,000`；`count == 518400`。旧实现累加和为 `INT32_MAX`。 |
| O9 | **Class 16 时标回归（AUDIT-07，不重复改）**：未采样 `0x2120` 项编码 `1C FF FF FF FF FF FF FF`；有公历样本编码 `date_time_s` | 本单零改动，回归保持绿。 |
| O10 | **Class 14/16 数值回归**：既有 3 样本向量 `(220.5@1700000000, 235.25@+60, 210.0@+120)` 对 `0x2100`/`0x2120` | Class 14 elapsed=120、count=3；Class 16 count=3、sum=665.75、avg≈221.9167、min/max 与时标逐字节不变。 |
| O11 | **wire/ACL 零 diff** | `git diff` 不触及 `cmd/dcu/dcu_698_object_model.c`/`dcu_698_appconn.c`/`dlt698_codec.h`；Class 15 元素 tag/长度/结构与 D5-05b 一致。 |

### 既有三样本用例推导（Class 15 期望保持 66575/22192）

`tests/test_dcu_698_stat.c::test_stat_interval_avg_extremum_ingest_and_axdr` 用 `_encode_m3_c15_16(p, src, cycles=1, TI=分/15)` 配 `0x2110`。新语义下 `period_s = 1 × 60 = 60 s`（TI=15min 只是采样元数据，不参与周期）：

- `ts1 = 1700000000`，`ts1 mod 60 = 20`，周期键 `28333333`，区间 `[1699999980, 1700000040)`。
- `ts2 = 1700000060`，周期键 `28333334`，区间 `[1700000040, 1700000100)`。
- `ts3 = 1700000120`，周期键 `28333335`，区间 `[1700000100, 1700000160)`。

三个样本各占一个 60 s 周期，且打开周期实时计入：

1. `ts1` 后：`closed_sum=0`、`closed_periods=0`、`open={220.5, n=1}`；`sum = avg = 220.5`。
2. `ts2` 时先关闭周期 28333333（均值 220.5，`closed_sum=220.5`、`closed_periods=1`），再打开 28333334（235.25）；`sum = 220.5 + 235.25 = 455.75`，`avg = 455.75 / 2 = 227.875`。
3. `ts3` 时先关闭周期 28333334（均值 235.25，`closed_sum=455.75`、`closed_periods=2`），再打开 28333335（210.0）；`sum = 455.75 + 210.0 = 665.75`，`avg = 665.75 / 3 = 221.91666...`。

线上：`sum × 100 = 66,575`；`avg × 100 = 22,191.666...`，`llround` 得 `22,192`。因此既有期望 `66575/22192` 保持不变；初稿按错误周期边界得到的另一组期望不再使用。该值与逐样本和恰好相等，因为每个样本各占一个周期；这不是 `avg = sum/count` 契约。

## 4. 验收判据（Acceptance Criteria）

1. **规格先行**：本文件先落盘并评审；实现、测试与 `verify.md` 引用同一规格、A1 与 A2。
2. **红测试先行**：在 AUDIT-07 合入后的新 main 上先加测试并跑红，原始输出存 `docs/evidence/DCU-AUDIT-06/red.log`：
   - `test_class15_month_does_not_saturate`（O1，2110 cycles=15）：旧实现 `sum == INT32_MAX`，期望 `63,360,000`，cmocka 失败；
   - `test_class15_hour_period_from_oi_unit`（O2，2111 cycles=1）：旧实现 `period_s == TI 秒`（5），期望 3600；月向量同样饱和；
   - `test_class15_minute_period_from_oi_unit`（O3，2110 cycles=1）：旧实现 `period_s == 5`，期望 60；未缩放 sum/avg 期望 `600/300`（wire `60,000/30,000`），旧实现 `800/266.67`（wire `80,000/26,667`）；
   - `test_class15_month_oi_2113`（O8）：旧实现 `period_s == 5` 且 `sum == INT32_MAX`，期望 `2,592,000` 与 `22,000`；
   - O4/O5/O6/O7 的边界用例（周期边界、时标回退、空洞、count=0/TI-only 与周期切换）。
3. **修复后绿**：`test_dcu_698_stat` 全绿，原始输出存 `green.log`；focused 运行存 `focused.log`。
4. **既有断言保持不变**：三样本 Class 15 期望经 §3 推导保持 `66575/22192`；Class 14/16 断言与其时标断言不得改。其他已有测试不改。
5. **focused ctest**：`ctest --test-dir /tmp/edgec-build/dcu-AUDIT-06 -R '^(test_dcu_698_stat|test_dcu_node_pipeline|test_dcu_698_p4_matrix|test_dcu_698_catalog)$' --output-on-failure` 全绿；`test_dcu_node_pipeline` 的 `count` 断言保持绿（D4）。输出存 `tests.log`。
6. **变异守卫（红/绿）**：`ci/mutation_guards.tsv` 新增两行，`run_mutation_guards.py --build <build> --only <name>` 必须报变异红 rc=8、恢复绿 rc=0，输出存 `mutation.log`：
   - `DCU-AUDIT-06-class15-period-aggregation`：把 Class 15 分支变异回逐样本累加（绕过周期关闭与打开周期均值），O1 用例变红；
   - `DCU-AUDIT-06-period-oi-unit`：把 `period_s = max(cycles,1) × OI 基准秒` 变异为 TI 秒（旧行为），O2/O3 用例变红。
   find/replace 字符串按实现落地后的真实代码选取，必须在文件内唯一；runner 的恢复逐字节比较必须通过。
7. **守卫**：`check_no_dynamic_memory.py`、`check_build_warnings.py`（干净构建 0 warning，仓库源文件任何 warning 失败）、`run_guard_selftest.py`（含 mutation anchor 校验）全绿；输出存 `guard_selftest.log`。
8. **ASAN**：`-DENABLE_ASAN=ON` 下 `test_dcu_698_stat` 0 报告（含 518400 样本的月向量）；输出存 `asan.log`。环境不具备时记录未跑原因。
9. **wire/ACL/对象表零改动证据**：`diffstat` 只含 `cmd/dcu/dcu_698_stat.c/.h`、`tests/test_dcu_698_stat.c`、`ci/mutation_guards.tsv`、`docs/evidence/DCU-AUDIT-06/*`；无对象模型/ACL/编码器 diff；Class 15 A2 布局断言（tag、偏移、len=19）保持绿。
10. **/verify 对照**：baseline（修复前父提交）与 treatment（本分支）跑同一月向量命令，原始产物留存；只给 `VERIFIED/NOT VERIFIED/INCONCLUSIVE`。`verify.md` 至少独立推导：`2880 × 220 × 100 = 63,360,000`（A1 的 2110 cycles=15）；`665.75 / 3 × 100 → 22,192`（三样本，每样本一个 60 s 周期）；`220 × 100 = 22,000`（2113 单周期，A2）。推导引用 A1/A2，不得从实现输出反推。
11. **不跑全量**：本单只跑 focused 与相关守卫；全量 CI 留给 6 小时统一窗口与集成验证。构建根 `/tmp/edgec-build/dcu-AUDIT-06`，不在 worktree 内建 `build/`。

## 5. 非目标（Non-Goals）

- 不改 `_put_u32`、DOUBLE_LONG tag、structure 数、×100 标度或 `_scale_i32_x100` 的饱和保护本身；不改任何 wire 类型。
- 不改 ACL、对象表、属性/方法编号、OI 集合；不新增 OI 或对象行。
- 不改回“周期关闭后才累计”的闭周期语义；打开周期实时计入是 D2 的既定语义。
- 不做日历月/年对齐与本地时区边界：月/年按 A2 的固定 30d/365d；周期键按 epoch 秒整数除法。
- 不让 TI 参与周期计算；TI 只是采样间隔元数据。
- 不改 Class 14/16 的逐样本统计；不改 Class 16 无样本/非公历时标（AUDIT-07 已修，勿重复改）；不改事件 A6 时标。
- 不持久化统计配置或运行期状态；不新增动态内存、线程、全局状态或配置项。
- 不改 `dcu_node.c` 采样缝、采样节奏、`src_oad` 映射与 AUDIT-05 终端计量点绑定。
- 本阶段不改代码、不改测试、不动 `ci/mutation_guards.tsv`；实现从 AUDIT-07 合入后的 main 开始。
