# DCU-D-20 五栏规格：从站写入口逐点授权，默认拒绝

基线：`feat/dcu` `96848539`；分支 `dcu/D-20-slave-acl`。
任务：`docs/plans/2026-11-30-dcu-audit-task-pool.md:97-107`（D-20）。
来源：`docs/architecture/00-debt-register.md:23,68`、`docs/architecture/09-architecture-refactor-proposal.md` §2.4、
`docs/architecture/04-southbound.md:122-124`、`docs/design/slave_plane_architecture.md` §2.4/§4。
决策：2026-11-30 coordinator 拍板 **Option B**。前提证据与"引擎鉴权在应答之后"的
分析保留在本规格第 8 节，不随规格改写而丢失。

## 1. 五栏

| 业务规则 | 不变量 | 可观测输出 | 验收判据 | 非目标 |
| --- | --- | --- | --- | --- |
| S1 引擎只做传输：删除 `slave_engine.c` 的 `_slave_is_write_allowed` 及其调用；引擎对驱动产出的每条 async 写消息直接交给总线，不做逐点写鉴权。 | `slave_engine.c` 不存在写授权判定；async 循环只保留 DPI guard、`bus.publish` 与引用归还。 | `python3 ci/scripts/check_slave_engine_no_write_acl.py --root .` 退出 0；`grep -n "write_allowed\|authorize_write" modules/edge_io/src/engines/slave_engine.c` 无命中。 | 实现后全仓守卫与 `run_guard_selftest.py` 的 live 检查通过；现有 `test_protocol_loopback` / `test_bus_orchestrator` / `test_dx_scaffolding` 行为不变。 | 不新增引擎级谓词、白名单或配置；不改 `edge_slave_source_ops_t`（受保护头文件零变更）。 |
| S2 生产 698 写路径保持 fail-closed：SET/ACTION 在调用 accept 前经 Class 20 ACL；ACL 不可用时 `_acl_check` 返回 false（DAR 3）；产品 accept 对只读对象返回 `EDGE_SLAVE_SRC_DENIED`。 | 授权判定在组应答之前；拒绝以 DAR 3 回主站，不是"应答成功后丢弃"。 | `driver_dlt698.c:530,854` 的 ACL 分支；`_acl_check` 在 `:443` 对 ACL 缺失返回 false；`dcu_698_axdr.c:1136-1149` 的 DENIED。 | `tests/test_driver_dlt698.c` 的只读拒绝、ACL 缺失拒绝、可写放行用例全绿；698 Class 20 表零改动。 | 不改 ACL 表、DAR 映射、产品 accept 语义；不在引擎里伪造协议拒绝。 |
| S3 ACL 不可用的默认拒绝负例：产品没有对象列表端口时，SET 到可写参数点 0x4000 A2 必须回 DAR 3，且不得到达产品 accept。 | 用可写点反证拒绝来自 ACL 缺失，不是属性只读；accept 调用次数为 0。 | 新增 `test_driver_dlt698.c::test_slave_set_acl_unavailable_is_denied`：`SET-RES` 的 DAR=3，`g_acl_absent_accept_calls == 0`。 | 该用例实现后通过；它锁定的是既有 fail-closed 行为，不是本单的变更点。 | 不新增 ACL 解析分支；不改对象列表端口契约。 |
| S4 结构守卫：新增 `ci/scripts/check_slave_engine_no_write_acl.py`，禁止 `slave_engine.c` 再出现写授权标识符（`*write_allowed*`、`authorize_write`、`*can_write*`、`write_acl` 等）或 `static bool fn(uint32_t)` 形状的逐 tag 布尔判定。 | 守卫扫相对路径 `modules/edge_io/src/engines/slave_engine.c`；文件缺失也报错，避免移动后静默变绿。 | 守卫在 live 树的红输出（本单删除前采集）与 bad fixture 的红输出存 `docs/evidence/DCU-D-20/red.log`；good fixture 退出 0。 | `run_guard_selftest.py` 的 TEST_MATRIX 与 live 列表均登记该守卫；`expect_bad: SLAVE_ENGINE_WRITE_ACL`；正反 fixture 各一份。 | 不新增第二个引擎文件扫描；不把守卫做成注释匹配（先 `strip_comments`）。 |
| S5 边界与回归：legacy `handle_rx` 驱动若将来重新启用，必须在组应答前自行授权（协议 ACL 或产品 accept）；生产 request-native 驱动（698/Modbus/IEC101/IEC104/645/DLMS）路径不变。 | 引擎无权可鉴，因此不承诺为 legacy 写做兜底；`grep -rn "\.handle_rx" adapters/ modules/ cmd/` 仍无生产命中。 | 设计文档 `docs/design/slave_plane_architecture.md` §2.4/§4 改为"引擎传输、驱动/产品授权"；无 `_slave_is_write_allowed` 残留引用。 | `check_doc_references.py` 通过；聚焦 ctest 回归集合通过（构建由下一轮/全量电池执行）。 | 不删除 legacy `handle_rx` 驱动接口本身；不重构 resp_out 与 async 的先后顺序。 |

## 2. 权威边界：为什么是 Option B

事实（本树核验，详见第 8 节）：

1. `_slave_is_write_allowed` 只在 `_slave_io_cb` 的 async 循环里调用
   （`slave_engine.c:81`），该循环只在 legacy `handle_rx` 驱动下产生消息。
2. 生产驱动全部实现 `req_slave_exchange`，`session_manager_handle_rx` 在该分支直接返回
   （`session_manager.c:161-169`）；`grep "\.handle_rx"` 在 `adapters/ modules/ cmd/` 无生产命中。
3. 698 驱动在 accept 前用 Class 20 ACL 拒绝 SET/ACTION（`driver_dlt698.c:530,854`），
   ACL 不可用时 `_acl_check` 返回 false（`:443`）。产品 accept 对只读对象返回 DENIED
   （`dcu_698_axdr.c:1136-1149`）。Modbus/645/IEC104 在 accept 失败时回异常/COT
   （`modbus_rtu_driver.c:281-287`、`driver_dlt645.c:347-350`、`driver_iec104.c:521-527`）。
4. 引擎先 `write_async(resp)` 再处理 async 写（`slave_engine.c:73-84`）。引擎层判定发生在
   应答之后，无法给出协议拒绝；把它补成默认拒绝只会造成"主站收到成功、写入被丢"。

结论：引擎没有点位模型，也不在能拒绝的时序位置。给引擎加谓词（Option A）会为一条
无生产驱动的路径扩展受保护头文件，并把"授权"放回错误的位置；引擎内置白名单（Option C）
重复 698 ACL 且需要新配置来源。B 删除伪门，把授权留在唯一能在应答前说"不"的两处：
协议驱动 ACL 与产品 accept 端口。代价是 legacy 驱动失去引擎兜底，由 S5 的文档契约承担。

## 3. 实现变更（本轮按 coordinator 决定执行）

1. `modules/edge_io/src/engines/slave_engine.c`：删除 `_slave_is_write_allowed` 与
   async 循环里的调用；保留 DPI guard、`bus.publish` 与 `net_buf_unref`。加一行边界注释。
2. `docs/design/slave_plane_architecture.md`：§2.4 写数据流与 §4 第 2 条改为
   "引擎只做传输，逐点授权在驱动 ACL/产品 accept，拒绝必须在组应答前"。
3. 不改 `foundation/include/edge_slave_plane.h`，不改 698 Class 20 表。

## 4. 红色证据与测试映射

| 条目 | 产物 | 红/绿 |
| --- | --- | --- |
| S4 | `docs/evidence/DCU-D-20/red.log` | 红：守卫在删除前的 live 树报 2 处 `_slave_is_write_allowed`（`:38`, `:81`），bad fixture 同样报红。 |
| S4 | `ci/scripts/check_slave_engine_no_write_acl.py` + `tests/guards/fixtures/{good,bad}_slave_engine_no_write_acl/` | 绿：删除后 live 与 good fixture 退出 0；bad fixture 由 `run_guard_selftest.py` 断言必红。 |
| S3 | `tests/test_driver_dlt698.c::test_slave_set_acl_unavailable_is_denied` | 契约绿：既有 `_acl_check` 已 fail-closed；本用例补上缺失的负例，不作为本单红证据。 |
| S2 | 既有 `test_slave_set_read_only_is_denied`、`test_slave_set_4000_a2_dar_contract`、`test_modbus_write_guard` | 回归绿：生产授权语义不变。 |

红证据命令（已执行，输出见 red.log）：

```
python3 ci/scripts/check_slave_engine_no_write_acl.py --root .
python3 ci/scripts/check_slave_engine_no_write_acl.py --root tests/guards/fixtures/bad_slave_engine_no_write_acl
```

## 5. 验收判据（实现后）

1. 守卫 live 检查退出 0；`run_guard_selftest.py` 中该守卫 good fixture 退出 0、bad fixture
   退出非 0 且输出含 `SLAVE_ENGINE_WRITE_ACL`。
2. `ctest -R 'test_driver_dlt698|test_protocol_loopback|test_bus_orchestrator|test_dx_scaffolding'`
   全绿（构建留给全量电池，本轮不跑）。
3. `check_doc_references.py --root .` 通过；`grep -rn "_slave_is_write_allowed"` 在仓库无命中。
4. `git diff --stat` 不含 `foundation/include/edge_slave_plane.h`、`cmd/dcu/dcu_698_appconn.c`。

## 6. 非目标

- 不新增授权模型、引擎谓词、点位白名单或全局开关。
- 不改 698 Class 20 ACL 表、DAR 映射、产品 accept 语义。
- 不删除 legacy `handle_rx` 驱动接口；不重构引擎应答与 async 处理的先后顺序。
- 不在本单为任何产品新增写授权实现；生产路径已由驱动 ACL 与 accept 端口覆盖。

## 7. 未决分叉

1. **legacy 驱动兜底**：B 之后，将来若注册 legacy `handle_rx` 从站驱动，授权完全由该驱动
   负责；引擎不再有兜底。当前无生产驱动使用该接口（S5 证据）。
2. **mutations**：本单用源码守卫而非 `ci/mutation_guards.tsv` 变异条目。若评审要求行为级
   变异，可把 `_acl_check` 的 SET 分支改成恒 true 并要求 `test_slave_set_read_only_is_denied`
   变红。
3. **债务状态**：`00-debt-register.md` 的 D-20 状态与 `04-southbound.md` 的状态行由
   verifier 验收时更新，本单只改设计文档与证据。

## 8. 独立发现（前提证据与应答时序）

### 8.1 引擎写 ACL 不在生产路径上

- `_slave_is_write_allowed` 唯一调用点是 `_slave_io_cb` 的 async 循环
  （`slave_engine.c:81`）。只有实现 legacy `handle_rx` 的驱动才会产生 `async_msgs`。
- `session_manager_handle_rx` 优先走 `req_slave_exchange` 并在该分支直接返回
  （`session_manager.c:161-169`）。生产驱动全部实现 `req_slave_exchange`：DLT698、
  Modbus RTU/TCP、IEC101、IEC104、DLT645、DLMS、CIA402、CCSDS。
- `grep -rn "\.handle_rx" adapters/ modules/ cmd/` 无生产命中；只有
  `tests/test_dx_scaffolding.c` 的测试驱动实现它，且该测试不经从站引擎。
- 结论：引擎 hook 是 legacy 架构残留，生产写入不会经过它。

### 8.2 引擎鉴权发生在应答之后

删除前 `_slave_io_cb` 的顺序：

1. `session_manager_handle_rx(...)` 由驱动组好 `resp_out`；
2. `if (resp->b.len > 0) write_async(resp)`，成功/拒绝应答已发给主站；
3. 才遍历 `async_msgs` 做 ACL 判定与 `bus.publish`。

因此引擎层的"拒绝"只能是应答成功后的静默丢弃，无法把拒绝编码进协议应答。
要让拒绝可见，判定必须在第 1 步之前完成。生产路径正是这样：698 在
`driver_dlt698.c:530,854` 用 Class 20 ACL 先拒，ACL 不可用时 `_acl_check`
在 `:443` 返回 false；产品 accept 对只读对象返回 `EDGE_SLAVE_SRC_DENIED`
（`cmd/dcu/dcu_698_axdr.c:1136-1149`）。Modbus/645/IEC104 在 accept 失败时
分别回异常帧/异常码/COT（`modbus_rtu_driver.c:281-287`、`driver_dlt645.c:347-350`、
`driver_iec104.c:521-527`）。

这条时序是选择 Option B 的决定性证据：引擎不缺一个默认值，它缺的是在应答前
做判定的位置。Option A（注入谓词）与 Option C（引擎白名单）都改不了这一点。

### 8.3 Option A 分析（未采用）

Option A 在 `edge_slave_source_ops_t` 末尾追加
`int (*authorize_write)(void *ctx, uint32_t point_id)`，0=允许、非 0=拒绝、NULL=拒绝。
优点：消费者定义端口、零初始化 fail closed、不改 698 ACL 表。未采用的原因：

1. 只覆盖 legacy `handle_rx`，该路径无生产驱动（8.1）；
2. 判定在应答之后（8.2），默认拒绝会变成"成功应答 + 丢弃"；
3. 需要修改受保护的 `foundation/include/edge_slave_plane.h`；
4. DCU 698 北向是 request-native，谓词收不到它的 OAD/OMD，需要不存在的 tag→OAD 映射。

