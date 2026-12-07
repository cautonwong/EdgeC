# DCU-D-43 五栏规格：698 对象表、Class 20 ACL、Class 8 参数白名单同源校验

基线：`feat/dcu` `34ec8e6b`；分支 `dcu/D-43-tables`。
任务：`docs/plans/2026-11-30-dcu-audit-task-pool.md:121-131`（D-43）。
来源：`docs/architecture/00-debt-register.md:43`、`docs/architecture/09-architecture-refactor-proposal.md` §2.3 与 `:266`。
类型：refactor（行为不变，结构与校验改变）。本规格轮只读、只写规格，不写产品代码、不构建、不跑全量 ctest。

协调决定（2026-12-01）：设计批准（校验器，不生成器）。实现轮**等待** edgec-verifier 合并 #6、main 前进后，从最新 main 开始；不基于当前 `dcu/D-43-tables` 的基线开实现。实现轮先在旧文档树上跑新守卫取红，再建声明头与测试，实测 `DCU_698_ACL_ENCODED_BYTES` 后生成文档数字。

目标复述：698 的对象表、Class 20 ACL、Class 8 参数白名单今天由三处手写维护，文档计数与代码计数已经漂移（136/131、132/126 对代码 155/150）。D-43 要让三张表在改动时由同一处声明约束、由守卫在漂移时变红，且不改变 698 线上一字节。

## 0. 设计提案：一致性校验器（不是生成器）

### 0.1 两个候选

| 维度 | 生成器：一份目录生成三张表 | 校验器：三张表保留手写，一处声明 + 双向校验（推荐） |
| --- | --- | --- |
| 真相位置 | 新增一份产品目录（manifest），生成 C 表与文档计数 | 三张 C 表仍是运行期真相；新增一份被校验的期望头，表与文档都对照它 |
| 产品代码 | 必须改 `cmd/dcu/dcu_698_object_model.c`、`cmd/dcu/dcu_698_appconn.c`（至少改成 include 生成物） | 产品 C 零 diff |
| 行为风险 | 155 行对象表含函数指针、位图掩码与 `PARAM_ROW`/`DEMAND_ROW`/`STAT_ROW`/`GROUP_ROW`/`WL_ROW` 宏展开；生成器要逐行重编码，验证“行为不变”只能靠对拍，风险高 | 无行为变化；只加测试与只读脚本 |
| 能否从对象表推导 ACL | 不能。ACL 带独立产品策略：5 个 OI 有对象行但不进 ACL；ACL 广告类定义但对象表未实现的属性/方法，让主站请求越过 ACL 到 resolver 诚实回 DAR 5；F200 A4 广告写但产品无写源 | 不需要推导；只校验既有关系，策略表留在原处 |
| 与 D6-01 目录矩阵 | 会与 `tests/fixtures/dcu_698_catalog_expected.h` 形成第二套生成真相 | 复用目录矩阵，只补三表之间的关系 |
| 文档计数 | 由生成器写出 | 由脚本 `--write` 从同一头生成，`--check` 进 CI |
| 工作量 | 大：新 manifest、生成器、生成物接线、逐字节行为对拍 | 小：一个头、一个脚本、两组测试、文档数字 |
| 失败方式 | 忘记重生成，线广告静默变化 | 任一侧漂移，守卫变红，失败点明确 |

### 0.2 推荐结论

采用**校验器**。验收谓词允许“一处生成或校验三表”；生成器不满足最小改动，也无法在不推导 ACL 产品策略的前提下保证行为不变。校验器把“同一真相”落在三张 C 表上，用一组双向检查让任一表或文档的漂移变红。

校验器有两个执行面，职责不重叠：

1. **C 侧运行时矩阵**（扩展现有 `tests/test_dcu_698_catalog.c` 与 `tests/test_dcu_698_appconn.c`）：校验对象表、ACL、参数白名单之间的集合、计数、权限与编码长度。运行期拿到的就是真实表，不解析 C 文本。
2. **Python 侧计数/文档守卫**（新增 `ci/scripts/check_dcu_698_table_counts.py`）：校验唯一声明头、参数宏与 5 份现行文档中的计数；默认 `--check`，`--write` 从声明头生成文档中的数字。纯 Python，不需要构建。

### 0.3 单一声明源

新增 `tests/fixtures/dcu_698_table_counts.h`（测试夹具，不进产品）：

```c
/* D-43：三表同源的被校验期望。测试对照运行期表，脚本对照文档。 */
#define DCU_698_OBJECT_ROWS 155          /* dcu_698_object_count() */
#define DCU_698_ACL_OBJECTS 150          /* Class 20 对象列表项数 */
#define DCU_698_PARAM_OIS_COUNT 11       /* DCU_698_PARAM_OIS 的 OI 数 */
#define DCU_698_ACL_ENCODED_BYTES <N>    /* 实现轮用 dcu_698_appconn_object_list 实测 */
#define DCU_698_ACL_EXCLUDED_OIS(X) X(0x5008) X(0x5009) X(0x500A) X(0x500B) X(0x5011)
```

说明：
- 这个头是**被校验的期望**，不是第四个生产真相。表变而头未变，C 测试红；头变而文档未变，Python 守卫红；文档变而头未变，Python 守卫红。三处没有静默漂移的路径。
- `DCU_698_ACL_ENCODED_BYTES` 在实现轮用 `dcu_698_appconn_object_list()` 实测后填入；文档中的两项字节数由 `--write` 生成，历史测量（118 项 5806 字节、115 项 5551 字节）保留。
- 新增/删除对象时，唯一需要人工改的计数点是这个头；测试与文档都从它读取或被它校验。

### 0.4 精确校验关系

| 编号 | 关系 | 执行面 | 失败信号 |
| --- | --- | --- | --- |
| R1 | `dcu_698_object_count() == DCU_698_OBJECT_ROWS`（155） | C | 计数断言红 |
| R2 | `dcu_698_appconn_object_list()` 解码项数 `== DCU_698_ACL_OBJECTS`（150） | C | 计数断言红 |
| R3 | 对象 OI 集合减去 ACL OI 集合 `== DCU_698_ACL_EXCLUDED_OIS`（5 个：5008/5009/500A/500B/5011）；每个排除 OI 必须存在于对象表且不在 ACL；ACL 里不得出现对象表外的 OI | C | 集合断言红 |
| R4 | `DCU_698_PARAM_OIS` 条目数 `== DCU_698_PARAM_OIS_COUNT`（11），且无重复 | C + Python | 计数断言或守卫红 |
| R5 | 每个参数 OI：对象行存在、`class_id == IC_PARAM`、属性掩码恰为 A2、无方法掩码；`dcu_698_param_is_oi()` 为真；`dcu_698_param_has_attr(oi, 2)` 为真，0x4000 另有 A3/A4，其余参数 OI 的 A3 为假 | C | 形状断言红 |
| R6 | 每个参数 OI 在 ACL 中存在且权限精确：0x4000 为 A2/A3/A4 全部 rights 3；其余为 A2 rights 3；无方法、无多余属性 | C | 权限断言红 |
| R7 | 所有 ACL 属性权限属于 {1,3}；非参数 OI 的写权限（rights 3）精确等于声明集：{0x3000, 0x3005} × {A8,A9,A11,A12} 加 {0xF200 A4}；参数 OI 的写权限由 R6 覆盖。方法权限仍为 1（D6-01 已校验） | C | 写权限断言红 |
| R8 | ACL 的属性/方法编号仍在标准类/OI 定义内；对象表行在目录中存在、掩码不越类；OI 无重复 | C（现有 D6-01 矩阵，不重复实现） | 现有测试红 |
| R9 | 对象列表编码长度 `== DCU_698_ACL_ENCODED_BYTES` | C | 长度断言红 |
| R10 | 头内算术：`OBJECT_ROWS == ACL_OBJECTS + 排除数`；`ACL_OBJECTS == 手写行 + PARAM_OIS_COUNT` | Python | 守卫红 |
| R11 | `cmd/dcu/dcu_698_param.h` 的 `DCU_698_PARAM_OIS` 条目数 `== DCU_698_PARAM_OIS_COUNT` | Python | 守卫红 |
| R12 | 5 份现行文档中的计数陈述等于头/派生值：对象行数、ACL 项数、手写行数、参数 OI 数、排除数、编码字节数与帧长字节数；每条陈述必须恰好出现一次 | Python | 守卫红 |
| R13 | `docs/design/DCU_698_OBJECT_MODEL.md` 不再声称“没有脚本比对 k_objects 与 g_objects”，且引用新守卫路径 | Python | 守卫红 |

关于 R7 的取舍：ACL 里的只读权限（rights 1）保持现有策略，不在本单重新声明（读权限矩阵由 `tests/test_dcu_698_appconn.c` 的按类断言与 D6-01 矩阵覆盖）；本单新增的是**写权限的双向精确校验**，因为写权限是安全敏感项，且当前只有 4 类来源：事件 A8/A9/A11/A12、参数白名单、F200 A4（标准可写、产品无源，广告写以让 SET 越过 ACL 到对象表回 DAR 5）。任何一侧多写或少写都变红。

### 0.5 负例夹具

| 编号 | 人为漂移 | 执行方式 | 期望 |
| --- | --- | --- | --- |
| N1 | 对象表多一行（0x5012，非排除 OI） | `ci/mutation_guards.tsv`：`DCU-D-43-extra-object`，只跑集合测试 | R1/R3 红，恢复后绿 |
| N2 | ACL 少一行（0x2100） | mutation：`DCU-D-43-missing-acl` | R2/R3 红，恢复后绿 |
| N3 | ACL 权限翻转（`k_attrs_stat` 的 A2 从 1 改 3） | mutation：`DCU-D-43-acl-right-flip` | R7 红，恢复后绿 |
| N4 | 参数 OI 缺失（从 `DCU_698_PARAM_OIS` 删 `X(0x4001)`） | mutation：`DCU-D-43-param-oi-absent` | R4/R5/R6 红，恢复后绿 |
| N5 | 文档计数过期（把 `表当前 155 行` 改成 154） | `run_guard_selftest.py` 动态真副本 | R12 红 |
| N6 | 参数宏与声明头不一致（临时副本删一个 `X(...)`） | 同上 | R11 红 |
| N7 | 头内算术破坏（`DCU_698_ACL_OBJECTS` 改 149） | 同上 | R10 或 R12 红 |
| N8 | 文档删除一条受检计数陈述 | 同上 | R12 报“陈述缺失” |
| N9 | 未修改副本 | 同上 | 守卫退出 0 |

N5 同时证明当前树的漂移可见：实现轮先在未改文档的树上跑守卫，预期红并列出 136/131、132/126；改完文档后同一条命令转绿。这是 `/verify` 的 baseline/treatment 对。

### 0.6 与 D6-01 的关系

- `tests/test_dcu_698_catalog.c` 现有 10 个测试（对象→目录、掩码/方法边界、类上限、ACL→对象+目录、负路径）保持语义不变；只把两处计数常量 155/150 换成声明头宏（数值相同）。
- 新增断言以新测试函数加入，不改现有函数体；`scripts/extract_dcu_698_catalog.py`、`tests/fixtures/dcu_698_catalog_expected.h`、目录生成物零改动。
- `tests/test_dcu_698_appconn.c` 现有按类权限测试保持不变；新增参数白名单与写权限矩阵两个测试。

## 1. 五栏

| 业务规则 | 不变量 | 可观测输出 | 验收判据 | 非目标 |
| --- | --- | --- | --- | --- |
| S1 单一声明源：三表的期望计数、排除 OI、编码字节数只写在 `tests/fixtures/dcu_698_table_counts.h`；所有测试计数断言读宏，不再出现裸 155/150。 | 头内算术成立：对象 = ACL + 排除数；ACL = 手写行 + 参数 OI；任何表变动都至少触发 C 测试或 Python 守卫之一变红。 | `rg -n "155|150" tests/test_dcu_698_{object_model,catalog,appconn,scheme_mgmt}.c tests/test_driver_dlt698.c` 不再有计数裸字面量；头文件内容即声明值。 | 上述 grep 无裸字面量命中；头算术由守卫校验；五个测试文件编译通过。 | 不引入第四张生产表；不把声明头放进 `cmd/`；不改产品计数宏。 |
| S2 对象表与 ACL 同集合：ACL 恰好覆盖对象表去掉 5 个声明排除 OI 后的全集。 | 对象 OI 集合 \ ACL OI 集合 == {5008,5009,500A,500B,5011}；每个排除 OI 在对象表存在且不在 ACL；ACL 无对象表外 OI。 | C 测试失败时打印缺失/多余 OI；未修改树通过。 | 新集合测试通过；N1/N2 变异红、恢复绿。 | 不改变 5 个排除 OI 的现状；不把 `0x4400` 例外纳入（对象表外特判）。 |
| S3 Class 8 白名单同源：参数 OI 由 `DCU_698_PARAM_OIS` 一份宏驱动对象行、ACL 行与参数模块。 | 每个参数 OI：对象行 class 8、属性掩码仅 A2、无方法；`dcu_698_param_is_oi`/`has_attr` 与白名单一致；ACL 权限精确匹配参数模块能力。 | C 测试逐 OI 断言；0x4000 与其余参数 OI 的 A2/A3/A4 期望不同且被分别覆盖。 | 新参数测试通过；N4 变异红、恢复绿；现有 `tests/test_dcu_698_param*.c` 行为不变。 | 不改参数值、编解码、持久化；不新增参数属性。 |
| S4 ACL 写权限有界：写权限只能落在声明的能力来源上。 | 属性 rights ∈ {1,3}；非参数写权限精确等于事件 A8/A9/A11/A12、F200 A4 的声明集；参数写权限精确等于白名单；方法权限为 1。 | C 测试列出任何越界写权限；权限翻转变异变红。 | 新写权限测试通过；N3 红、恢复绿；现有按类权限测试不变。 | 不改变只读权限矩阵；不把 F200 A4 改成有写源；不重写 ACL 编码。 |
| S5 编码长度同源：对象列表字节数与项数一并受检。 | 编码长度 == 声明头常量；文档的项数与字节数由同一常量派生（字节 + 22 帧）。 | C 测试断言 `dcu_698_appconn_object_list` 返回长度；文档两处数字由 `--write` 生成。 | 长度断言通过；R12 校验两处文档字节数字。 | 不改变 A-XDR 编码格式；不改变 `EDGE_SLAVE_AXDR_MAX`/ACL 上限。 |
| S6 文档计数同源：5 份现行文档的计数由脚本从声明头生成并校验。 | 每条受检陈述恰好一次；数字等于头/派生值；`DCU_698_OBJECT_MODEL.md` 不再声称没有交叉校验且引用新守卫。 | `check_dcu_698_table_counts.py --check --root .` 退出码；`--write` 后 `git diff` 只含数字/声明句。 | live 树绿；N5/N6/N7/N8 红；N9 绿；`check_doc_references.py` 仍绿。 | 不校验历史计划、证据包与债务登记的问题陈述；不重写 118/115 项历史测量。 |
| S7 行为不变：产品 C 与 698 线行为零改动。 | `cmd/dcu/dcu_698_object_model.c`、`dcu_698_appconn.c`、`dcu_698_param.h`、`dcu_698_param.c` 的 git diff 为空；对象列表字节在改前改后一致。 | `git diff --stat -- cmd/dcu` 为空；现有 698 测试全绿。 | 产品 diff 为空；聚焦 ctest 与全量 ctest 绿；build 0 warnings。 | 不改 DAR 映射、对象/ACL 内容、参数语义；不新增类。 |
| S8 守卫可执行且可红可绿：新守卫接入 CI、架构门禁与守卫自检。 | 守卫在 TEST_MATRIX、live 列表与动态真副本段都登记；CI 与 `run_arch_gates.sh` 调用同一脚本。 | `run_guard_selftest.py` 输出新守卫的 live pass、good pass、bad fail；CI 日志含守卫步骤。 | `run_guard_selftest.py` 全绿；`check_ci_gate_parity.py` 不因漏接线报红。 | 不新增第二份守卫脚本；不复用目录生成器做计数。 |

## 2. 现状证据（基线 `34ec8e6b`）

1. **对象表 155 行**：`cmd/dcu/dcu_698_object_model.c:142` 的 `g_objects[]`；计数宏在 `:670`，公开计数在 `:769`；类 8 参数行由 `:157-164` 的 `PARAM_ROW` 与 `DCU_698_PARAM_OIS` 展开；5 个不进 ACL 的 OI 行在 `:521-525`。测试断言 155 在 `tests/test_dcu_698_object_model.c:109` 与 `tests/test_dcu_698_catalog.c:74`。
2. **ACL 150 项**：`cmd/dcu/dcu_698_appconn.c:122` 的 `k_objects[]`（139 个手写行），`:231-234` 加 11 个参数行得到 150，`:274` 序列化。测试断言 150 在 `tests/test_dcu_698_appconn.c:39`、`tests/test_dcu_698_catalog.c:193`、`tests/test_dcu_698_scheme_mgmt.c:1326`、`tests/test_driver_dlt698.c:881` 与 `:1453`。
3. **参数白名单 11 个 OI**：`cmd/dcu/dcu_698_param.h:24-27` 的 `DCU_698_PARAM_OIS`；`cmd/dcu/dcu_698_param.c:123-136` 的 `dcu_698_param_is_oi`/`has_attr`；参数资格表在 `:65-78`（4000 有 A2/A3/A4，其余 A2）。
4. **参数三表关系**：对象行由 `PARAM_ROW` 只广告 A2；ACL 由 `k_attrs_4000`（A2/A3/A4 rights 3）与 `k_attrs_param`（A2 rights 3）生成；参数模块接管 4000 的 A3/A4。三处都从 `DCU_698_PARAM_OIS` 派生，但 OI 数、对象行形状与 ACL 权限没有一处联合校验。
5. **ACL 写权限来源**：`dcu_698_appconn.c:30-118` 中 rights 3 只出现于 `k_attrs_f200`（A4）、`k_attrs_4000`（A2/A3/A4）、`k_attrs_param`（A2）、`k_attrs_event`（A8/A9/A11/A12）。F200 A4 在对象表无写处理器（`dcu_698_object_model.c:569-573`），SET 越过 ACL 后按对象掩码回 DAR 5（`tests/test_dcu_698_axdr.c:302-313`）；事件 A8/A9 的掩码关闭但 ACL 保留可写，让分类可达（`dcu_698_appconn.c:57-59` 注释）。
6. **现有校验边界**：`tests/test_dcu_698_catalog.c` 的 D6-01 矩阵校验“对象表→标准目录”“ACL→对象表+目录”“掩码/方法边界”“OI 唯一”；它**不校验**对象表→ACL 的反向集合、参数 OI 的 ACL 权限、写权限来源、计数与文档。`tests/test_dcu_698_appconn.c:64-118` 的 `_acl_rights_for` 已能按 OI 解码 ACL，但没有全表交叉检查。
7. **文档漂移**：`docs/design/DCU_698_OBJECT_MODEL.md:66` 与 `:103` 写 136 行，`:104` 写 ACL 131（120 手写 + 11），`:241`/`:248` 写 131 项、6454 B、6476 B，`:244-246` 声称“两者不做 ACL 与对象表的逐项交叉校验（没有脚本比对 k_objects 与 g_objects）”；`cmd/dcu/CONTEXT.md:133` 写 132 行 / 126 对象；`docs/design/DOMAIN_CONTEXT_MAP.md:51` 写 132 行 / 126 对象；`docs/architecture/05-northbound.md:39-40` 与 `docs/architecture/06-product-domains.md:38-40` 已是 155/150；`docs/architecture/06-product-domains.md:42` 与 `:169` 仍把漂移写成现状；`00-debt-register.md:43` 与 `09-architecture-refactor-proposal.md:266` 记录问题与“155/150/11 由一处生成”。
8. **容量**：`OBJECT_COUNT <= EDGE_SLAVE_ACL_MAX_OBJECTS`（224）已有静态断言；150 项使用 A-XDR 长格式 1 字节长度（`0x81` + 字节），测试按此形状断言。

## 3. 下一轮实现落点

产品代码零改动。改动面：

1. 新增 `tests/fixtures/dcu_698_table_counts.h`：S1 的声明头，内容见 §0.3。`DCU_698_ACL_ENCODED_BYTES` 由实现轮实测填入。
2. 新增 `ci/scripts/check_dcu_698_table_counts.py`：
   - `--root` 默认 `.`；默认 `--check`，`--write` 从声明头重写受检文档中的数字。
   - 解析声明头 5 个宏与 `DCU_698_ACL_EXCLUDED_OIS` 条目；解析 `cmd/dcu/dcu_698_param.h` 的参数宏并校验 R10/R11。
   - 按文件、按模式校验 §4 的 10 条受检陈述；每条恰好一次；失败消息以 `[DCU_698_TABLE_COUNTS]` 开头并带文件与模式。
   - 校验 `DCU_698_OBJECT_MODEL.md` 不含 `没有脚本比对`，且包含 `check_dcu_698_table_counts.py`。
3. `tests/test_dcu_698_catalog.c`：
   - include 声明头；`:74` 与 `:193` 的 155/150 改为宏。
   - 新增 `test_object_and_acl_sets_match_declared_exclusions`：R1/R2/R3/R9；用文件内已有的 `read_u8`/`read_axdr_len` 解码对象列表收集 ACL OI 集合，再与 `dcu_698_object_at()` 逐行对比，并断言编码长度等于声明头常量。
   - 现有 10 个测试函数体不改（除两处常量）。
4. `tests/test_dcu_698_appconn.c`：
   - include 声明头；`:39` 的 150 改为宏。
   - 新增 `test_acl_write_grants_are_declared`：R7；复用 `_acl_rights_for`，遍历对象表行，跳过参数 OI（参数由下一测试覆盖）。
   - 新增 `test_param_whitelist_matches_object_and_acl`：R4/R5/R6；用 `DCU_698_PARAM_OIS` 宏迭代，调用 `dcu_698_param_is_oi`/`has_attr` 与 `_acl_rights_for`。
5. `tests/test_dcu_698_object_model.c`：include 声明头；`:109` 的 155 改为宏。
6. `tests/test_dcu_698_scheme_mgmt.c:1326` 与 `tests/test_driver_dlt698.c:881,1453`：include 声明头；150 改为宏。
7. `tests/CMakeLists.txt`：给 `test_dcu_698_appconn`、`test_dcu_698_scheme_mgmt`、`test_driver_dlt698` 的 `target_include_directories` 增加 `${CMAKE_SOURCE_DIR}/tests/fixtures`（`test_dcu_698_object_model` 与 `test_dcu_698_catalog` 已有）。
8. `ci/mutation_guards.tsv`：新增 N1-N4 四行，`test_cmd` 用 `CMOCKA_TEST_FILTER` 指向新增测试，先红后绿。
9. `ci/scripts/run_guard_selftest.py`：TEST_MATRIX 增加 `check_dcu_698_table_counts.py`（`good_target=REPO_ROOT`、`bad_target=None`）；live 列表加入同名脚本；新增动态真副本段，覆盖 N5-N9，负例断言消息子串。
10. `.github/workflows/ci.yml` 与 `ci/scripts/run_arch_gates.sh`：在 `check_dcu_698_catalog.py` 旁调用 `python3 ci/scripts/check_dcu_698_table_counts.py --root .`。

## 4. 文档改动（下一轮）

### 4.1 由 `--write` 生成数字的受检陈述

| 文件 | 陈述模式 | 期望值 |
| --- | --- | --- |
| `docs/design/DCU_698_OBJECT_MODEL.md` | `表当前 {n} 行（`dcu_698_object_count()`）` | 对象行数 155 |
| 同上 | `对象表：**{n}** 行（`dcu_698_object_count()`）` | 155 |
| 同上 | `Class 20 ACL：**{n}** 个对象（{h} 个手写行 + {p} 个 `DCU_698_PARAM_OIS` 生成行）` | 150 / 139 / 11 |
| 同上 | `有对象行但不**进 ACL** 的 {n} 个 OI` | 5 |
| 同上 | `{n} 项列表当前编码 {b} 字节` | 150 / `DCU_698_ACL_ENCODED_BYTES` |
| 同上 | `{n} 项对象列表 {b} B 加 22 B 帧是 {f} B` | 150 / 编码字节 / 编码字节 + 22 |
| `cmd/dcu/CONTEXT.md` | `（**{n}** 行，含 {p} 个 Class 8 白名单参数 OI）` | 155 / 11 |
| 同上 | `广告 **{n}** 个对象` | 150 |
| `docs/design/DOMAIN_CONTEXT_MAP.md` | `` `dcu_698_object_t`（{n} 行）、Class 20 ACL（{a} 对象） `` | 155 / 150 |
| `docs/architecture/05-northbound.md` | `当前 {n} 行，测试断言` 与 `当前 {a} 项，测试断言` | 155 / 150 |
| `docs/architecture/06-product-domains.md` | 同上两条 | 155 / 150 |

### 4.2 人工改写的陈述（守卫用禁用串与引用检查兜底）

1. `docs/design/DCU_698_OBJECT_MODEL.md:244-246`：删除“两者不做 ACL 与对象表的逐项交叉校验（没有脚本比对 k_objects 与 g_objects）”，改为说明：三表仍手写，但由 `tests/test_dcu_698_catalog.c` 的运行时矩阵与 `ci/scripts/check_dcu_698_table_counts.py` 的计数/文档守卫共同校验；`OBJECT_COUNT <= ACL_MAX` 由静态断言守住。
2. `docs/architecture/06-product-domains.md:42`：把“三张表手工维护，已经发生漂移……”改为“D-43 已收口：三张表仍手写，但由声明头与守卫校验为同一真相；证据 `docs/evidence/DCU-D-43/`”。`:169` 的 D-43 行加已修复标记并指向证据。
3. `docs/architecture/00-debt-register.md:43`：D-43 行加 `【已修复 2026-12-xx，D-43 merge <sha>】` 与证据路径；D-38 证据行中把 `docs/design/DCU_698_OBJECT_MODEL.md:66` 的 698 计数例子改为“已由 D-43 收口”，不关闭 D-38。
4. `docs/architecture/09-architecture-refactor-proposal.md:266`：把“155/150/11 由一处生成”改为“155/150/11 由一处校验”，与实现方式一致。
5. 行号漂移：给测试文件加 include 后，`05/06` 中引用的 `tests/test_dcu_698_object_model.c:109`、`tests/test_dcu_698_appconn.c:39` 会移位；实现轮按新行号更新，或改为函数名引用。`check_doc_references.py` 只校验行存在，需人工核对。

## 5. 验证与证据计划（实现轮执行）

提交顺序（coordinator 2026-12-01）：先只提交测试与守卫（声明头先填占位或期望值也可），在旧文档树上保存红灯；再实测编码字节、更新文档并提交绿。红提交不得含文档数字改写，否则 baseline 不再可复现。

| 步骤 | 命令 | 期望产物 |
| --- | --- | --- |
| baseline 红 | 在未改文档的树上跑 `python3 -I ci/scripts/check_dcu_698_table_counts.py --root .` | `docs/evidence/DCU-D-43/red.log`；列出 136/131、132/126、缺失引用 |
| treatment 绿 | 文档与头更新后同一命令 | `docs/evidence/DCU-D-43/guards.log`；退出 0 |
| 守卫自检 | `python3 ci/scripts/run_guard_selftest.py` | `docs/evidence/DCU-D-43/selftest.log`；含新守卫 live/good/bad 三行与 N5-N9 |
| 聚焦测试 | `ctest --test-dir build -R 'test_dcu_698_(object_model|catalog|appconn|scheme_mgmt)$|test_driver_dlt698$' --output-on-failure` | `docs/evidence/DCU-D-43/focused.log` |
| 变异守卫 | `python3 ci/scripts/run_mutation_guards.py --build build --only DCU-D-43-...` | `docs/evidence/DCU-D-43/mutation.log`；四行各红后绿 |
| 验收 | `tests/acceptance` 中 698 相关用例（实现轮按既有脚本执行一次） | `docs/evidence/DCU-D-43/acceptance.log`；绿 |
| ASAN | 聚焦测试的 ASAN 构建（涉及解码/位图的用例） | `docs/evidence/DCU-D-43/asan.log`；无报告 |
| 文档引用 | `python3 ci/scripts/check_doc_references.py --root .` | 退出 0 |
| 产品零 diff | `git diff --stat -- cmd/dcu` | 空 |
| 构建与全量 | clean build + `check_build_warnings.py` + 全量 ctest（实现轮，一次） | `build.log`、`tests.log`；0 warnings、全绿 |

`/verify` 的 baseline/treatment 使用同一命令与原始产物；baseline 是“新守卫 + 旧文档”的红，不是复述日志。行为不变的核心证据是产品 diff 为空与对象列表内容不变（表内容未改）。

## 6. 未决分叉

1. **已定**：采用校验器，不做生成器；理由见 §0.2。
2. **已定**：声明头放 `tests/fixtures/`（与 `dcu_698_catalog_expected.h` 同目录），不放 `cmd/`；代价是给 3 个测试目标加 include 路径。
3. **已定**：写权限矩阵只覆盖非参数 OI；参数写权限由参数测试单独精确校验，避免同一期望写两遍。
4. **已定（coordinator 2026-12-01）**：不加源码守卫，禁止五个测试文件出现计数裸字面量；只用验收 grep 与评审。残余风险记录在此：未来有人在这五个测试文件里手写 155/150 时，不会被自动化拦住；R10-R12 的算术与 N1-N9 负例覆盖真正会改变三表关系的漂移。
5. **实现轮依赖**：`DCU_698_ACL_ENCODED_BYTES` 必须在实现轮构建并运行对象列表后取得；该值同时生成文档两处字节数。若实现轮无法构建，D-43 无法完成（测试本身也需要构建）。
6. **实现轮起点**：等待 edgec-verifier 合并 #6 且 main 前进后，从最新 main 开实现分支；本规格的基线 `34ec8e6b` 与分支只用于规格评审。
