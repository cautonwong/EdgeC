# DCU-AUDIT-04 自验：Class 19 设备管理 4300/4307..4309 标准一致性

- 分支：`dcu/AUDIT-04-class19`
- worktree：`/tmp/dcu-AUDIT-04`
- 基线：`b6ccf8ea`（spec `2f5c0de0` 合入最新 `feat/dcu` `22c73f66`，含 AUDIT-03）
- 红测试：`0761e22f`；修复：`83bf9651`；证据：本提交
- 状态：focused、`dcu|dlt698` 56/56、全量 441/441、ASAN/UBSAN、acceptance、变异守卫与加速门禁自验完成；coverage/formal/fanalyzer 未在本机跑

## 1. 独立预期推导

依据 `docs/698_parsed.md` 7.3.19 表178/179/180（`:4911-4984`）、`OI∷=long-unsigned`（`:2186`），不读实现：

- A5 子设备列表 = `array OI`（元素 long-unsigned，标签 0x12）。产品没有子设备来源，按 D1 回 DAR 5，不返回空数组。
- A6 支持规约列表 = `array visible-string`，来源 `dcu_devmgr_info_t.protocols`；默认两项 `"DL/T698.45"`、`"DL/T645-2007"`，A-XDR 为 `01 02 0A 0A 44 4C 2F 54 36 39 38 2E 34 35 0A 0C 44 4C 2F 54 36 34 35 2D 32 30 30 37`（28 字节）。
- A2 设备描述符、A3 版本信息、A4 生产日期有来源；A1 逻辑名与 A7..A10 没有设备级来源，回 DAR 5。
- M1 复位（NULL）、M2 执行（Data）、M4 恢复出厂（array OAD）没有来源，回 DAR 5；M3 NULL 清统计并保留 Class 23 A2 成员配置；M5 NULL 清 3000/3005/3011 的记录、条数与最近发生/结束时间，保留关联对象表、门限、上报标识与有效标识，零绑定事件存储回 DAR 5；M6 NULL 清全部 slot/通道的需量。
- 4307..4309 没有子设备管理来源，所有类定义属性/方法只回 DAR 5；ACL 保持 A1..A10、M1..M6（4307..4309 另加 127..129）。

## 2. 观测

| 命令 | 原始结果 |
| --- | --- |
| 红提交 focused（`red.log`） | 5 个测试二进制失败：`test_dcu_698_devmgr`（A6 编码/边界）、`test_dcu_698_object_model`（mask/M5）、`test_dcu_698_axdr`（A5/A6/M5）、`test_driver_dlt698`（A5/A6/M5）、`test_dcu_698_p4_matrix`（A5/A6/M5/M3，5 例） |
| 修复后 focused（`focused.log`） | 5/5 passed，5.16s |
| `ctest -R 'dcu\|dlt698'` | 56/56 passed，32.30s |
| `ctest -j4 -E '^app_platform_e2e$'`（`tests.log`） | 441/441 passed，97.35s |
| 变异 `DCU-AUDIT-04-m5-event-clear`（`mutation.log`） | mutated rc=8（红），restored rc=0（绿） |
| 变异 `DCU-AUDIT-04-a5-a6-swap` | mutated rc=8（红），restored rc=0（绿） |
| 变异 `DCU-AUDIT-04-m3-preserves-group-config` | mutated rc=8（红），restored rc=0（绿） |
| ASAN+UBSAN 5 目标（`asan.log`，`detect_leaks=1`、`halt_on_error=1`） | 5/5 passed，无 sanitizer 报告 |
| `acceptance/run.sh dcu`（`acceptance.log`） | 2/2 验收任务退出码 0；`dcu-northbound` 35 passed |
| `check_build_warnings.py`（clean Release，1774 行日志） | 0 新告警 |
| `check_build_freshness.py` | build 与源码树一致 |
| `check_single_responsibility.py` | rc=0；`cmd/dcu/dcu_698_axdr.c` 1355 行（<1500） |
| `check_doc_references.py` | rc=0；同时修正 `docs/architecture/05-northbound.md` 的过期行号 |
| `check_no_dynamic_memory.py` / `check_stack_usage.py` / `check_public_structs.py` | rc=0 |
| `check_component_boundary.py` / `check_plane_isolation.py` / `check_protocol_id_isolation.py` | rc=0 |
| `check_guard_path_independence.py` / `check_dcu_698_catalog.py` / `check_test_registration.py` | rc=0 |
| `run_guard_selftest.py`（`guard_selftest.log`） | 全部通过 |

acceptance 说明：平台 `test-platform` 的 `.venv` 未安装，首次运行因 `ModuleNotFoundError: pytest` 失败；用临时 venv `/tmp/tp-venv`（pytest 9.2.0、pyyaml）重跑，平台 HEAD 与 `acceptance/testplatform.sha` 的 `faad172` 一致，2/2 通过。该失败是运行环境缺依赖，不是产品缺陷。

## 3. 契约评审（D1..D7）

- D1：A5 回 DAR 5，不返回空数组；`attr_mask` 不置 A5。
- D2：A6 用现有 `dcu_devmgr_info_t.protocols` 静态来源，不新增构建特性枚举；静态列表漂移登记为残余风险。
- D3：M5 只清 3000/3005/3011 数据字段；3009/300C/3013/300B 无存储；零绑定回 DAR 5；内部 `dcu_soe_event_engine_t` 是内部引擎，不是 698 事件存储，本单不清。
- D4：M3 只调 `dcu_698_stat_reset()`，不调 `dcu_698_group_init()`；Class 23 A2 成员配置与滑差状态保留；`test_p4_class19_m3_preserves_group_config` 与 `DCU-AUDIT-04-m3-preserves-group-config` 锁住该行为。
- D5：4300 方法掩码保持 {1,3,4,5,6}；M2 不广告，经类定义回 DAR 5。
- D6：M6 用 `dcu_698_demand_reset(-1)` 清全部 slot/通道。
- D7：4300 `attr_mask` = {2,3,4,6}；ACL 与对象列表字节不变。

## 4. 结论

**VERIFIED（加速门禁集）**。红先测试在修复前红、修复后绿；A5/A6 编号与类型、A1/A7..A10 DAR 5、M1..M6 的 DAR 合同、M5 三处事件存储清零与配置保留、M3 保留 Class 23 成员配置均由 wire 级测试和源级测试覆盖；三条新变异守卫对真实缺陷红/绿敏感；ASAN/UBSAN、全量与验收通过。

coverage、formal 与 fanalyzer 按 operator 的加速门禁口径未在本机跑，交给 main CI。

## 5. 残余风险

- M5 在停电进行中清 3011 会丢掉活动事件起点；随后恢复事件找不到活动记录，`dcu_698_event_append(recover=true)` 返回 -1 且不写终点。规格不允许伪造终点；若产品要求停电期间 M5 拒绝或保留活动记录，需要新契约。
- A6 的静态列表可能与实际启用的驱动不一致（例如启用 Modbus）；由产品配置 `dcu_698_devmgr_set_info` 负责，本单不做构建期校验。
- 内部 `dcu_soe_event_engine_t` 保存 3011/3106 记录但不在 M5 清除范围；若未来把它定义为 698 事件存储，需要新增 clear API 并经组合根接入，否则 M5 必须回 DAR 5。
- M3 只清统计、保留 Class 23 成员配置与滑差状态；产品若要求 M3 清组样本，需要新增样本 reset API（不在本单）。
- acceptance 依赖平台外部 venv；本次用临时 venv 完成，CI 使用平台自带环境。
