# DCU-AUDIT-01 证据包

`dlt698_decode_data` 的池下标跨调用残留，导致同一线程先解小数组再解 60 元素数组时返回 -1。

- 分支：`dcu/AUDIT-01-decode-pool`
- worktree：`/tmp/dcu-AUDIT-01`
- 基线：`2753d7e8`
- 红测试：`11900fd0`（只含 `tests/test_dlt698_axdr.c`）
- 修复：`a1f242b2`（codec、公开头注释、变异条目）
- 证据：本提交
- 状态：未合并、未 push

## 缺陷与根因

池下标是 `_Thread_local` 静态量，跨调用累积。REFACTOR-01 的防覆盖守卫把进入时的下标当成"本次调用已用容量"，于是先解 `ARRAY(5)` 后下标为 5，再解 `ARRAY(60)` 时 `5 + 60 > 64` 走回绕分支，`count(60) > call_pool_start(5)` 返回 -1。两帧都满足总元素 <=64、深度 <=8 的规格。

## 池生命周期契约

每次调用从槽 0 开始分配，池下标是调用局部状态。返回 0 的树在同线程下一次 `dlt698_decode_data` 调用之前有效；下一次调用可以覆盖任意槽，调用方要在再解码前把值拷贝出去。当前全部调用点都在同一函数内取值后返回，不跨调用持有树。旧实现在池满时同样回绕覆盖，本契约不弱于旧行为。

## 红证据

旧实现 + 新用例，`red.log`：

```
[  ERROR   ] --- -1 != 0
[   LINE   ] --- /tmp/dcu-AUDIT-01/tests/test_dlt698_axdr.c:259: error: Failure!
[  FAILED  ] test_decode_accepts_large_array_after_small_array
```

## 绿证据

修复提交上：

```
ctest --test-dir build -R 'dlt698|dcu' --output-on-failure
100% tests passed, 0 tests failed out of 56
```

`test_dlt698_axdr` 9/9。`runtime.log` 的 gdb 复现：`ARRAY(5)` 后 `ARRAY(60)` 两次返回 0，第二次 `offset=62`。

## 守卫

`ci/mutation_guards.tsv` 新增 `DCU-AUDIT-01-cross-call-pool`，把 `size_t pool_idx = 0` 变异回 `static _Thread_local size_t pool_idx`。运行 `run_mutation_guards.py --only DCU-AUDIT-01-cross-call-pool` 得到变异红 rc=8、恢复绿 rc=0。

## 保留行为

单次调用 68 元素仍返回 -1；深度 8 返回 0、深度 9 返回 -1；`ARRAY(65)` 返回 -1；标量、字符串、嵌套树用例不变。

## 残余风险

树的生命周期现在严格是"到下一次同线程解码调用"。未来若有调用方在一次解码后、再解码时仍持有旧树，必须先拷贝值。公开头文件已写明该契约。
