# DCU-AUDIT-01 五栏规格：`dlt698_decode_data` 跨调用池状态回归

## 1. 业务规则

1. `dlt698_decode_data(buf, len, offset, res)` 解码一个 A-XDR 值。ARRAY/STRUCTURE 的元素从线程局部 `g_dlt698_item_pool[64]` 取得。每次调用从池槽 0 开始分配，池下标是调用局部状态，不跨调用保留；同线程此前调用留下的池占用不得缩小本次调用的 64 槽预算，也不得改变本次调用的接受/拒绝判断。
2. 单次调用内容器元素总数 `<= 64` 且嵌套深度 `<= 8` 时返回 0；元素总数 `> 64` 返回 -1；深度 `> 8` 返回 -1；截断返回 -1；不支持的 tag 返回 -2。（沿用 `docs/evidence/DCU-REFACTOR-01/spec.md` §3；本单只修正跨调用历史依赖。）
3. **池生命周期契约（本单拍板）**：返回 0 的树在同线程下一次 `dlt698_decode_data` 调用之前有效。下一次调用可以从槽 0 起覆盖任意槽，包括上一棵树仍在引用的槽。调用方若要在再解码后继续使用旧值，必须在再解码前把值拷贝出去。依据：池是线程局部静态存储，槽位没有归属标记；当前全部调用点（`cmd/dcu/dcu_698_axdr.c`、`cmd/dcu/dcu_698_param.c`、`cmd/dcu/dcu_698_freeze_cfg.c`）都在同一函数内取值后返回，不跨调用持有树。旧实现（`8d9bc384`）在池满时同样回绕覆盖，该契约不弱于旧行为。
4. 同一 `(buf, len, *offset)` 的解码结果（返回码与取值）只由输入决定，不依赖同线程此前的调用。池内指针地址可因分配位置不同而不同，取值必须相同。

## 2. 不变量

1. 零动态内存：函数不使用 `malloc`/`free`；`g_dlt698_item_pool[64]` 仍是 `_Thread_local`，容量不变。
2. 池写有界：任一时刻写入下标与数量不超出 `[0, 64)`；单次调用分配总数不超过 64。
3. 单次调用内不同容器的元素区间不重叠：下标从 0 单调递增，越界即拒绝，无回绕。
4. `dlt698_data_t` 布局、公开返回码、深度上限 `DLT698_DECODE_MAX_DEPTH = 8` 不变。
5. 跨调用独立：前一次调用的成败及其分配量不改变后一次合法报文的返回码。

## 3. 可观测输出

1. 同线程先解码 `ARRAY(5)` of NULL、再解码 `ARRAY(60)` of NULL：两次都返回 0；第二次 `offset` 前进 62，`res.tag = ARRAY`、`res.val.container.count = 60`、`items != NULL`，60 个元素 tag 均为 NULL。
2. 单次调用内 68 个元素（`ARRAY(2){ARRAY(33), ARRAY(33)}`）返回 -1（沿用 `test_decode_rejects_pool_overflow_mid_decode`）。
3. 嵌套深度 8 返回 0，深度 9 返回 -1（沿用 `test_decode_nested_within_max_depth` / `test_decode_rejects_excessive_depth`）。
4. `ARRAY(65)` 返回 -1（沿用 `test_decode_rejects_truncated_tags`）。
5. 现有标量、字符串、嵌套树用例的取值不变。

## 4. 验收判据

1. 新增 `test_decode_accepts_large_array_after_small_array`：在修复前提交上红（第二次调用返回 -1），在修复提交上绿；原始红输出保存在 `docs/evidence/DCU-AUDIT-01/red.log`。
2. `ctest --test-dir build -R 'dcu|dlt698' --output-on-failure` 全绿，`test_dlt698_axdr` 9/9；原始输出保存在 `tests.log`。
3. 变异守卫 `DCU-AUDIT-01-cross-call-pool`：把调用局部池下标改回线程局部持久变量后，上述测试必须变红；恢复后必须变绿（`run_mutation_guards.py --only DCU-AUDIT-01-cross-call-pool`）。
4. Clean Release 构建无新增第一方编译告警。

## 5. 非目标

- 不扩大 64 项池，不改 `dlt698_data_t` 布局，不引入动态内存。
- 不改任何调用方的取值逻辑，不新增公开 API。
- 不重构 REFACTOR-01 的显式栈或深度检查。
- 不恢复 REFACTOR-01 之前“回绕覆盖父层在用元素仍返回 0”的行为；单次调用超过 64 个元素仍必须返回 -1。
- 不写 CBMC harness（REFACTOR-01 / FORMAL-07 范围）。
