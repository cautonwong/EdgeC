# DCU-D-20 五栏规格：从站写入口逐点授权，默认拒绝

基线：`feat/dcu` `96848539`；分支 `dcu/D-20-slave-acl`。
任务：`docs/plans/2026-11-30-dcu-audit-task-pool.md:97-107`（D-20）。
来源：`docs/architecture/00-debt-register.md:23,68`、`docs/architecture/09-architecture-refactor-proposal.md` §2.4、
`docs/architecture/04-southbound.md:122-124`、`docs/design/slave_plane_architecture.md:57,134`。

本单只提交规格与红色测试，不改产品代码、不改受保护头文件。

## 1. 五栏

| 业务规则 | 不变量 | 可观测输出 | 验收判据 | 非目标 |
| --- | --- | --- | --- | --- |
| S1 默认拒绝：引擎在发布驱动产出的异步写消息前，必须调用产品注入的逐点授权谓词；谓词缺失（NULL）或返回非 0 一律不发布。当前 `_slave_is_write_allowed(uint32_t)` 忽略 tag 恒返回 true 是要消除的默认放行。 | 没有授权来源时没有任何异步写到达总线；拒绝按消息逐条判定，不影响同批其它消息。 | 假总线端口 publish 调用 0 次；一条 WARN 日志带被拒 tag；测试 `test_slave_write_default_deny_without_predicate`。 | 谓词 NULL 时 publish=0 且谓词调用次数=0；实现前该测试编译失败（字段不存在），实现后通过。 | 不把 NULL 解释为放行；不引入全局开关或环境变量。 |
| S2 未授权点拒绝：谓词对某 tag 返回非 0，该消息不发布。 | 被拒消息不改变总线影子值；引擎的拒绝是对总线的丢弃，不是协议拒绝；协议拒绝必须由驱动/产品在组应答前完成（本单不改该顺序）。 | 授权谓词以该 tag 被调用一次；publish 不计数；WARN `SlaveEngine: Write to Tag %u REJECTED by Slave Plane ACL`；测试 `test_slave_write_unauthorized_dropped`。 | 返回非 0 时 publish=0；同批其它消息独立处理。 | 不在引擎里伪造 DAR/异常码；不改 698 Class 20 表。 |
| S3 授权点放行：谓词返回 0，消息按原样发布一次；随后仍走现有 guard 端口 DPI 校验。 | 引擎不修改消息内容；授权判定先于 DPI；两层门都通过才发布。 | publish=1，tag 与 payload 等于驱动产出；测试 `test_slave_write_authorized_published`。 | publish=1，谓词调用一次，传入 tag 与 `pipe_msg_t.tag_id` 相同。 | 不改 guard 端口契约与 DPI 规则；不新增第二套值域检查。 |
| S4 授权来源（端口形状）：在 `edge_slave_source_ops_t` **末尾**追加 `int (*authorize_write)(void *ctx, uint32_t point_id);`；0=授权，非 0=拒绝，NULL=拒绝。由组合根经 `bus_orchestrator_set_slave_source` 注入，引擎按值保存一份。 | 追加在结构末尾，现有 designated initializer 全部零初始化；未设置成员为 NULL；已有字段偏移不变（源兼容）。 | 实现前编译错误 `no member named 'authorize_write'`；实现后新测试编译并运行。 | 头文件变更登记 `contracts/schema/core_readonly_whitelist.txt`（第 166 行已有该文件条目），条目注释写明 D-20 与架构签核。 | 不改 `accept` / `accept_axdr` / `accept_action` 签名；不新增结构体、全局端口或配置文件。 |
| S5 边界：谓词只在 `slave_engine` 的 `handle_rx` 异步消息发布路径调用。`req_slave_exchange`（所有生产驱动：698/Modbus/IEC101/IEC104/645/DLMS）不经过该路径，继续由协议驱动 ACL（698 Class 20）与产品 accept 端口在应答前判定。698 Class 20 表不改。 | 生产 request-native 从站写路径的 DAR/异常码与授权语义不变；引擎谓词不是也不能替代应答前授权。 | 现有 `test_driver_dlt698`、`test_modbus_write_guard`、`test_protocol_loopback` 结果不变；新测试只覆盖 legacy 引擎路径。 | 聚焦 ctest 回归集合全绿；`grep -rn "\.handle_rx" adapters/` 无生产命中。 | 不在本单为 DCU 实现谓词（DCU 698 北向是 request-native，引擎谓词收不到它的写）；不新增 tag→OAD 映射；不重构 resp_out 与 async 的先后顺序。 |

## 2. 权威边界：三选一

### 事实（本树核验）

1. `_slave_is_write_allowed` 只在 `_slave_io_cb` 的 async 循环里调用一次
   （`modules/edge_io/src/engines/slave_engine.c:81`）；该循环只在驱动实现 legacy
   `handle_rx` 时才有消息。
2. `session_manager_handle_rx` 优先走 `req_slave_exchange` 并在该分支直接返回
   （`modules/edge_session/src/session_manager.c:161-169`），生产驱动全部走这条。
   `grep -rn "\.handle_rx" adapters/ modules/ cmd/` 无生产命中；只有
   `tests/test_dx_scaffolding.c` 的测试驱动实现它。
3. 698 驱动在调用 accept 之前用 Class 20 ACL 拒绝 SET/ACTION
   （`adapters/io_drivers/src/driver_dlt698.c:530,854`）；ACL 不可用时
   `_acl_check` 返回 false（`:443`），即默认拒绝。产品 accept 对只读对象返回
   `EDGE_SLAVE_SRC_DENIED`（`cmd/dcu/dcu_698_axdr.c:1136-1149`）。
4. Modbus/645/IEC104 在 accept 失败时如实回异常/异常码/COT
   （`adapters/io_drivers/src/modbus_rtu_driver.c:281-287`、`driver_dlt645.c:347-350`、
   `driver_iec104.c:521-527`）。
5. 引擎先 `write_async(resp)` 再处理 async 写消息
   （`slave_engine.c:77-84`）。因此引擎层授权只能"应答后丢弃"，不能把拒绝编码进应答。
6. 生产 698 从站写路径不产生 `pipe_msg_t`，引擎谓词不会收到 698 的 OAD/OMD。

### 选项评估

- **Option A（推荐）**：产品经 `edge_slave_source_ops_t` 注入逐点谓词，NULL 默认拒绝。
  与"消费者定接口"一致：引擎不知道点位模型，产品知道；复用既有从站端口注入链，
  不新建认证模型，不改 698 Class 20 表。追加字段在结构末尾，零初始化即 NULL，
  天然 fail closed。代价：受保护头文件变更，需要架构签核；且按事实 5/6，
  它只是 legacy 引擎路径的兜底，不替代协议驱动 ACL 与产品 accept 的应答前授权。
- **Option B（未采用）**：删除 `_slave_is_write_allowed`，文档声明引擎只做传输。
  它诚实地承认事实 5（引擎无法在应答前拒绝），也没有 API 变更；但任务卡的
  验收要求"从站写入口默认拒绝 + 负例"，B 无法在引擎侧给出该行为，且未来任何
  legacy 从站驱动仍没有任何兜底。若评审认为"应答后丢弃"不可接受、宁可把授权
  全部留在驱动/产品，则改选 B，本规格 S1-S4 作废，授权测试改为
  `_acl_check`/accept 路径（现有测试已覆盖拒绝，需补 ACL 不可用默认拒绝负例）。
- **Option C（未采用）**：引擎内置点位白名单。它会复制 698 ACL、需要新的配置来源和
  tag→点位映射，正是任务卡禁止的"新建认证模型"，同时继承事实 5 的应答后问题。

### 决策

选 **Option A**，按 S1-S5 执行。前提是评审接受：引擎谓词是 legacy 路径的
**兜底与审计**，主授权仍在协议驱动 ACL 与产品 accept（事实 3/4）。
若评审否决该前提，回退 Option B。

## 3. API 形状（精确）

```c
/* foundation/include/edge_slave_plane.h，追加在 edge_slave_source_ops_t 末尾（report 之后） */
/**
 * @brief 逐点写授权（从站写入口，默认拒绝）。
 *
 * 引擎把驱动产出的异步写消息发布到总线前调用；返回 0 才发布。
 * 回调为 NULL 表示产品没有提供授权来源，一律拒绝。
 * point_id 是驱动写进 pipe_msg_t.tag_id 的协议原生点位标识。
 */
int (*authorize_write)(void *ctx, uint32_t point_id);
```

引擎侧（实现单）：

```c
/* slave_priv_t 增加按值拷贝的端口与 ctx，_slave_set_source 时保存 */
if (!priv->src.authorize_write ||
    priv->src.authorize_write(priv->src_ctx, async_msgs[i].tag_id) != 0) {
    LOG_WARN(LOG_CAT_CORE, "SlaveEngine: Write to Tag %u REJECTED by Slave Plane ACL",
             async_msgs[i].tag_id);
    continue;
}
```

命名备选：`is_write_allowed` 返回 bool。推荐 `authorize_write` + 0 成功，与其他
端口（`accept`、`enumerate`、`validate_telemetry`）的返回约定一致。

## 4. 条目 → 红色测试映射

| 条目 | 测试文件::测试名 | 关键断言 |
| --- | --- | --- |
| S2 | `tests/test_slave_write_acl.c::test_slave_write_unauthorized_dropped` | 谓词返回 -1：调用 1 次、tag=7、publish=0 |
| S3 | `tests/test_slave_write_acl.c::test_slave_write_authorized_published` | 谓词返回 0：调用 1 次、tag=7、publish=1、发布 tag=7 |
| S1 | `tests/test_slave_write_acl.c::test_slave_write_default_deny_without_predicate` | 谓词为 NULL：谓词调用 0 次、publish=0 |

测试用 legacy 假驱动（只实现 `.handle_rx`）+ 假总线端口，经真实
`bus_orchestrator_setup_slave` / `set_slave_source` / socketpair IO 触发，不 mock 引擎。
红证据：`docs/evidence/DCU-D-20/red.log`（编译错误 `has no member named
'authorize_write'`）。

## 5. 独立预期

- 默认拒绝来自 S4 的契约（NULL=拒绝），不是从实现输出反推。
- 已授权用例的期望 tag=7 来自测试驱动写入的 `pipe_msg_t.tag_id`（`foundation/include/pipe_msg.h:44`）。
- 拒绝时总线 publish=0 来自 S1/S2；引擎不改写消息来自 S3。

## 6. 未决分叉

1. **受保护头文件签核**：`foundation/include/edge_slave_plane.h` 已在
   `contracts/schema/core_readonly_whitelist.txt:166` 有白名单条目（D1-21/AUDIT-02）。
   本单按任务要求不改该头；实现单需在条目注释追加 D-20 理由并携带架构签核。
2. **DCU 谓词实现**：DCU 698 北向是 request-native，D-20 不需要它实现谓词；
   若未来给 legacy 698 驱动接谓词，需要 tag→OAD/OMD 映射，本树不存在。
3. **应答后丢弃**：事实 5 是既有 legacy 路径语义。若要引擎拒绝也进协议应答，
   需要驱动在组应答前拿到授权结果，属另一项接口变更，不在 D-20。
4. **Option A/B 最终取舍**：若评审不接受"兜底而非主授权"的定位，选 B，
   本规格的端口变更为零，测试改到 `_acl_check`/accept 层。
