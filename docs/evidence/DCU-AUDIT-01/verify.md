# DCU-AUDIT-01 独立验证

- 分支：`dcu/AUDIT-01-decode-pool`
- 红测试：`11900fd0`；修复：`a1f242b2`；证据：`cbcb10ab`
- 合并树：`feat/dcu` `9127375d`

## 1. 独立预期推导

依据 `docs/evidence/DCU-AUDIT-01/spec.md` §1 与 `DCU-REFACTOR-01/spec.md` §3。

- `ARRAY(5)` of NULL：深度 1，总元素 5，`5 <= 64` 且 `1 <= 8`，返回 0。
- 同一线程随后 `ARRAY(60)` of NULL：深度 1，总元素 60，`60 <= 64` 且 `1 <= 8`，应返回 0。
- 旧实现把上一次调用留下的池下标 5 当作本次已用容量，`5 + 60 > 64` 后 `60 > 5` 返回 -1。这违反"同一输入的返回码不依赖此前调用"的规格。
- 单次调用 `ARRAY(2){ARRAY(33), ARRAY(33)}` 共 68 个元素，`68 > 64`，返回 -1。
- 深度 9 返回 -1；深度 8 返回 0。

## 2. 观测

| 命令 | 原始结果 |
| --- | --- |
| 旧实现 + 新用例（红） | `-1 != 0`，`test_decode_accepts_large_array_after_small_array` FAILED |
| gdb 基线两调用 | `ARRAY(5) rc=0 pool=5`，`ARRAY(60) rc=-1` |
| gdb 修复后两调用 | `ARRAY(5) rc=0 off=7`，`ARRAY(60) rc=0 off=62` |
| `ctest -R 'dcu\|dlt698'`（单元 worktree） | 56/56 passed，47.70s |
| `run_mutation_guards.py --only DCU-AUDIT-01-cross-call-pool` | 变异红 rc=8，恢复绿 rc=0 |
| `ctest -j4 -E '^app_platform_e2e$'`（合并树） | 440/440 passed，94.49s |
| 验收 3 连 | 2/2 任务通过 |
| ASAN `test_dlt698_axdr`，`detect_leaks=1` | 9/9 passed |
| `check_build_warnings.py` | 0 new |

## 3. 结论

**VERIFIED**。缺陷在旧实现上可复现，修复后返回码与规格一致，池容量、结构体布局、深度上限和单次 68 元素拒绝均保持不变。

## 4. 残余风险

- 池生命周期现在是"返回的树到下一次同线程解码调用前有效"，公开头文件已写明。当前全部调用点都在同一函数内取值后返回。
- `dlt698_codec.c` 中 `dlt698_free_data` 上方的"释放递归分配的 A-XDR 数据资源"是 REFACTOR-01 遗留的过时注释，本单未改；建议后续清理。
