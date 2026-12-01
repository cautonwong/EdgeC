# DCU-D-20 证据包

从站写路径的恒真 ACL hook 已删除；逐点写鉴权留在 698 Class 20 ACL 和产品 accept 口，两者都在响应前。

- 分支：`dcu/D-20-slave-acl`
- worktree：`/tmp/dcu-D20-acl`
- 基线：`96848539`，已 merge 最新 `feat/dcu` `97f20f8e` 到 `0911d6b1`
- 提交：spec 与首轮红 `72ad351e`、Option B 修复与守卫 `ef912b11`、证据与测试泄漏修复 `96f85dbb`、diffstat `626e943d`
- 状态：未合并、未 push

## 决策：Option B

`_slave_is_write_allowed` 只挂在 legacy `handle_rx` 路径，生产驱动全部走 `req_slave_exchange`；它在 `write_async(resp)` 之后才跑，只能事后丢消息，不能阻止主站看到成功。因此引擎只做传输，逐点授权留在 698 Class 20 ACL（`driver_dlt698.c:443,530,854`，ACL 不可用即拒绝）和产品 accept 口（`dcu_698_axdr.c:1136-1149`），两者都在响应前。

不选 Option A：给死路径加 `authorize_write` 谓词会改受保护的 `edge_slave_plane.h`，且没有生产使用方，属于新建认证模型。

## 修复

- 删除 `modules/edge_io/src/engines/slave_engine.c` 的 `_slave_is_write_allowed` 和调用；异步循环直接进 DPI 守卫和 `bus.publish`。
- 更新 `docs/design/slave_plane_architecture.md` §2.4/§4：引擎只做传输，鉴权在响应前。
- 新增源码守卫 `ci/scripts/check_slave_engine_no_write_acl.py`，扫描写鉴权标识和 `static bool fn(uint32_t)` 形状；live rc=0，坏夹具 rc=1（`SLAVE_ENGINE_WRITE_ACL`），已登记 `run_guard_selftest.py` 矩阵和 live 列表。
- 新增 `tests/test_driver_dlt698.c::test_slave_set_acl_unavailable_is_denied`：ACL 不可用时 SET 4000 A2 回 DAR 3，accept 调用 0 次。
- 无受保护头文件变更，无 698 Class 20 表变更。

## 红证据

`red.log`：删除前守卫在 live 树报 `slave_engine.c:38` 和 `:81` 的 `_slave_is_write_allowed`；坏夹具同样报 `SLAVE_ENGINE_WRITE_ACL`。删除后 live 和好夹具过，坏夹具仍红。

## 绿证据

- build 1494/1494，0 first-party warning。
- focused 4/4；新 ACL 缺省拒绝测试 1/1。
- 全量 `ctest -j4 -E '^app_platform_e2e$'` 442/442，72.60s。
- acceptance 2/2：dcu_acceptance 3 passed，dcu_northbound 35 passed。
- ASAN `test_driver_dlt698` 35/35，`detect_leaks=1`，无报告；顺带修了该测试里一个复用的 `out` 未 `net_buf_unref` 的测试泄漏。
- `run_guard_selftest.py` 全过；静态门禁 build warnings、SRP、doc references、protocol ID isolation、guard path independence、build freshness 全 rc=0。

## 残余

- legacy `handle_rx` 驱动失去引擎兜底；生产没有这类驱动，未来新增必须在响应前授权。
- 引擎仍在处理异步消息前发送 `resp_out`，本次不改，已记录。
- `docs/architecture/00-debt-register.md`、`04-southbound.md:122-124`、`05-northbound.md:100` 仍描述旧 hook，按协调留给 edgec/auditor 更新。
- 没有 mutation 条目；源码守卫是本单的可执行守卫。
- ASAN 只覆盖 `test_driver_dlt698`。
