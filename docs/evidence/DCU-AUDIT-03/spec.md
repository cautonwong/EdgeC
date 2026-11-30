# DCU-AUDIT-03 五栏规格：Class 23 总加组（2301..2308）标准一致性

> 状态：已实现（分支 `dcu/AUDIT-03-class23`，2026-11-30）。红/绿证据见同目录 `red.log`、`tests.log` 与 `verify.md`。
> 拍板：operator 2026-11-30「跟标准修，缺源回 DAR 5」（AUDIT-26 决策结果，`/tmp/dcu-audit-tasks/docs/plans/2026-11-30-dcu-audit-task-pool.md:46`）。
> 标准：`docs/698_parsed.md` 7.3.23（表190/191/192，5253-5413）、6.3.3.13（表36，TSA）、6.3.3.11（表34，DAR）。
> 串行依赖：本单实现在 AUDIT-02 合并后开始；与 AUDIT-02/04 共用 `cmd/dcu/dcu_698_object_model.c`、`cmd/dcu/dcu_698_axdr.c`、`cmd/dcu/dcu_698_appconn.c`，不并行。
> 审计证据：`/home/edge/EdgeC-dcu-remote-audit-2026-11-30.md` §3 P0-3；实现前代码（行号为 AUDIT-03 前基线）`cmd/dcu/dcu_698_object_model.c:41-92,393-403`、`cmd/dcu/dcu_698_group.h:23-38`、`cmd/dcu/dcu_698_group.c:41-82,130-185,192-242`、`cmd/dcu/dcu_698_axdr.c:518-561,636-653`、`cmd/dcu/dcu_698_appconn.c:90-94,190-197`。

## 1. 业务规则

### 1.1 标准结构（表190/191/192）

Class 23 共 8 个单例对象 2301..2308，各自一张配置表。表190 定义属性 A1..A18、方法 M1..M5；本单只接线 A2 与 M1/M3/M4/M5，其余按 §1.4 回 DAR 5。对象行数不变。

属性（表190/191）：

| 编号 | 名称 | 类型 |
| --- | --- | --- |
| A1 | 逻辑名 | static octet-string |
| A2 | 总加配置表 | static array |
| A3 | 总加有功功率 | dyn. long64 |
| A4 | 总加无功功率 | dyn. long64 |
| A5 | 总加滑差时间内平均有功功率 | dyn. long64 |
| A6 | 总加滑差时间内平均无功功率 | dyn. long64 |
| A7 | 总加日有功电量 | dyn. array |
| A8 | 总加日无功电量 | dyn. array |
| A9 | 总加月有功电量 | dyn. array |
| A10 | 总加月无功电量 | dyn. array |
| A11 | 总加剩余电量（费） | dyn. long64 |
| A12 | 当前功率下浮控控后总加有功功率冻结值 | dyn. long64 |
| A13 | 总加组滑差时间周期 | static unsigned |
| A14 | 总加组功控轮次配置 | static bit-string |
| A15 | 总加组电控轮次配置 | static bit-string |
| A16 | 总加组控制设置状态 | dyn. structure |
| A17 | 总加组当前控制状态 | dyn. structure |
| A18 | 换算及单位 | static structure |

A2 总加配置表∷=array 总加组配置单元；总加组配置单元∷=structure{
  参与总加的分路通信地址 TSA，
  总加标志 enum{正向（0），反向（1）}，
  运算符标志 enum{加（0），减（1）}
}。

A7..A10 总加日/月有功/无功电量∷=array 电能量；电能量∷=long64；第一个数组元素是总电能量，后面依次费率 1..n。单位/换算按 A18：A7/A9 为 kWh、换算 -4，A8/A10 为 kvarh、换算 -4。

方法（表192）：

| 编号 | 方法 | 参数 | 必选/可选 |
| --- | --- | --- | --- |
| M1 | 清空总加配置表 | NULL | 必选 |
| M2 | 执行 | Data | 可选，instance-specific |
| M3 | 添加一个总加配置单元 | 总加配置单元 | 可选 |
| M4 | 批量添加总加配置单元 | array 总加配置单元 | 可选 |
| M5 | 删除一个总加配置单元 | 参与总加的分路通信地址 TSA | 可选 |

### 1.2 配置表与身份

1. 成员在线上由 TSA 标识。TSA∷=octet-string(SIZE(2…17))，A-XDR 标签 0x55。同一组内 TSA 不得重复。
2. `slot_id` 只是产品内部的本地表绑定，不上线，也不由 M3/M4 写入（线上配置的成员 slot_id 恒 0）。A2 只编码成员已存储的 TSA 字节，禁止再按 slot_id 合成或改写地址。现状 `cmd/dcu/dcu_698_group.c:41-63` 的 `05 00 00 00 00 <slot>` 回退必须删除。
3. 域模型字段：`total_flag`（标准总加标志，0 正向/1 反向）与 `operator_flag`（标准运算符，0 加/1 减，替代原 `add_sub_flag` 的语义）。删除 `calc_flag`，不保留任何「参与」标志；已配置成员一律参与。
4. `dcu_698_group_add_member` 只接受 tsa_len 2..17；tsa_len 0 或 1 返回 -1。成员数量上限 `DCU_GROUP_MAX_MEMBERS = 16`。
5. M3/M4 对已存在 TSA 的单元是原地更新两个标志，不增加数量；M4 参数内重复 TSA 时后者覆盖前者，只占一个槽位。
6. M5 按 TSA 精确匹配（长度与字节都相等）删除一个单元；不匹配返回 -1（线上 DAR 6）。
7. M1 清空该组全部成员及任何内部缓存状态；空组再清空仍返回成功。

### 1.3 方法参数与 A2 编码

1. A2 数据：`01 NN` + NN 个配置单元，按插入顺序；单元编码为 `02 03 55 LL <TSA> 16 TT 16 OO`，TT 是总加标志，OO 是运算符标志。
2. M1 数据：`00`（NULL）；其他内容返回 DAR 7。
3. M3 数据：一个配置单元 `02 03 55 LL <TSA> 16 TT 16 OO`。结构个数不是 3、TSA 标签/长度非法、枚举 >1、尾部多于可选 0x00 时间标签，均返回 DAR 7。
4. M4 数据：`01 NN` + NN 个配置单元。NN 取 0..16，0 为成功空操作；NN > 16 或施加后成员数 > 16 返回 DAR 2，且整批不生效（原子）。任一单元非法返回 DAR 7，整批不生效。
5. M5 数据：`55 LL <TSA>`，LL 取 2..17；标签/长度非法返回 DAR 7。
6. 请求尾部的 TimeTag 仍按 `_time_tag_absent`：只能省略或为单字节 0x00；真实 TimeTag 返回 DAR 7。
7. 输入 TSA 标签沿用 `_take_group_tsa`：接受 0x55（标准）与既有的 0x09 兼容写法；响应一律输出 0x55。

### 1.4 属性读取合同

1. GET A2：DAR 0，返回 §1.3 的配置数组；空组为 `01 00`。
2. GET A3..A10：一律回 DAR 5（`EDGE_SLAVE_SRC_CLASS_MISMATCH`）。产品没有总加值 producer，`dcu_698_group_sample` 没有生产调用者；读路径不得先看 `has_sample`，也不得把内部滑差/总量状态编码上线。A3..A10 的 DAR 5 与本单内部是否有样本无关。
3. GET A1、A11..A18：DAR 5（表190 已定义但本单不实现）；GET A19 及以上：DAR 4（类未定义）。
4. 标量读通道 `_group_read` 与 A-XDR 读通道 `dcu_698_axdr_read_group` 对 A3..A10 必须给出同一 DAR 5。A2 标量读继续返回 member_count（现有测试口径），A-XDR 读返回配置数组。
5. SET A2..A18：ACL 只读，线上 DAR 3；直接走产品源时保持现有 `attr_mask` 口径（A2 已置位但无写处理器 → DENIED）。
6. A7..A10 的形状只锁标准 `array 电能量`：`array (1+n)` 个 `long64`，第一个是总电能量，其后费率 1..n，A18 换算按 §1.1。本单不定义费率个数 n、不接 producer、不广告数值；A7..A10 在 producer 存在前保持 DAR 5。

### 1.5 方法 DAR 合同

| 请求 | 产品源返回 | 线上 DAR |
| --- | --- | --- |
| M1 参数 NULL，组存在 | 0 | 0 |
| M1 参数非 NULL | TYPE_MISMATCH | 7 |
| M2 任意参数 | CLASS_MISMATCH | 5 |
| M3 合法单元 | 0 | 0 |
| M3 已存在 TSA | 0，原地更新 | 0 |
| M3 组已满且 TSA 新 | TEMPORARY | 2 |
| M3/M4 参数形状/枚举/TSA 非法 | TYPE_MISMATCH | 7 |
| M4 合法数组且容量足够 | 0，整批生效 | 0 |
| M4 数组导致成员数 > 16 | TEMPORARY，整批不生效 | 2 |
| M5 TSA 已配置 | 0 | 0 |
| M5 TSA 未配置 | NOT_FOUND | 6 |
| 方法号 6..255 | 直接源调用 UNDEFINED；线上 ACL 未广告 → 3 | 4 / 3 |
| OI 2309 及以上 | 直接源调用 NOT_FOUND；线上 ACL 无对象 → 3 | 6 / 3 |

ACL 与广告：`cmd/dcu/dcu_698_appconn.c:90-94,190-197` 保持 A1..A18 只读、方法 1..5 只读广告，不改计数。撤掉 A3..A10 的读广告会让 GET 在驱动 ACL 层变 DAR 3，违背「缺源回 DAR 5」，所以本单不改 ACL。对象行 `attr_mask` 保持 A2..A10（它不门 GET；SET 先被 ACL 拒），`method_mask` 由 {3,4,5} 改为 {1,3,4,5}（`cmd/dcu/dcu_698_object_model.c:403`）。

## 2. 不变量

1. 身份：每个成员有且只有一个 TSA（2..17 字节）；同一组内 TSA 唯一；A2 数组顺序等于插入顺序；A2 编码的 TSA 字节与存储逐字节相等，不合成、不改写。
2. 容量：任一组 `member_count <= 16`；A2 数组计数等于 member_count；M3/M4/M5 失败时配置表逐字节不变。
3. slot/TSA 分离：`slot_id` 不参与线上身份、匹配或编码；M5 只按 TSA 匹配；线上新增成员的 slot_id 为 0。
4. 无假总加：A3..A10 的读路径不读取 `dcu_group_state_t` 的总量/滑差字段，不因 `has_sample` 改变 DAR；`dcu_698_group_sample` 无生产调用者，其输出不是 A3..A10 的来源。
5. 标准编号：A2 单元固定为 structure(3){TSA, enum 总加标志, enum 运算符}；域模型只有 `total_flag` 与 `operator_flag`，没有 `calc_flag`/参与标志；方法只用 M1/M3/M4/M5 的编号与参数形状；不新增属性/方法号，不改 8 行对象。
6. 无动态内存：新增代码不使用 malloc/free；批量解析用固定 16 项数组，栈帧受 `check_stack_usage.py` 的 512 字节约束，必要时沿用 `dcu_698_axdr_action_file` 的 static scratch 模式。
7. 无新全局状态：仍只有 `g_groups[8]`；不新增线程、定时器或 DataHub 写点。
8. 配置只在 RAM：M1/M3/M4/M5 不写库、不落盘；重启后为空组（与现状一致）。

## 3. 可观测输出

以下字节是产品源收到的 ACTION Data 字段（不含 APDU 头；尾部可选 0x00 TimeTag）和 GET A2 返回的 A-XDR 数据。TSA 示例 `05 00 00 00 00 01` 是 6 字节表地址（`05` 是 645 地址长度码，`06` 是 TSA 长度）。

配置单元：

- U1 = `02 03 55 06 05 00 00 00 00 01 16 00 16 00`（总加标志 0 正向，运算符 0 加）
- U2 = `02 03 55 06 05 00 00 00 00 02 16 01 16 01`（反向，减）
- U3 = `02 03 55 06 05 00 00 00 00 03 16 00 16 00`（正向，加）

| 步骤 | 请求 Data | 期望 |
| --- | --- | --- |
| GET 2301 A2（空） | - | DAR 0，数据 `01 00` |
| ACTION 2301 M1 | `00` | DAR 0；GET A2 仍 `01 00` |
| ACTION 2301 M1 | `16 00` | DAR 7；表不变 |
| ACTION 2301 M3 | U1 | DAR 0；GET A2 = `01 01` + U1 |
| ACTION 2301 M4 | `01 02` + U2 + U3 | DAR 0；GET A2 = `01 03` + U1 + U2 + U3 |
| ACTION 2301 M3 | U2 改为 `02 03 55 06 05 00 00 00 00 02 16 00 16 00` | DAR 0；GET A2 顺序不变，U2 原地更新 |
| ACTION 2301 M5 | `55 06 05 00 00 00 00 02` | DAR 0；GET A2 = `01 02` + U1 + U3 |
| ACTION 2301 M5 | `55 06 05 00 00 00 00 02`（再删） | DAR 6；表不变 |
| ACTION 2301 M2 | `00` | DAR 5 |
| ACTION 2301 M3 | 结构个数 2 / TSA 长 1 / 枚举 2 / 非 0x00 尾字节 | DAR 7；表不变 |
| ACTION 2301 M4 | `01 00` | DAR 0；表不变 |
| ACTION 2301 M4 | 17 个单元 | DAR 2；表不变 |
| GET 2301 A3..A10 | - | 每项 DAR 5，无数据 |
| GET 2301 A1、A11..A18 | - | DAR 5 |
| GET 2301 A19 | - | DAR 4 |
| GET 2309 A2 | - | 产品源 DAR 6；线上 ACL 无对象 → DAR 3 |

2302..2308 行为与 2301 相同，各自独立配置表。A7..A10 在 producer 存在前的任何组状态下都不返回数组。表中 GET 的 DAR 是产品源口径；线上 ACL 只广告 A1..A18，GET A19 在驱动层先回 DAR 3，GET A1..A18 越过 ACL 后才落到上表的产品源 DAR。

## 4. 验收判据

1. 红先：在修复提交的父提交上，新增/改写后的 wire 级测试必须红。现状基线：M1 标准帧回 DAR 5、M4 标准 array 回 DAR 7、M5 标准 TSA 回 DAR 7、A3..A10 回 DAR 2。红日志存 `docs/evidence/DCU-AUDIT-03/red.log`；修复提交上同测试全绿。
2. A2 往返：M3 添加 U1、M4 批量添加 U2/U3、M3 原地更新、M5 删除、M1 清空，逐步断言 §3 的精确字节与 DAR；空组 `01 00`。
3. 方向语义：M3 写入总加标志 0/1 与运算符 0/1 后，A2 原样返回；域状态保存 `total_flag`/`operator_flag`，`calc_flag` 及参与标志不再存在；用标准帧（第二枚举 0）配置的成员参与内部聚合（现状会因 `calc_flag=0` 被跳过），该域测试在修复前红。
4. A3..A10 对 2301..2308 全部回 DAR 5（wire 与 `dcu_north_resolve_axdr` 两条路径），且不依赖 `has_sample`。
5. M1/M3/M4/M5 标准帧 DAR 0；M2 DAR 5；畸形参数 DAR 7；容量超限 DAR 2 且无部分生效；M5 缺失 TSA DAR 6；方法 6 直接源 DAR 4。
6. 更新既有测试到新合同：`tests/test_dcu_698_group.c`（标准单元、无 calc_flag、A7..A10 编码入口返回 -1）、`tests/test_dcu_698_axdr.c::test_product_class23_group_dar`、`tests/test_dcu_698_p4_matrix.c::test_p4_class23_group`（A3..A10 DAR 5、M1 成功、M5 NULL DAR 7）、`tests/test_dcu_698_object_model.c::test_class23_group_rows_are_empty`（method_mask {1,3,4,5}、M1 成功、M5 NULL TYPE_MISMATCH）；`tests/test_dcu_698_appconn.c::test_class23_group_acl_is_read_only` 不改。
7. 变异守卫登记 `ci/mutation_guards.tsv` 并在 `ci/scripts/run_guard_selftest.py` 有正反夹具：
   - `DCU-AUDIT-03-class23-dar5`：把 A3..A10 的 CLASS_MISMATCH 改回 TEMPORARY，DAR 5 测试必须变红；
   - `DCU-AUDIT-03-class23-m4-batch`：把 M4 解码退回按 TSA 删除，批量添加测试必须变红。
8. `ctest --test-dir build -R 'dcu|dlt698' --output-on-failure` 56/56。
9. ASAN/UBSAN：`test_dcu_698_group`、`test_dcu_698_axdr`、`test_dcu_698_p4_matrix` 在 sanitizer 构建下无报告；Clean Release 无新增第一方 warning；`ci/scripts/check_coverage.py` 的 `cmd/dcu` 下限 86.8%（`ci/baseline/coverage_floor.txt:44`）不降。
10. 静态门禁：`check_stack_usage.py`、`check_no_dynamic_memory.py`、`check_public_structs.py`、`check_component_boundary.py` 全绿；不新增动态分配、不带 `stack-ok` 豁免。

## 5. 非目标

- 不接总加值 producer：不新增采样调用、定时器、DataHub/645 取数、报表或持久化；A3..A10 保持 DAR 5。
- 不实现 Class 13 控制执行：A13..A17 的控制语义与 M2 执行均不做，回 DAR 5。
- 不新增对象行/属性/方法号；不改 8 行 2301..2308 与对象总数。
- 不改 `dcu_698_appconn.c` 的 ACL 计数与内容（A1..A18、M1..M5）。
- 不改 `foundation/`、`dlt698_codec`、驱动 DAR 映射（不新增 DAR 8）。
- 不动 AUDIT-02（F001）与 AUDIT-04（4300）的对象行/处理器；串行域只改本单需要的 Class 23 分支。
- 不把 `dcu_698_group_sample` 的输出接到任何线上路径；本单保留该内部/测试引擎，不删除（D5）。

## 已拍板决策（verifier，2026-11-30）

D1. A7..A10 广告：保留 ACL A1..A18 只读、`attr_mask` A2..A10；GET A3..A10 无条件回 DAR 5。不撤 ACL，否则请求在驱动层变 DAR 3，既违背「缺源回 DAR 5」又隐藏标准属性。A1/A11..A18 回 DAR 5，A19 回 DAR 4。

D2. 日/月电量：不定义费率个数 n、不接 producer。只锁标准 `array 电能量`（元素 long64）形状与 A18 换算；A7..A10 在 producer 存在前保持 DAR 5。

D3. `calc_flag`：从线上与域模型删除。保留标准总加标志为 `total_flag`（0 正向/1 反向），标准运算符为 `operator_flag`（0 加/1 减，替代 `add_sub_flag`）；不保留任何「参与」标志，已配置成员一律参与。

D4. 容量满：回 DAR 2（`EDGE_SLAVE_SRC_TEMPORARY`），在偏差记录中登记为临时产品限制；DAR 8 需要扩展 `edge_slave_plane.h` 的 rc 映射与驱动表，超出本单。

D5. `dcu_698_group_sample`：保留为内部/测试域引擎，不删除；不得被任何生产路径或读路径引用。

## 偏差与后续

- D-AUDIT-03-1：组满回 DAR 2 而不是标准 DAR 8「越界」。原因：`edge_slave_plane.h` 的 `edge_slave_src_rc_t` 与驱动 DAR 映射没有 DAR 8，扩展超出本单。后续在扩展 rc 映射或接入 producer 时复核；本单不静默选择。
