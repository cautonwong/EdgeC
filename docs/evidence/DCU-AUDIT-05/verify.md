# DCU-AUDIT-05 独立验证

- 分支：`dcu/AUDIT-05-slot0`
- 红测试：`3ce3f37b`、`2d80679a`；修复：`e4c01539`、`85c3ad8a`；证据：`c46899d6`
- 合并树：`feat/dcu` `9127375d`

## 1. 独立预期推导

依据 `docs/evidence/DCU-AUDIT-05/spec.md`。

- 初始档案有表 `10000001`，slot 0，绑定 `terminal_slot=0`。
- 6000 M134 清空：`count=0`，`next_slot` 保留，`terminal_slot` 解绑。
- 重新加表：`_alloc_slot` 返回旧 `next_slot`（大于 0），新表绑定为 `terminal_slot`；`device_id` 等于新 slot 的样本应进入统计、需量、停电检测。
- 旧实现用 `device_id == 0` 判断，清空后没有表是 slot 0，样本全被丢弃，统计/需量/3011 冻结。
- 两只表，删除 slot 0 的表：绑定改到仍存活的最小 slot 1；slot 1 的样本进入引擎；新增 slot 2 的样本被隔离。
- 对 memset 容器装载空库：`terminal_slot` 必须是 `UINT32_MAX`，不能是 0；装载后无条件按实际档案重算绑定。

## 2. 观测

| 命令 | 原始结果 |
| --- | --- |
| 旧实现 + 清空/删除用例（红） | `2 != 17`、`0 != 15`，两个用例 FAILED |
| 旧实现 + 装载重绑用例（红） | `0 != 4294967295`，`test_inventory_load_rebinds_terminal` FAILED |
| `ctest -R 'dcu\|dlt698'`（单元 worktree） | 56/56 passed |
| `run_mutation_guards.py --only DCU-AUDIT-05-terminal-slot-bind` | 变异红 rc=8，恢复绿 rc=0 |
| `ctest -j4 -E '^app_platform_e2e$'`（合并树） | 440/440 passed，94.49s |
| 验收 3 连 | 2/2 任务通过 |
| ASAN `test_dcu_node_pipeline` | 7/7 passed |
| ASAN `test_dcu_inventory` | 5/5 passed |
| `check_build_warnings.py` | 0 new |

## 3. 结论

**VERIFIED**。终端计量点绑定在档案清空、绑定表删除、装载空库和陈旧绑定四种情况下都按规格收敛；非终端表样本保持隔离。

## 4. 残余风险

- 档案清空/删除不复位统计、需量、SOE 与 3011 历史；绑定变化后新来源继续累加到同一逻辑点。若产品要求换绑即清零，需要新契约。
- slot 用尽回收后，"最小 slot"是最早存活表的近似，沿用既有 slot 回收规则。
- 绑定表删除后由仍存活的最小 slot 表接任，换绑本身不重置累积量。
