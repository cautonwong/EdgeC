# DCU 远端改动质量审计（2026-11-30）

审计对象：`origin/main` `7b92f7ae`（PR #608 到 #613，2026-11-27 到 2026-11-29）。
基线：`8d9bc384`（2026-11-27 远端 main）。
审计树：`/tmp/audit-origin-main`（detached，干净）。
方式：只读。另建 worktree 独立构建和跑门禁；5 个只读子代理按切片读代码；未改产品代码。

## 0. 一句话结论

工程流程做得像样，门禁全绿；但新接线的 Class 18/19/23、REFACTOR-01 解码器和 slot 0 采样有产品级缺陷，标准 698.45 主站会拿到错误数据或 DAR。现有测试把非标行为锁成绿灯，所以绿灯不能当作可交付证据。

不建议把当前 `main` push 到远端。

## 1. 交接文档对齐

### 1.1 任务池与进度

- 11-27 交接的四个 P3 批次已被远端导入保留，P3 证据目录与 `218e0496` 一致。
- 远端在此之上新增 P3-10 到 P3-13，以及 D3、D4、D5、D6、FORMAL、REFACTOR 共 30 多个单元。
- 计划 §12.2 当前有 79 行“已合并 feat/dcu”，48 行“已合并”，2 行部分合并，1 行阻塞（FORMAL-07），1 行未开始。
- 交接 §5.2 工程债的关闭情况：
  - 已关：第 2 项 `bus_orchestrator_destroy`（P3-11）、第 3 项 A6 序号回绕（P3-10）、第 4 项的 3006 注释与脚本 OAD 映射（P3-13）。
  - 未关：第 1 项从站响应池 32、第 5 项 MQTT/OPCUA 真实端点、第 6 项 `uv_poll_start` 失败路径、第 7 项 Class 12 表 157/158。
  - 第 4 项的 `OAD_REACTIVE_ENERGY` 命名只登记为偏差，未修。
- 交接 §5.3 的 4000 A2 SET DAR 由 P3-12 关闭，但没有产品签字记录。
- 交接 §5.5 的 sanitizer 矩阵，远端用各单元 ASAN 记录替代，未给最终 tip 的全矩阵。

### 1.2 关键文件

- `AGENTS.md`：角色、验证强度、spec 先行、守卫清单。
- `docs/plans/2026-11-21-dcu-698-production-plan.md`：§12.2 状态、§12.3 验收、§12.5 缺口。
- `.audit/dcu-plan-night.tsv`：决策日志。远端树里没有，只有本地未跟踪副本。
- `docs/design/DCU_698_DEVIATIONS.md`：标准与产品偏差台账。
- `docs/design/DCU_698_OBJECT_MODEL.md`：对象数与 ACL。
- `docs/698_parsed.md`：标准原文，行号可引用。
- `docs/evidence/DCU-*/`：每单元证据包。
- `ci/mutation_guards.tsv`、`ci/scripts/run_guard_selftest.py`。
- `acceptance/run.sh`。

### 1.3 工作方式与纪律

- 一任务一 worktree，串行冲突域是 `driver_dlt698.c`、`dcu_698_object_model.c`、`dcu_router.c`。
- spec 先行，五栏；歧义停在 spec。
- 红先绿后，测试期望值来自 spec，不从实现反推。
- 每个修复带可执行守卫，登记 `run_guard_selftest.py`；关键不变量进 `mutation_guards.tsv`。
- 验收 3 连，安静窗口。
- 对抗评审按风险分级。
- verifier 独立复核后合并 `feat/dcu`，`main` 归 edgec-verifier，不 push。

远端大体按这个流程走，但“独立预期”多次变成“照抄 spec”，而 spec 本身照抄了实现选择。这是本批质量问题的根因。

## 2. 独立门禁结果

以下全部在 `/tmp/audit-origin-main` 实测，不是采信远端 `verify.md`。

| 门禁 | 命令 | 结果 |
| --- | --- | --- |
| Release 构建 | `cmake --build build -j4` | 1341 目标，0 失败 |
| 告警 | `check_build_warnings.py --log /tmp/audit-build.log` | 0 new |
| 目标测试 | `ctest -R 'dcu\|dlt698'` | 56/56，74.18s |
| 全量测试 | `ctest -j4 -E '^app_platform_e2e$'` | 390/390，111.25s |
| DCU 验收 | `acceptance/run.sh dcu` | 2/2 任务，northbound 35 passed，22.67s |
| 守卫自检 | `run_guard_selftest.py` | 全部通过 |
| 变异守卫（抽样 6 条） | `run_mutation_guards.py --only` | D6-02a、D5-02b、D3-07d、P3-11、P3-10、D6-01b 全部红(rc=8)/绿 |
| ASAN（新单元 12 个二进制） | `ASAN_OPTIONS=detect_leaks=1` | 114 个用例全过，无报告 |
| fanalyzer | `run_fanalyzer.py` | 5 known / 0 new |
| 形式化（DCU shard） | `check_formal.sh --strict --owner dcu` | 20 行，229s，21820 属性，绿 |
| 协议 ID 守卫 | `check_protocol_id_isolation.py --root .` | live rc=0 |
| 覆盖率 | 未跑 | 需要 COVERAGE 构建，未复现 86.8 |

补充事实：

- 本地 `main` `ef387aa1` 已合并 `origin/main`，DCU 文件与远端一致，只有两个 foundation 头文件带本地 IEMS 增量；无冲突标记。
- 本地 `main` 领先 `origin/main` 534 个提交，基本都是 IEMS；`feat/dcu` 仍在 `218e0496`。
- 远端把 11-27 的 P3 工作完整导入，证据目录无差异。

## 3. 阻断项

### P0-1 REFACTOR-01 引入解码器回归

- 文件：`foundation/src/protocol/dlt698_codec.c:805,826-829`。
- 现象：线程局部池索引非零时，合法的 64 元素以内数组被拒绝。
- 复现命令：`gdb -q -batch -x /tmp/audit-pool-gdb.txt ./build/tests/test_dlt698_axdr`
- 实测输出：
  - `pool before first call: 0`
  - `ARRAY(5) rc=0 off=7 pool=5`
  - `pool before second call: 5`
  - `ARRAY(60) rc=-1 off=2 pool=5`
- 预期：`DCU-REFACTOR-01/spec.md` §3 要求总元素数 <=64 且深度 <=8 时返回 0。
- 基线行为：`8d9bc384` 的旧代码在越界时把 `g_dlt698_pool_idx` 置 0 并返回 0。
- 影响：驱动每次 SET/ACTION 负载都调用该解码器，池索引跨调用累积。同一帧在新线程成功，在若干次解码后失败，属于历史相关的间歇拒绝。合法的大数组（发现列表、方案数组）可能被拒。
- 现有测试只覆盖“调用内 68 元素溢出”，没有覆盖“上一次调用留下非零池索引后解码 60 元素”。

### P0-2 Class 18 F001 与标准不一致

- 标准 `docs/698_parsed.md`：
  - `:4851` A3 是命令结果 enum。
  - `:8977` A4 是传输块状态字 bit-string。
  - `:8981-8989` M7 参数是 structure(3){文件信息, 传输块大小, 校验}。
  - `:9002-9007` M9 参数是 structure{块序号}，应答是 structure{块数据}。
  - `:9008-9018` M10 是软件比对 structure(5)。
- 代码：
  - `cmd/dcu/dcu_698_file.c:237-243` 把 bitmap 编到 A3。
  - `cmd/dcu/dcu_698_object_model.c:421-425` 只广告 A2|A3，A4 不可读。
  - `cmd/dcu/dcu_698_axdr.c:602-607` M7 要求 structure(4)，标准 structure(3) 会被 DAR 7。
  - `cmd/dcu/dcu_698_axdr.c:612-615` M9 取裸 long-unsigned，标准 structure{块序号} 会被 DAR 7。
  - `cmd/dcu/dcu_698_axdr.c:687-693` ACTION 调 `dcu_698_call(..., NULL)`，M9 读出的块数据被丢弃。
  - `cmd/dcu/dcu_698_object_model.c:28` M10 被改成 CRC 校验，标准软件比对不可用。
- 影响：标准主站 GET A3 拿到 bit-string 而不是 enum；GET A4 回 DAR 5；M7/M9/M10 回 DAR 7；非标帧下 M9 回 DAR 0 但没有数据。
- 测试锁定：`tests/test_dcu_698_p4_matrix.c:330-350` 断言 A4 DAR 5、M7-M9 类型不符；`tests/test_dcu_698_axdr.c:1002` 断言 M9 DAR 0。

### P0-3 Class 23 总加组方法与属性不一致

- 标准 `docs/698_parsed.md`：
  - `:5404-5413` M1 清空 NULL，M3 添加一个，M4 批量添加 array，M5 删除一个 TSA。
  - `:5297-5303` A2 配置单元是 {TSA, 总加标志 0 正/1 反, 运算符 0 加/1 减}。
  - `:5267-5270` A7 到 A10 是日有功、日无功、月有功、月无功电量。
- 代码：
  - `cmd/dcu/dcu_698_object_model.c:80-92` M3 添加、M4 删除、M5 清空。
  - `cmd/dcu/dcu_698_object_model.c:404` 方法掩码只有 3/4/5，M1 缺失。
  - `cmd/dcu/dcu_698_group.h:23-29` 用 `calc_flag` 表示参与，用 `add_sub_flag` 表示加减，标准的总加方向丢失。
  - `cmd/dcu/dcu_698_group.c:219-234` A7 到 A10 编成正向/反向有功/无功，不是日/月电量。
  - `cmd/dcu/dcu_698_group.c:130` `dcu_698_group_sample` 没有生产调用者，A3 到 A10 在成品里恒回 DAR 2。
- 影响：标准 M1 回 DAR 5，标准 M4/M5 回 DAR 7；A2 方向语义错误；A7 到 A10 物理量错误。
- 测试锁定：`tests/test_dcu_698_object_model.c:833`、`tests/test_dcu_698_p4_matrix.c:536-538`。

### P0-4 Class 19 4300 属性号互换与 M5 假成功

- 标准 `docs/698_parsed.md`：
  - `:4957-4958` A5 是子设备列表 array OI，A6 是支持规约列表 array visible-string。
  - `:4981-4983` M5 事件初始化，清空所有事件存储区。
- 代码：
  - `cmd/dcu/dcu_698_devmgr.c:111-123,133-149` 把规约列表编到 A5。
  - `cmd/dcu/dcu_698_object_model.c:437` 只广告 A2..A5，A6 不可读。
  - `cmd/dcu/dcu_698_object_model.c:104-107` `_devmgr_event_init` 空 `return 0`。
  - `cmd/dcu/dcu_698_object_model.c:432-440` M5 在方法掩码内。
- 影响：标准主站按 A5 解子设备 OI 会拿到 visible-string 数组，类型错误；A6 回 DAR 5 或 DAR 3；M5 回 DAR 0 但事件记录没有清空，属于假成功。
- 测试锁定：`tests/test_dcu_698_devmgr.c:103-121`、`tests/test_dcu_698_object_model.c:784-786`、`tests/test_dcu_698_p4_matrix.c:414-416`。

### P0-5 slot 0 采样假设会被正常操作打破

- 代码：
  - `cmd/dcu/dcu_node.c:276` 只接受 `device_id == 0` 的样本。
  - `cmd/dcu/dcu_inventory.c:36-50` `_alloc_slot` 单调递增。
  - `cmd/dcu/dcu_inventory.c:226-232` `dcu_inventory_clear` 不清 `next_slot`。
  - `cmd/dcu/dcu_698_class_acq.c:421-425` 6000 M134 调用 `dcu_inventory_clear`。
- 场景：
  1. 主站下发 6000 M134 清除档案。
  2. 重新加表，新表拿到旧 `next_slot` 之后的槽位。
  3. 没有任何表再是 slot 0。
  4. `_node_ingest_sample` 全部丢弃，需量、统计、停电检测、3011/3106 停止更新，旧值保留到进程重启。
  5. 删除 slot 0 的表同样触发。
- 规格 `docs/evidence/DCU-D3-07c/spec.md:30` 只写了“槽位 0 是终端计量点”，没有任何代码保留或重新绑定。
- 影响：远端的 D5 统计、需量和 D3 停电功能在正常档案操作后静默失效。

## 4. 主要项

### P1-1 Class 15 累加值饱和

- `cmd/dcu/dcu_698_stat.c:117-122` 的 `_scale_i32_x100` 到 `INT32_MAX` 饱和。
- `cmd/dcu/dcu_698_stat.c:54-87` 每个样本都累加，`cmd/dcu/dcu_node.c:278` 把每个轮询样本都喂进去。
- 算例：220.0 V 样本，缩放后每样本 22000，约 97611 个样本到上限。5 秒采样约 5.7 天。月周期约 518400 个样本，真实和 11.4e9，永远放不进 double-long。
- 规格 `docs/evidence/DCU-D5-05b/spec.md:19` 声称 count/sum/avg/min/max 精确。
- 测试只用 3 个样本，抓不到。

### P1-2 未采样统计编出全零时标

- `cmd/dcu/dcu_698_stat.c:124-132` 在没有样本时写 `1C` 加 7 个 0。
- 标准 `docs/698_parsed.md:2218-2220` 规定无效 date_time_s 是年 0xFFFF、其余 0xFF。
- 代码库自己在 `cmd/dcu/dcu_698_class_event.c:131-137` 已实现 `_put_invalid_stamp`。
- 影响：配置了但还没采到数据的统计项，主站会收到非法时标；规格不变量 2 说“不返回虚构统计值”。

### P1-3 REPORT 控制字节修复没有守卫

- 修复在 `foundation/src/protocol/dlt698_codec.c:537-538`，0xC3 改成 0x83，方向正确。
- `tests/test_dcu_698_wire_vectors.c:760-761` 只从 APDU 偏移 9 开始比对，跳过了控制字节。
- `tests/test_driver_dlt698.c:600-633` 只断言服务字节 0x88 和帧封口，不读控制字节。
- `ci/mutation_guards.tsv:40` 只变异服务字节宏。
- 我实测把 0x83 改回 0xC3，重建 `test_driver_dlt698` 和 `test_dcu_698_wire_vectors`，两个测试仍然全绿。
- 结论：这次修复的一半没有可执行守卫，违反 AGENTS “每修一个错误加一条守卫”。

### P1-4 设计文档与偏差台账和代码不一致

- `docs/design/DCU_698_OBJECT_MODEL.md:103-104` 写对象 136、ACL 131；实际 `dcu_698_object_count()` 测试断言 155（`tests/test_dcu_698_object_model.c:109`）。
- 同文件 `:175-183` 仍写 Class 18/19/23 是空掩码、DAR 5、绝不执行；代码已经执行 M3/M5/M6、M7 到 M10、M3 到 M5。
- `docs/design/DCU_698_DEVIATIONS.md:23-26` 同样写“无执行、回 DAR 5”。
- `cmd/dcu/dcu_698_object_model.c:414-416` 注释写“空掩码、没有处理器、绝不接收分块”，下一行 F001 就挂了 `_file_method` 和 M7 到 M10。
- AGENTS 要求行为变更同步同文件注释和设计文档状态，本批没有做到。

### P1-5 证据与流程缺口

- 43 个新证据目录里 28 个只有 `spec.md` 和 `verify.md`，没有 summary/tests.log/runtime.log/diffstat/comments。
- `docs/evidence/DCU-D5-01d/` 只有 `spec.md`，计划行仍记“已合并”。
- P3-10 到 P3-13 的证据包没有验收日志；计划行也不再记“验收 3 连”。
- 计划引用的 `.audit/dcu-plan-night.tsv` 不在远端树；本地未跟踪副本最后一条是 2026-11-27T06:07，完全没提这批单元。
- 计划头仍写“最后更新 2026-11-27”，§12.1 仍是“当前在飞 2026-11-23 夜间”。
- P3-13 的 pytest 守卫没有登记到 `run_guard_selftest.py`，CI 也不跑它。
- FORMAL-04b 的 `verify.md` 记录本机 strict 门禁 377s > 300s，仍记已合并；FORMAL-06 的 connect 成功路径和 FORMAL-05 的非空 RCSD 路径在 CBMC 里不可达，证明对这两条是空的。
- `check_protocol_id_isolation.py` 只认指定前缀的 `#define`/enum 名；我在临时树里放 `#define POINT_A 0x2001` 和裸 OAD 数组，守卫 rc=0。

## 5. 次要项

| 项 | 位置 | 说明 |
| --- | --- | --- |
| 事件序号 16 位回绕 | `cmd/dcu/dcu_router.h:163`，`dcu_698_class_event.c:73` | 65535 后回到 0，按 4 字节 DLU 编码；P3-10 计划和 verify 声称“不回绕” |
| 全停电转单相仍报恢复 | `cmd/dcu/dcu_698_outage_bridge.c:29-35` | FULL_BLACKOUT 到 SINGLE/TWO_PHASE 也发 RESTORED，规格说只在 NORMAL |
| 3011 悬空指针 | `cmd/dcu/dcu_node.c:760-784` | 销毁 node 不清对象模型 3011 实例；正常关机路径不可达，测试跨用例会留悬空 |
| 需量拒绝 2000 年前时间戳 | `cmd/dcu/dcu_698_demand.c:83` | 时间不可编码时整条 A2 回 DAR 2，且最大需量时间不更新 |
| 无功需量类型与符号 | `cmd/dcu/dcu_698_demand.c:83,122` | 0x1030/0x1040 标准是有符号 double-long，代码用无符号并拒绝负数；当前对象行是 DAR 5，潜伏 |
| init 不复位统计 | `cmd/dcu/dcu_698_object_model.c:711-713` | 头文件说 init 可重复，stat 只在 reset 清 |
| 非有限值污染 | `cmd/dcu/dcu_698_stat.c:54-87`，`dcu_698_harmonic.c:38-55` | NaN 进入统计和 `llround`/`round`，C 标准未定义 |
| 通信参数两次持久化非原子 | `cmd/dcu/dcu_698_comm.c:412-416` | 第二次保存失败时内存回滚但 store 留新 A2 |
| 统计按内部 tag 匹配 | `cmd/dcu/dcu_node.c:278`，`dcu_698_stat.c:54-60` | 标准 OAD 配 B/C 相统计匹配不上，只有内部 tag 能命中 |
| D6-02 向量映射表过期 | `docs/evidence/DCU-D6-02/vector-standard-map.tsv:19` | 仍写修复前的服务字节 0x08，测试断言 0x88 |
| 形式化预算偏紧 | `ci/scripts/check_formal.sh:10` | 300s 总预算，本机 229s 绿，作者机 377s 红；strict 门禁会随负载翻红 |

## 6. 远端做得好的地方

- 导入完整保留了 11-27 的 P3 工作，证据目录与本地一致。
- 新增 14 条变异守卫，抽样的 6 条全部真红真绿。
- 真帧向量确实抓到了 REPORT 服务字节和方向控制字节的真实缺陷，并修对了。
- 覆盖率下限按实测上调，foundation 87 到 94.4、protocol 78.5、cmd/dcu 86.8，理由写在基线文件里。
- 全量 390/390、验收 2/2、ASAN 114 用例、fanalyzer 5 known/0 new，说明内存和回归面是干净的。
- P3-10/P3-11/P3-12/P3-13 解决了交接文档里的三项工程债和 4000 A2 DAR 合同。

## 7. 建议的下一步

1. 不 push `main`，直到阻断项有结论。
2. 开三个标准一致性 blocker ticket，Class 18、Class 19、Class 23 各一个。先决定“按标准修”还是“回退成诚实 DAR 5 并撤掉广告”。
3. 给 REFACTOR-01 补回归用例，先 `ARRAY(5)` 再 `ARRAY(60)`，当前必红；再修池的所有权。
4. 处理 slot 0，或在档案清空/删除时显式保留终端计量点绑定。
5. 把设计文档、偏差台账、计划 §12.1 更新到代码事实；补 D5-01d、验收日志、决策日志。
6. 给 REPORT 控制字节加断言和变异条目；把 P3-13 守卫接进 CI。
7. 形式化 shard 拆小或提高总预算，避免 strict 门禁随负载翻红。

## 8. 我没能验证的

- 没有用真实标准主站驱动 DCU，标准不一致是按 `docs/698_parsed.md` 原文和代码路径判定的。
- 没有复现覆盖率 86.8，需要 COVERAGE 构建。
- 没有跑完整 sanitizer 矩阵，只跑了 12 个新单元 ASAN 二进制。
- 没有在本地 `main` 上重跑全量，只测了 `origin/main`；本地 main 的 DCU 文件与远端一致，差异在两个本地 IEMS 头文件。
- 形式化 strict 在我这里 229s 绿，作者机 377s 红，差异归因于主机负载，未逐行复算每条证明的预算。
