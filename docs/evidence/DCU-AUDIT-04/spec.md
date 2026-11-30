# DCU-AUDIT-04 五栏规格：Class 19 设备管理（4300、4307..4309）标准一致性

> 状态：spec 已评审，D1..D7 已拍板；实现等 AUDIT-02、AUDIT-03 合并后开始。本轮只写规格，不改产品代码、不跑构建/测试。
> 拍板：2026-11-30 operator「跟标准修，缺源回 DAR 5」（AUDIT-26 决策，`/tmp/dcu-audit-tasks/docs/plans/2026-11-30-dcu-audit-task-pool.md` AUDIT-04）；评审决策 D1..D7 见文末。
> 标准：`docs/698_parsed.md` 7.3.19 表178/179/180（`:4911-4984`）；OI∷=long-unsigned（`:2186`）；DAR 映射见 6.3.3.11（表34）。
> 审计：`/home/edge/EdgeC-dcu-remote-audit-2026-11-30.md` §3 P0-4。
> 串行依赖：与 AUDIT-02、AUDIT-03 共用 `cmd/dcu/dcu_698_object_model.c`、`cmd/dcu/dcu_698_axdr.c`、`cmd/dcu/dcu_698_appconn.c`；本单实现排在 AUDIT-03 合并后，先 rebase 再改，不并行。
> 现状代码：`cmd/dcu/dcu_698_devmgr.c:111-123,144-146`；`cmd/dcu/dcu_698_object_model.c:104-107,428-438`；`cmd/dcu/dcu_698_axdr.c:655-675`；`cmd/dcu/dcu_698_appconn.c:77-82,185-188`；`cmd/dcu/dcu_698_class_event.c:268-285`。

## 0. 结论先行

1. A5/A6 是编号错位。标准 A5 = 子设备列表 `array OI`，A6 = 支持规约列表 `array visible-string`；现状把规约列表编在 A5（`cmd/dcu/dcu_698_devmgr.c:111-123,144-146`）。产品有规约列表来源（`dcu_devmgr_info_t.protocols`），所以 A6 回真实数据；产品没有子设备列表来源，A5 按拍板回 DAR 5（D1：不返回空数组，空数组会暗示产品有一个真实的空子设备列表）。
2. M5 事件初始化必须真的清空事件存储：清 3000/3005/3011 的记录、条数与最近发生/结束时间，保留各对象的配置（关联对象表、门限、上报标识、有效标识）；一个绑定的事件存储都没清到就回 DAR 5。现状 `_devmgr_event_init` 空 `return 0`（`cmd/dcu/dcu_698_object_model.c:104-107`）是假成功。内部 `dcu_soe_event_engine_t` 没有 698 对象面、也没有 clear API，按 D3 排除，不属于本单的 698 事件存储。
3. 4307..4309 保持诚实 DAR 5：产品没有子设备管理来源，所有类定义属性/方法都只回 DAR 5，不返回数据、不返回成功；不新增对象行，不改 ACL。
4. ACL 不变：A1..A10 与方法 1..6（4307..4309 另加 127..129）继续只读广告；对象行只广告真实可读的 A2..A4、A6，GET 未支持属性由 `dcu_698_axdr_read_devmgr` 回 DAR 5。
5. M3 只清统计（`dcu_698_stat_reset()`），`_devmgr_data_init` 不再调用 `dcu_698_group_init()`；Class 23 的 A2 成员配置是静态配置，不是设备数据，M3 必须保留（D4）。

## 1. 业务规则（Business Rules）

### 1.1 标准结构与编号（表178/179/180）

Class 19 对象 `4300`（电气设备）与 `4307/4308/4309`（水/气/热设备）共用接口类 19。属性 A1..A10、方法 M1..M6 的编号与参数以标准为准，不得沿用现状的 A5 规约错位。

| 编号 | 属性 | 标准类型 | 产品来源判断 | 产品源返回 | 线上 DAR |
| --- | --- | --- | --- | --- | --- |
| A1 | 逻辑名 | octet-string | 无（本单不做） | CLASS_MISMATCH | 5 |
| A2 | 设备描述符 | visible-string | `dcu_devmgr_info_t.descriptor` | 0 | 0 |
| A3 | 版本信息 | structure(6) of visible-string | `vendor_code/sw_version/sw_date/hw_version/hw_date/vendor_ext` | 0 | 0 |
| A4 | 生产日期 | date_time_s | `prod_year..prod_sec` | 0 | 0 |
| A5 | 子设备列表 | array OI（元素 long-unsigned） | 无子设备来源 | CLASS_MISMATCH | 5（D1） |
| A6 | 支持规约列表 | array visible-string | `protocols[0..protocol_count)` | 0 | 0 |
| A7 | 允许跟随上报 | bool | 无设备级上报开关来源 | CLASS_MISMATCH | 5 |
| A8 | 允许主动上报 | bool | 无设备级上报开关来源 | CLASS_MISMATCH | 5 |
| A9 | 允许与主站通话 | bool | 无设备级通话开关来源 | CLASS_MISMATCH | 5 |
| A10 | 上报通道 | array OAD | 无设备级上报通道来源 | CLASS_MISMATCH | 5 |
| A11+ | 类未定义 | - | - | UNDEFINED | 线上 ACL 3 |

| 方法 | 参数（标准） | 标准语义 | 产品源返回 | 线上 DAR |
| --- | --- | --- | --- | --- |
| M1 复位 | NULL | 设备复位重启 | CLASS_MISMATCH，无副作用 | 5 |
| M2 执行 | Data | 通用执行，instance-specific | CLASS_MISMATCH，无副作用 | 5 |
| M3 数据初始化 | NULL | 清空设备数据区 | 0（只清统计；Class 23 成员配置与滑差状态保留，见 §1.4） | 0 |
| M4 恢复出厂参数 | array OAD | 配置恢复到出厂设置 | CLASS_MISMATCH，无副作用 | 5 |
| M5 事件初始化 | NULL | 清空所有事件存储区 | 0 且有绑定事件存储被清；否则 CLASS_MISMATCH | 0 / 5 |
| M6 需量初始化 | NULL | 当前需量对象清零 | 0（全部需量通道，见 §1.4） | 0 |
| M7+ | - | - | UNDEFINED | 线上 ACL 3 |

属性来源规则：

1. A2/A3/A4 是现状已接来源的属性，本单保持编号与编码不变，不得回退成 DAR 5。
2. A6 的规约列表只能来自 `dcu_devmgr_info_t.protocols`，按 `protocol_count` 截断到 `DCU_DEVMGR_MAX_PROTOCOLS`（8）；每项是一个 visible-string，长度受 `DCU_DEVMGR_PROTOCOL_LEN - 1`（31）与 A-XDR visible-string 的 127 上限约束。`protocol_count == 0` 时返回空数组 `01 00`，仍是成功，不伪造规约。
3. A5 不得再返回 visible-string 数组，也不得返回空数组 `01 00`（D1：空数组会暗示产品有一个真实的空子设备列表）。产品没有子设备来源，按拍板一律回 DAR 5。
4. A7..A10 已由表178 定义，但产品没有设备级跟随上报/主动上报/通话开关和上报通道来源，一律回 DAR 5；不得编码 `false`/0/空数组冒充来源。
5. A1 逻辑名不在本单范围，保持 DAR 5；不得用 OI 字节伪造 octet-string。
6. 两个读通道必须给出同一 DAR 口径：`dcu_698_axdr_read_devmgr`（wire GET）对 A5/A7..A10 回 CLASS_MISMATCH、对 A6 回列表数据；直接读处理器 `_devmgr_read` 对 A5/A7..A10 回 CLASS_MISMATCH、对 A6 回 `protocol_count`。`dcu_698_read` 是标量门面，属性不在 `attr_mask` 时先回 -1，掩码内才进入处理器。
7. 方法参数解码：
   - M1/M3/M5/M6 只接受 NULL（单字节 `00`）且无可选时间标签；非 NULL 或多余字节回 TYPE_MISMATCH（DAR 7）。
   - M2 接受任意 Data（NULL 也是 Data）；缺来源回 DAR 5，不执行。
   - M4 接受任意请求体（标准 `array OAD` 是其合法子集）；缺来源回 DAR 5，不解析、不恢复任何配置。
   - 方法号 7 及以上按类未定义处理：产品源 UNDEFINED（DAR 4）；线上 ACL 未广告，驱动先回 DAR 3。

### 1.2 子设备 OI 4307..4309

1. 三行保持空对象行：无 `read`/`method`/`read_axdr`/`action_axdr`、无实例、空 `attr_mask`/`method_mask`。
2. GET A1..A10 → CLASS_MISMATCH（DAR 5）；GET A11+ → UNDEFINED（产品源 DAR 4；线上 ACL 只广告 A1..A10，先回 DAR 3）。
3. ACTION M1..M6 与 OI 专属方法 127..129 → CLASS_MISMATCH（DAR 5）；M130+ → UNDEFINED（产品源 DAR 4；线上 ACL 未广告 130，先回 DAR 3）。
4. 不返回任何子设备数据，不返回成功，不把 4307..4309 塞进 4300 A5 的列表。

### 1.3 M5 事件初始化语义

1. 清空范围是对象表里已绑定实例的事件存储：`3000`（失压事件）、`3005`（过流事件）、`3011`（停电事件）。`3009/300C/3013` 无实例且无事件生产者，`300B`（Class 24）无实例且无事件引擎；这些对象没有可清存储，清空是空操作，不得把它们当成有数据而假报成功。
2. 每个事件存储清空的数据字段：`record_count = 0`、`records[]` 全零（含快照 blob）、`last_start_time = {0}`、`last_end_time = {0}`。
3. 保留的配置字段：`oi`、`snapshot_oads[]`、`snapshot_count`、`threshold`、`delay_s`、`report_flag`（A11）、`is_enabled`（A12）。清空历史记录不等于恢复默认配置。
4. M5 不触碰：需量、统计、档案、参数、文件会话、停上电检测器与 bridge 状态（`outage_active_prev`）；也不触碰内部 `dcu_soe_event_engine_t`（内部引擎，不是 698 事件存储；D3）。
5. 清空后若再次发生恢复事件，`dcu_698_event_append(recover=true)` 找不到活动记录，返回 -1 且不写结束时间；不得为丢失的起点伪造终点。
6. 返回值：至少一个绑定事件存储被清空 → 0；一个绑定事件存储都没有（对象表未装配事件实例）→ CLASS_MISMATCH（DAR 5），不得空 `return 0`。生产组合根必须在开始服务前绑定 3000/3005/3011 三个实例。
7. 3000/3005 的既有对象级 M1（单事件对象复位）保持可用；M5 与对象级 M1 共用同一清空实现，避免两套语义漂移。

### 1.4 M3 数据初始化和 M6 需量初始化

1. M3 只清设备测量数据：`dcu_698_stat_reset()`（统计引擎）。`_devmgr_data_init` 不得调用 `dcu_698_group_init()`（D4）；M1/M4 也不触发该 reset。
2. Class 23 总加组的成员配置（A2）是静态配置，不是设备数据；M3 保留 `2301..2308` 的成员配置。总加组内部滑差/状态也不由 M3 清除；本单不新增总加组样本 reset API。
3. M3 不清事件（M5）、不清需量（M6）、不清档案、参数、文件或日历。
4. M6 调 `dcu_698_demand_reset(-1)`（`cmd/dcu/dcu_698_demand.c:51-57`），清零所有 meter slot 的所有需量通道（最大需量与需量时标）；清后 `dcu_698_demand_get` 返回 0 值与时标 0（D6）。
5. M3/M6 的参数必须是 NULL；非 NULL 回 DAR 7 且不产生任何清空副作用。

### 1.5 ACL 与对象行

1. `k_attrs_devmgr` 保持 A1..A10 只读，`k_methods_devmgr` 保持方法 1..6，`k_methods_devmgr_sub` 保持 1..6 + 127..129（`cmd/dcu/dcu_698_appconn.c:77-82,185-188`）。ACL 是对象列表的唯一来源，本单不改 ACL，也不改对象列表字节。
2. `4300` 对象行：`attr_mask` 由 A2..A5 改为 A2,A3,A4,A6；`method_mask` 保持 {1,3,4,5,6}（D5：M2 可选、无来源，不广告）；`read`/`method`/`read_axdr`/`action_axdr` 处理器保持不变。注意 `attr_mask` 不门 GET（GET 走 `read_axdr`）；A5/A7..A10 的 DAR 5 由读处理器按类定义判断。
3. `4307/4308/4309` 行不变。
4. 同步注释：`cmd/dcu/dcu_698_devmgr.h:59-75` 的属性/方法说明、`cmd/dcu/dcu_698_object_model.c:428-429` 的行注释必须改成 A2..A4/A6 与 M1/M3/M4/M5/M6 的新口径，不留 A5=规约列表的旧描述。

### 1.6 DAR 映射（沿用 `foundation/include/edge_slave_plane.h:64-72`）

| 产品源返回 | 线上 DAR |
| --- | --- |
| 0 | 0 成功 |
| EDGE_SLAVE_SRC_TEMPORARY（-24） | 2 暂时失效 |
| EDGE_SLAVE_SRC_DENIED（-25） | 3 拒绝 |
| EDGE_SLAVE_SRC_UNDEFINED（-23） | 4 对象未定义 |
| EDGE_SLAVE_SRC_CLASS_MISMATCH（-21） | 5 类/对象不匹配（本单的「缺源」口径） |
| EDGE_SLAVE_SRC_NOT_FOUND（-20） | 6 对象不存在 |
| EDGE_SLAVE_SRC_TYPE_MISMATCH（-22） | 7 类型不匹配 |

## 2. 不变量（Invariants）

1. **无假成功**：M3/M5/M6 返回 0 当且仅当对应的存储效果已发生；M1/M2/M4 永不返回 0；M5 返回 0 时每个已绑定事件存储的 `record_count` 必须为 0、记录全零、最近发生/结束时间为零。
2. **A5/A6 编号**：A5 的类型是 `array OI`（元素 long-unsigned，标签 0x12），A6 的类型是 `array visible-string`（元素标签 0x0A）；规约列表只在 A6 出现，子设备 OI 只在 A5 出现（D1：A5 恒回 DAR 5，不返回空数组）；不存在「A5 返回 visible-string 数组」的路径。
3. **M5 清空范围**：每个已绑定事件存储（3000/3005/3011）都被清到 §1.3 的状态；未绑定实例的对象（3009/300C/3013/300B）不参与、也不阻止成功；配置字段逐字节保留。
4. **M5 不越界**：M5 不改需量、统计、档案、参数、文件会话、停上电检测器/bridge 状态与内部 `dcu_soe_event_engine_t`（内部引擎，不是 698 事件存储；D3）；M3 不改事件/需量；M6 不改事件/统计。
5. **零动态内存**：新增代码不使用 `malloc`/`free`，事件清空只写已绑定实例的静态存储；`check_no_dynamic_memory.py` 通过。
6. **无新对象行/无新全局状态**：不新增 OI 行，不新增全局缓冲区；只复用 `g_devmgr_info`、`g_objects` 与节点已有的事件实例。
7. **ACL/mask 一致**：ACL 广告面（4300 A1..A10、M1..M6；4307..4309 A1..A10、M1..M6+127..129）保持为类定义全集；对象行掩码是广告面的子集（A2,A3,A4,A6；M1,M3,M4,M5,M6）。广告面内、掩码外的属性 GET 必须回 DAR 5，方法 ACTION 必须回 DAR 5，不得变成 DAR 3/4/6；掩码内的属性 GET 必须回数据，M3/M5/M6 必须回 0 或 DAR 5（M5 无存储时）。
8. **4307..4309 诚实**：三行始终空掩码、无实例；任何属性/类定义方法只回 DAR 5，任何成功返回都视为缺陷。
9. **参数形状**：M1/M3/M5/M6 的非 NULL 参数回 DAR 7 且无副作用；M2/M4 的缺源判断不依赖参数内容。
10. **编码有界**：A6 编码受 `protocol_count <= 8`、单项长度 <= 31、visible-string <= 127 约束；缓冲不足返回 -1 且不越界写（`cap` 边界测试保留）。
11. **M3 配置保留**：`_devmgr_data_init` 只调用 `dcu_698_stat_reset()`，不调用 `dcu_698_group_init()`；`2301..2308` 的 A2 成员配置在 M3 前后逐字节相同；M3 也不改变总加组内部滑差/状态（D4）。

## 3. 可观测输出（Observable Outputs）

以下字节是 GET 的 Data 字段（含 A-XDR 标签）与 ACTION 的参数 Data；APDU 外层由 `dlt698_codec` 既有编码负责。请求 APDU 示例沿用 `tests/test_dcu_698_p4_matrix.c` 的 helper 口径。

### 3.1 GET 4300

| 请求 APDU | 期望 |
| --- | --- |
| `05 01 01 43 00 06 00 00`（A6） | DAR 0，Data = `01 02 0A 0A 44 4C 2F 54 36 39 38 2E 34 35 0A 0C 44 4C 2F 54 36 34 35 2D 32 30 30 37`（28 字节） |
| `05 01 01 43 00 05 00 00`（A5） | GetResult ::= DAR，DAR = 5；D1：不返回空数组 `01 00` |
| `05 01 01 43 00 02 00 00`（A2） | DAR 0，Data = `0A 0E 45 64 67 65 43 2D 44 43 55 2D 34 33 30 30`（"EdgeC-DCU-4300"） |
| `05 01 01 43 00 03 00 00`（A3） | DAR 0，Data = `02 06` + 6 个 visible-string：`0A 04 45 44 47 43`、`0A 04 56 31 2E 30`、`0A 06 32 36 31 31 32 38`、`0A 04 48 31 2E 30`、`0A 06 32 36 30 31 30 31`、`0A 08 45 44 47 43 30 30 30 31`（共 46 字节） |
| `05 01 01 43 00 04 00 00`（A4） | DAR 0，Data = `1C 07 EA 0B 1C 00 00 00` |
| `05 01 01 43 00 01 00 00`（A1） | DAR 5 |
| A7/A8/A9/A10（`43 00 07..0A`） | 每项 DAR 5，无 Data |
| A11（`43 00 0B`） | 线上 ACL 未广告 → DAR 3；直接产品源 → UNDEFINED（DAR 4） |

A6 的 `01 02` 是 array(2)，`0A 0A`/`0A 0C` 是两项 visible-string 的标签与长度；协议列表默认值来自 `dcu_devmgr_info_t` 的 `"DL/T698.45"`、`"DL/T645-2007"`。A6 的列表内容不随 GET 次数或事件清空变化。

### 3.2 ACTION 4300

| 请求 APDU（参数 Data 在 OMD 后） | 期望 DAR |
| --- | --- |
| `07 01 03 43 00 01 00 00 00`（M1 NULL） | 5 |
| `07 01 03 43 00 02 11 00 00`（M2 Data = unsigned 0） | 5 |
| `07 01 03 43 00 03 00 00 00`（M3 NULL） | 0；统计计数归零；Class 23 成员配置与总加组状态不变（D4） |
| `07 01 03 43 00 04 01 00 00`（M4 array(0) OAD） | 5；配置不变 |
| `07 01 03 43 00 05 00 00 00`（M5 NULL，已绑定 3000/3005/3011） | 0；三个事件存储被清 |
| `07 01 03 43 00 05 00 00 00`（M5 NULL，未绑定任何事件存储） | 5 |
| `07 01 03 43 00 06 00 00 00`（M6 NULL） | 0；全部需量通道清零 |
| M1/M3/M5/M6 非 NULL（如 `16 00`） | 7，且无副作用 |
| M7（`43 00 07`） | 线上 ACL 未广告 → DAR 3；直接产品源 → UNDEFINED（DAR 4） |

M4 的标准 `array OAD` 参数形如 `01 NN` + NN × `51 XX XX XX XX`；空数组 `01 00`。无论参数内容如何，缺出厂来源一律 DAR 5，不恢复任何 OAD。

**M3 的跨类观测（D4）**：先用 Class 23 域 API（或 AUDIT-03 合并后的 2301 M3 标准帧）配置一个成员，记下 GET 2301 A2 的字节；ACTION 4300 M3 后，GET 2301 A2 必须与配置前逐字节相同，同时 `dcu_698_stat_get_entries(0x2100, …)` 的 `out_count` 为 0（或 GET 2100 A2 的条目计数归零）。现状 `_devmgr_data_init` 调 `dcu_698_group_init()`（`cmd/dcu/dcu_698_object_model.c:97-102`），该观测在父提交上必红。

### 3.3 M5 前后的事件对象 GET

用 `dcu_698_event_append(&evt_3000, 1, 123, 1700000000, false)`（3005/3011 同理）各造一条活动记录，并把 3000 的 `report_flag` 设为 2、`is_enabled` 设为 true、`snapshot_count` 设为 2。ACTION M5 前：

| GET | 期望（M5 前） |
| --- | --- |
| 3000 A3（`30 00 03 00`） | `02 04 12 00 01 12 00 00 12 00 00 12 00 00`（表1 计数 1，其余 0） |
| 3000 A6（`30 00 06 00`） | `01 01` + 一条记录结构（非空） |
| 3000 A11/A12 | `16 02` / `03 01` |
| 3011 A2（`30 11 02 00`） | `01 01` + 一条停电记录结构（非空） |

ACTION M5（DAR 0）后：

| GET | 期望（M5 后） |
| --- | --- |
| 3000 A3 | `02 04 12 00 00 12 00 00 12 00 00 12 00 00` |
| 3000 A6 | `01 00` |
| 3000 A11/A12 | `16 02` / `03 01`（配置保留） |
| 3000 A2 | 与 M5 前逐字节相同（`snapshot_oads` 保留） |
| 3005 A3/A6 | 同 3000：计数归零 / `01 00` |
| 3011 A2 | `01 00` |
| 3009/300C/3013/300B | 仍按现状回 DAR 5 或空行，不因 M5 变成功数据 |

### 3.4 4307..4309

| 请求 | 期望产品源返回 | 线上 DAR |
| --- | --- | --- |
| GET A1..A10 | CLASS_MISMATCH | 5 |
| GET A11+ | UNDEFINED | 3（ACL 先拒） |
| ACTION M1..M6、127..129 | CLASS_MISMATCH | 5 |
| ACTION M130+ | UNDEFINED | 3（ACL 先拒） |

### 3.5 ACL/对象列表

`dcu_698_appconn_object_list` 的输出逐字节不变：4300 仍广告 A1..A10、M1..M6；4307..4309 仍广告 A1..A10、M1..M6、127..129。既有 `tests/test_dcu_698_appconn.c::test_class19_devmgr_acl_is_read_only` 不改。

## 4. 验收判据（Acceptance Criteria）

1. **红先**：在父提交 `01662ca7` 上先落测试并跑出红；红日志存 `docs/evidence/DCU-AUDIT-04/red.log`。现状必红的观测：
   - GET 4300 A6 回 DAR 5（应为 28 字节规约列表）；
   - GET 4300 A5 回 28 字节 visible-string 数组（应为 DAR 5；D1 明确不返回空数组）；
   - ACTION 4300 M5 回 DAR 0 但 3011/3000/3005 记录未清（应清零或回 DAR 5）；
   - ACTION 4300 M3 清掉已配置的 2301 A2 成员（应保留，D4）；
   - 4300 行 `attr_mask`/`method_mask` 与 §1.5 不一致。
2. **标准帧往返**：改写/新增以下用例并断言 §3 的精确字节与 DAR：
   - `tests/test_dcu_698_p4_matrix.c`：`test_p4_class19_device_mgmt`（A5/A6/A7..A10、M1..M6 DAR）；新增 `test_p4_class19_a5_a6_standard_types`、`test_p4_class19_m5_clears_event_storage`、`test_p4_class19_m5_without_event_storage_dar5`、`test_p4_class19_m3_preserves_group_config`（配置 2301 成员后 ACTION 4300 M3，GET 2301 A2 逐字节不变、统计计数归零）。
   - `tests/test_dcu_698_devmgr.c`：A5 编码测试改为「A5 回 CLASS_MISMATCH，不返回空数组（D1）」；新增 A6 精确编码与 cap 边界；保留 M1/M4 诚实 DAR 5 与 M3/M5/M6 分派测试，新增 M5 把 ops 返回码原样上抛的用例。
   - `tests/test_dcu_698_axdr.c::test_product_class19_devmgr_dar`：A6 成功、A5 DAR 5、A1/A7..A10 DAR 5、M5 无实例 DAR 5；SET A6 直接产品源由 DAR 5 改为 DENIED（A6 已在 attr_mask，只读无写处理器）。
   - `tests/test_driver_dlt698.c::test_slave_class19_devmgr_dar`：A6 wire 数据、A5 DAR 5、M5 无绑定实例 DAR 5、M1/M2/M4 DAR 5、M3/M6 DAR 0。
   - `tests/test_dcu_698_object_model.c::test_class19_devmgr_rows_are_empty`：`attr_mask` = {2,3,4,6}，`method_mask` = {1,3,4,5,6}（D5），M5 无实例回 CLASS_MISMATCH。
3. **M5 真清空**：`test_p4_class19_m5_clears_event_storage` 绑定 3000/3005/3011 实例并各造一条记录，ACTION M5 后按 §3.3 断言三个存储归零且配置保留；`test_p4_class19_m5_without_event_storage_dar5` 断言零绑定回 DAR 5。
4. **M3 保留配置**：`test_p4_class19_m3_preserves_group_config` 先配置 2301 成员，ACTION 4300 M3 后 GET 2301 A2 逐字节不变、`dcu_698_stat_get_entries(0x2100, …)` 计数为 0；父提交上红（当前 `_devmgr_data_init` 调 `dcu_698_group_init()` 会清成员），修复后绿。现状没有测试显式断言 M3 清 Class 23 配置；若实现时发现其它用例依赖旧 wipe 行为，一并按 D4 更新。
5. **方法掩码**：断言 4300 行方法掩码按 §1.5 与 D5 保持 {1,3,4,5,6}；ACL 测试保持 A1..A10、M1..M6 只读广告不变。
6. **变异守卫**（登记 `ci/mutation_guards.tsv`，`run_mutation_guards.py --only …` 先红后绿）：
   - `DCU-AUDIT-04-m5-event-clear`：把 `_devmgr_event_init` 的清空调用去掉（只留 `return 0`），`test_p4_class19_m5_clears_event_storage` 必须红；
   - `DCU-AUDIT-04-a5-a6-swap`：把 A6 编码分支改回 A5（或把 `case 6` 改回 `case 5`），`test_p4_class19_a5_a6_standard_types` 必须红；
   - `DCU-AUDIT-04-m3-preserves-group-config`：把 `dcu_698_group_init()` 重新加回 `_devmgr_data_init`，`test_p4_class19_m3_preserves_group_config` 必须红（D4）。
7. `ctest --test-dir build -R 'dcu|dlt698' --output-on-failure` 全绿，基线 56/56（新增用例放在既有测试文件内，不新增 ctest 条目）；原始输出存 `docs/evidence/DCU-AUDIT-04/tests.log`。
8. **ASAN/UBSAN**：`test_dcu_698_p4_matrix`、`test_dcu_698_devmgr`、`test_dcu_698_axdr`、`test_driver_dlt698` 在 sanitizer 构建下 0 报告。
9. **静态门禁**：Clean Release 0 新增第一方告警（`check_build_warnings.py`）；`check_no_dynamic_memory.py`、`check_stack_usage.py`、`check_public_structs.py`、`check_component_boundary.py`、`run_guard_selftest.py` 全绿；`cmd/dcu` line coverage 不低于 `ci/baseline/coverage_floor.txt:44` 的 86.8%。
10. **注释同步**：`cmd/dcu/dcu_698_devmgr.h` 与 `cmd/dcu/dcu_698_object_model.c` 的行注释更新到 §1.5 口径；行为、日志与设计文档文字一致。

## 5. 非目标（Non-Goals）

- 不接子设备列表来源：4307..4309 保持 DAR 5，A5 按 D1 回 DAR 5，不返回空数组；不新增对象行/OI。
- 不接设备身份、复位、出厂镜像来源：A1、A7..A10、M1、M2、M4 保持 DAR 5；A3 版本信息保持现有来源与编码。不下发复位，不恢复任何配置。
- 不做规约自动发现或按编译特性枚举：A6 直接返回 `dcu_devmgr_info_t.protocols` 的产品配置。
- 不改 ACL/对象列表内容与计数；不做 D-43「对象表/ACL/参数白名单同源」重构。
- 内部 `dcu_soe_event_engine_t` 是内部引擎，不是 698 事件存储；M5 不清它，也不新增 `dcu_soe_clear` 或 3106 对象行（D3）。
- 不新增动态内存、线程、定时器或持久化；不改 `foundation/`、`dlt698_codec` 与驱动 DAR 映射。
- M3 只清统计，不清 Class 23 成员配置与滑差状态；不新增总加组样本 reset API（D4）。M6 清全部需量通道（D6）。
- 不与 AUDIT-02/AUDIT-03 并行改共享文件；实现前先 rebase 到 AUDIT-03 之后的 `feat/dcu`。

## 已拍板决策（verifier，2026-11-30）

D1. **A5 子设备列表回 DAR 5，不返回空数组。** 产品没有子设备来源；空数组会暗示产品有一个真实的空子设备列表，与「缺源回 DAR 5」口径冲突。4307..4309 也不是 4300 的子模块。A5 保持 `CLASS_MISMATCH`（DAR 5），对象行 `attr_mask` 不置 A5。

D2. **A6 用现有 `dcu_devmgr_info_t.protocols` 静态来源。** 不新增按构建特性枚举的来源；A6 编码 `array visible-string`，默认两项 `"DL/T698.45"`、`"DL/T645-2007"`。静态列表与启用驱动可能漂移（例如启用 Modbus），由产品配置 `dcu_698_devmgr_set_info` 负责，登记为残余风险。

D3. **M5 只清 3000/3005/3011 的数据字段；零绑定回 DAR 5。** 3009/300C/3013/300B 无实例、无生产者，清空是空操作。内部 `dcu_soe_event_engine_t` 保存 3011/3106 记录，但没有 698 对象面、也没有 clear API，它是内部引擎，不是本单定义的 698 事件存储；本单不清它，不新增 `dcu_soe_clear`。一个绑定事件存储都没有时 M5 回 DAR 5，不得空成功。

D4. **M3 只清统计，保留 Class 23 成员配置（本单的行为变更）。** `_devmgr_data_init` 只调用 `dcu_698_stat_reset()`，不得调用 `dcu_698_group_init()`；`2301..2308` 的 A2 成员配置是静态配置，不是设备数据，M3 前后逐字节相同；总加组内部滑差/状态也不由 M3 清除。本单不新增总加组样本 reset API。相关测试必须按此更新：新增 `test_p4_class19_m3_preserves_group_config`（父提交上红，因为当前实现会清成员），并清理任何依赖旧 wipe 行为的断言。

D5. **4300 方法掩码保持 {1,3,4,5,6}。** M2 是可选方法且无来源，不广告；ACTION M2 经 `_class_defines_method` 回 DAR 5，任意参数都回 5。若改为广告 {1..6}，`dcu_698_axdr_action_devmgr` 必须先接受 M2 的任意 Data 再回 DAR 5；本单不采用。

D6. **M6 清全部需量。** 保持 `dcu_698_demand_reset(-1)`，清零所有 meter slot 的全部需量通道，回 DAR 0。

D7. **4300 对象行 `attr_mask` = {2,3,4,6}。** ACL 保持 A1..A10、M1..M6（4307..4309 另加 127..129）；对象行只广告真实可读属性，A5/A7..A10 的 GET DAR 5 由 `read_axdr` 按类定义返回。对象列表字节不变。

## 风险与后续

- M5 在停电进行中清 3011 会丢掉活动事件的起点；随后恢复事件找不到活动记录，`dcu_698_event_append(recover=true)` 返回 -1 且不写终点。规格不允许伪造终点；若产品要求停电期间 M5 拒绝或保留活动记录，需要新契约（D3 的残余风险）。
- D4 已改变 M3 语义：只清统计、保留 Class 23 成员配置。AUDIT-03 正在重写 `dcu_698_group.c/h`，实现必须在其合并后 rebase，并让 `test_p4_class19_m3_preserves_group_config` 锁住「M3 不清成员配置」。
- A6 的静态列表可能与实际启用的驱动不一致（D2，例如启用 Modbus）；产品配置负责，本单不做构建期校验。
- 本单要改的 `tests/test_driver_dlt698.c` 与 `tests/test_dcu_698_p4_matrix.c` 都覆盖多条产品路径；改断言时只改 Class 19 相关块，避免误伤其它类的 DAR 合同。
