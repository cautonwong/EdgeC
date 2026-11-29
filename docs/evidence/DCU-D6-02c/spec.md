# DCU-D6-02c 五栏规格：Batch 7 新接线的线缆级向量

## 1. 业务规则（Business Rules）

- 在 `tests/test_dcu_698_wire_vectors.c` 新增真实 A-XDR 字节向量，经对象表解析路径
  `dcu_north_resolve_axdr` 断言，不另建第二套编码器：
  - `0x10100200` 无样本：`01 05` + 5 × `02 02 06 00 00 00 00 00`，长度 42；
  - `0x10100200` 15 个连续分钟 1.2345 kW（费率 0）后：条目 0 与条目 1 各 15 字节
    （`02 02 06 00 00 30 39 1C ..`），总长 56；时标 tag `0x1C`；
  - `0x200D0200` 未采样：`EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5），不得返回零数组；
  - `0x200D0200` 注入 A 相 `components[2]=2.2, fundamental=220` 后：`01 1E` + 30 个
    `10 hi lo`，第 2 次谐波值 100，长度 92。
- 期望值由规格与 A-XDR 规则推导，不从实现输出反推。
- 不改生产代码；只新增测试。

## 2. 不变量（Invariants）

- 向量用例初始化/清理对象表（`dcu_698_object_model_init` / `_reset`），用例之间无状态泄漏。
- 断言字节级相等（`assert_memory_equal`），不只看长度。
- 既有 17 条向量与本文件其余用例保持通过。

## 3. 可观测输出（Observable Outputs）

- 上述四条断言在 Release 与 ASAN 下均通过；故意改一个期望字节会失败（自测时用临时改动验证一次，不留痕）。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- `ctest -R 'test_dcu_698_wire_vectors'` 通过；ASAN 下通过。
- 不改 `ci/mutation_guards.tsv`（测试单元不加变异守卫；变异覆盖由生产单元自己的守卫承担）。

## 5. 非目标（Non-Goals）

- 不覆盖 0x1020..0x1043（由 `DCU-D5-01d` 的测试负责，避免并行单元互相依赖）。
- 不新增驱动帧级用例（由 `DCU-D6-04a` 负责）。
