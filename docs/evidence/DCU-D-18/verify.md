# DCU-D-18 验证记录

分支：`dcu/D-18-control`。本轮先合并 `main` `6a11309b`（merge `229930ad`，自动合并无冲突，
03/04/00 的 D-18 语义保持不变），再处理 PLAT-18 新增的
`ci/scripts/check_doc_ref_content.py` 门禁。只改 `docs/architecture/*.md` 与
`ci/baseline/doc_ref_content.tsv`，不改产品代码。

## 引用审查（PLAT-18 内容门禁）

初始 `python3 ci/scripts/check_doc_ref_content.py --root .` 报 36 项。逐项对照代码后，
按"重新指向 / 仅刷新 baseline / 删除陈旧条目"三类处理。

### 1. 重新指向新行

引用目标因 D-18 实现或 main 合入而移动，文档改为当前真实行。

| 文档 | 旧引用 | 新引用 | 依据 |
| --- | --- | --- | --- |
| `docs/architecture/03-data-plane.md:26` | `cmd/dcu/dcu_node.c:353` | `cmd/dcu/dcu_node.c:362` | `.map_fn_v2 = dcu_tag_map_fn` 注入行移动 |
| `docs/architecture/03-data-plane.md:70` | `cmd/dcu/dcu_node.c:305-311` | `cmd/dcu/dcu_node.c:313-318` | `_node_record_telemetry` 函数整体下移 |
| `docs/architecture/04-southbound.md:23` | `adapters/io_drivers/src/driver_dlt645.c:357` | `adapters/io_drivers/src/driver_dlt645.c:437` | 驱动结构体移动；baseline 哈希 `43537bc4…` 前后相同，内容未变 |
| `docs/architecture/06-product-domains.md:46` | `cmd/dcu/dcu_node.c:476`、`:495` | `cmd/dcu/dcu_node.c:505`、`:505` | `dcu_node_set_relay` / `dcu_node_find_relay` |
| `docs/architecture/06-product-domains.md:52` | `cmd/dcu/dcu_node.c:694-760` | `cmd/dcu/dcu_node.c:698-750` | `dcu_node_execute_control` 改为语义描述 + 异步回调后函数变短 |
| `docs/architecture/08-quality-and-gates.md:70` | `tests/CMakeLists.txt:2062` | `tests/CMakeLists.txt:2079` | `test_ci_architecture_guards` 注册行随 main 与 D-18 测试插入后移 |

### 2. 仅刷新 baseline

引用仍指向正确内容，只是行内容因上下文变化而哈希不同，文档不改。

| 文档 | 引用 | 依据 |
| --- | --- | --- |
| `docs/architecture/00-debt-register.md:100` | `ci/scripts/run_guard_selftest.py:966-997` | 两行仍是夹具登记（`expect_bad`、`arg_flag`）；PLAT-18 在前后插入夹具导致行号与内容移动，语义不变 |
| `docs/architecture/04-southbound.md:80` | `modules/edge_api/src/edge_api.c:149` | 该行现在是 `int edge_api_control(...)`，正是 §6 要引用的控制入口；baseline 还停留在旧 `raw_io` 行内容，刷新为当前内容 |

### 3. 删除的陈旧 baseline 条目

旧行已不存在或文档不再引用，`--update-baseline` 自动移除，共 22 条：

- `adapters/io_drivers/src/driver_dlt645.c:357`（改指 437）
- `cmd/dcu/dcu_node.c:305`、`:311`（改指 308、313）
- `cmd/dcu/dcu_node.c:325`、`:350`、`:470`（`dcu_node_create_in` 改指 327-491）
- `cmd/dcu/dcu_node.c:353`（改指 357）
- `cmd/dcu/dcu_node.c:476`（改指 499）
- `cmd/dcu/dcu_node.c:505`、`:510`（轮询定时器改指 513、514）
- `cmd/dcu/dcu_node.c:694`、`:696`、`:726`、`:744`、`:749`、`:760`（旧控制路径引用，改为 698-750）
- `cmd/dcu/dcu_north_adapter.c:58`（旧控制路径第 1 步已删除）
- `modules/edge_io/src/requests/req_driver_legacy.c:47`（改指 48；baseline 哈希 `15da2c7f…` 相同）
- `modules/edge_io/src/requests/req_raw_io.c:16`、`:29`、`:37`（`raw_io` 已退出控制路径）
- `tests/CMakeLists.txt:2062`（改指 2079）

另外 3 条为原地刷新：`run_guard_selftest.py:966`、`:997`、`edge_api.c:149`。

### 新增引用

D-18 控制路径与 `dcu_node_create_in` 的新引用共 18 条，已逐条对照代码后登记：
`dcu_node.c:189/195/308/313/327/357/491/499/513/514/698/750`、
`dcu_698_object_model.c:920`、`dcu_698_class_control.c:10`、
`req_driver_legacy.c:48`、`driver_dlt645.c:310/437`、`tests/CMakeLists.txt:2079`。

## 门禁结果

```
$ python3 ci/scripts/check_doc_ref_content.py --root .
✅ [DOC_REF_CONTENT] 467 reference(s) match the baseline content
rc=0

$ python3 ci/scripts/check_doc_references.py --root .
rc=0

$ python3 ci/scripts/run_guard_selftest.py
...
🎉 All architecture guards, refutation tests, and live codebase checks PASSED successfully!
rc=0
```

`run_guard_selftest.py` 原始输出见 `docs/evidence/DCU-D-18/guard_selftest.log`
（345 个 `[PASS]`，无 `[FAIL]`）。

范围核对：`git diff --stat` 只含 `ci/baseline/doc_ref_content.tsv` 与
`docs/architecture/03-data-plane.md`、`04-southbound.md`、`06-product-domains.md`、
`08-quality-and-gates.md`，无产品代码变更。

D-18 的构建、ctest、acceptance、ASAN 与 mutation 证据仍见
`docs/evidence/DCU-D-18/spec.md` 第 9 节。
