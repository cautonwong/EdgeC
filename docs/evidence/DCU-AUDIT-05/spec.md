# DCU-AUDIT-05 五栏规格：终端计量点跨档案清空与删除的绑定

## 0. 决策（先行）：终端计量点 = 当前档案中仍存活的最小 slot 的表，逻辑点号固定为 0

现状：`_node_ingest_sample` 用 `device_id == 0` 同时表示两件事——"第一只加入的表"
和"终端计量点"。两者只在全新档案上重合。`dcu_inventory_clear` 保留 `next_slot`，
`_alloc_slot` 单调递增，所以 6000 M134 后重新加表再也没有 slot 0；6000 M131 删掉
slot 0 的表同样。统计、需量、停上电与 3011/3106 从此不再更新。

候选方案与取舍：

| 方案 | 结论 | 理由 |
| --- | --- | --- |
| 保留 slot 0（表从 1 开始编号） | 不采用 | 产品没有独立于档案的终端计量采样端口；没有任何生产者能喂逻辑槽 0，四个引擎会永久饿死，除非同时新增采样端口，超出本单范围。 |
| 清空/删除时重置 `next_slot` 或回收 slot 0 | 不采用 | slot 是影子表的设备身份。复用 slot 会让另一只表继承旧表的残留影子值，这正是 `_alloc_slot` 采用单调递增的原因（`dcu_inventory.c` `_alloc_slot` 注释）。 |
| 独立终端表身份（配置 TSA/专用存储） | 不采用 | 代码没有该配置、存储或采样来源；引入它需要新的对象行/配置面，而审计只要求正常档案操作后终端点继续可用。 |
| 逻辑点号 0 + 稳定绑定槽位 | **采用** | 北向契约不变（需量仍读逻辑槽 0，3011 发生源仍 NULL，统计仍按 tag 聚合）；绑定跟随档案：档案清空后第一只重新加入的表接任，绑定的表被删除后由仍存活的最早表接任；`next_slot` 与 `_alloc_slot` 不变。 |

决策：`dcu_inventory_t` 新增 `terminal_slot`（`UINT32_MAX` 表示未绑定）。

- 空档案（init / clear / 无表）：未绑定。
- `dcu_inventory_add_unit`：未绑定时绑定新表的 slot；已绑定时不改（正常新增不移动终端点）。
- `dcu_inventory_load_from_db`：装载后按实际档案无条件重算绑定（memset 容器的残留 0 与陈旧值都不保留）；空库解绑，非空库绑定仍存活的最小 slot（正常启动即第一只装载的表）。
- `dcu_inventory_remove` / `remove_seq`：删除的表不是绑定表时绑定不变；是绑定表时改绑到仍存活的最小 slot；没有存活表时置未绑定。
- `update_basic` / `update_extended` / `restore_unit`：slot 与绑定都不变。
- 最小 slot 在正常运行时就是最早加入且仍存活的表；只有 `_alloc_slot` 在 4096 个号用尽后回收空洞时，才退化为"最小 slot 近似最早"，该边界沿用既有 slot 回收规则。
- 逻辑点号保持 0：`_node_ingest_sample` 放行 `device_id == terminal_slot` 的样本，然后仍按原契约写 `dcu_698_stat_ingest(tag_id, …)`、`dcu_698_demand_ingest(0, …)`、停上电桥接与 `dcu_698_event_append(&evt_3011, 0, …)`。

## 1. 业务规则（Business Rules）

- 终端计量点是唯一逻辑点，点号 0；同一时刻只有一个数据来源表，即 `terminal_slot` 指向的表。
- `_node_ingest_sample` 的输入判断：样本 `device_id` 等于 `dcu_node_get_inventory(node)->terminal_slot` 才进入统计/需量/停上电副作用；否则原样丢弃，不落库以外的副作用。
- 6000 M134（清空档案）：
  - 内存档案清空、`terminal_slot` 置未绑定；`next_slot` 不重置，旧 slot 不回收。
  - 清空后第一只经 6000 M127/M128 重新加入的表获得新的（更大的）slot，并被绑定为终端计量点；它的样本恢复驱动统计、需量、停电检测与 3011/3106。
- 6000 M131/M132/M133（删除表）：
  - 删除的表不是终端表：绑定不变，样本路由不变。
  - 删除的是终端表：绑定改到仍存活的最小 slot；剩余表的样本立即恢复驱动四个引擎，不等待进程重启。
  - 删除后档案为空：未绑定；重新加表后第一只加入的表接任。
- 进程重启：`dcu_inventory_load_from_db` 按地址顺序重新分配 slot；装载后的最小 slot 表被绑定为终端计量点，与旧行为（slot 0 = 第一只装载的表）一致。
- 归档清空/删除**不清**统计、需量、SOE 与 3011 历史：这些是终端计量点的累积量，不是某只档案表的数据；新来源样本继续累加/刷新同一逻辑点。
- 非终端表的样本不进入四个引擎，即使它当前是新加入的表；保持 D3-07c 的"多表不混成一份统计/停电状态"不变量。

## 2. 不变量（Invariants）

- `terminal_slot == UINT32_MAX` 或 `dcu_inventory_by_slot(inv, terminal_slot) != NULL` 恒成立。
- 档案非空时 `terminal_slot` 必须已绑定；档案为空时未绑定。
- `dcu_inventory_load_from_db` 返回后，绑定与档案实际内容一致：空库必为未绑定，非空库必为仍存活的最小 slot；不保留 memset 残留值或调用前的陈旧值。
- `next_slot` 只增不减（slot 用尽回收阶段除外）；`dcu_inventory_clear` 不修改 `next_slot`；普通新增的 slot 严格递增。
- 非终端 `device_id` 的样本不改变 `dcu_698_stat` 条目计数、`dcu_698_demand` 逻辑槽 0、停上电检测状态与 SOE 记录。
- 零动态内存分配；`MAX_METERS` 不变；不新增全局变量或持久化字段；档案与绑定仍只由 uv 事件循环线程读写。
- 北向契约不变：`0x10100200` 读逻辑槽 0；`3011` A2 仍编 `array<structure{序号,发生时间,结束时间,发生源 NULL,上报状态 array(0)}>`。

## 3. 可观测输出（Observable Outputs）

- 6000 M134 后经 6000 M127 重新加表，用生产 sink 路径（`record_telemetry`，`device_id` 为新表 slot）喂功率样本：`dcu_698_stat_get_entries(0x2110)` 的 `count` 递增；
  用 `dcu_node_feed_meter_reading` 喂 15 个连续分钟样本：`dcu_698_demand_get(0, 0x1010, 0, …)` 返回非零最大需量与第 15 个样本的民用时标；
  喂三相电压 0.0：`dcu_node_get_soe_engine(node)->total_events_logged` 增加 2（3011 + 3106 TRIGGERED）。
- 删除终端表（6000 M131）后，用剩余最早表的 slot 喂样本，上述三项同样恢复更新；再新增一只更高 slot 的表并喂样本，统计计数、需量最大值与 SOE 计数不变。
- 清空后重新加表的 slot 大于被清空表的 slot（如原 slot 0 后新表为 slot 1），证明 `next_slot` 未被重置。
- 档案非空时 `terminal_slot` 等于某只表的 `slot_id`，且等于仍存活表的最小 slot。

## 4. 验收判据（Acceptance Criteria）

- 新增 `tests/test_dcu_node_pipeline.c` 用例：
  - `test_terminal_point_survives_archive_clear`：真实 6000 M134 → 6000 M127 → 生产 sink + feed 路径，断言统计、需量、SOE 与 3011 记录恢复更新；断言新 slot 大于旧 slot。
  - `test_terminal_point_moves_when_bound_meter_deleted`：两只表，6000 M131 删除 slot 0 的表，剩余表样本恢复驱动三引擎；再新增表，其样本被隔离。
  - 两用例在旧实现上红（`red.log`），修复后绿。
- `ctest --test-dir build -R 'dcu|dlt698' --output-on-failure` 全绿。
- `ci/mutation_guards.tsv` 新增 `DCU-AUDIT-05-terminal-slot-bind`，`run_mutation_guards.py --only …` 先红后绿。
- 既有 `tests/test_dcu_inventory.c`（含 `test_slot_id_survives_remove`）与 runtime health slot 用例保持绿。
- 守卫：`check_no_dynamic_memory.py`、`check_build_warnings.py`、`run_guard_selftest.py` 绿。

## 5. 非目标（Non-Goals）

- 不实现按表（多槽位）的 698 北向寻址；需量与 3011 仍只暴露逻辑点 0。
- 不在档案清空/删除时复位统计、需量、SOE 或 3011 历史（终端点历史随终端点保留）。
- 不改 `MAX_METERS`，不新增动态内存，不新增持久化字段，不回收/复用 slot。
- 不改变 `main.c` 启动时档案必须非空的既有要求。
- 不接入独立的终端计量采样端口或主站主动上报。
