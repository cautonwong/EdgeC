# DCU-AUDIT-01 `/no-comments` 审计记录

- 范围：`2753d7e8..a1f242b2` 的 C 源码、公开头与测试 diff。
- 结论：新增 3 条注释全部保留；删除 0；`HOLD` 0。

## 保留（3）

| 文件 | 注释 | 理由 |
| --- | --- | --- |
| `foundation/src/protocol/dlt698_codec.c` | `/* 解码结果的容器指向本线程池；返回的树仅在下一次 dlt698_decode_data 调用前有效。 */` | 线程局部池的生命周期是调用方可见契约，类型与分配代码看不出来；这是 AUDIT-01 拍板的核心结论。 |
| `foundation/include/dlt698_codec.h` | `@brief` 改为“迭代”；新增生命周期一行 | 同时修正 REFACTOR-01 遗留的“递归”误述；接口契约应在消费者读到的头文件里。 |
| `tests/test_dlt698_axdr.c` | `/* DCU-AUDIT-01: 上一次调用的池占用不得缩小本次调用的 64 槽预算。 */` | 用例名只说明输入/输出；注释给出缺陷编号与被守护的不变量，符合仓库证据风格。 |

## 删除（0）

`call_pool_start` / `pool_wrapped` 随缺陷守卫代码一并删除，未带走任何注释。

## 既有未动（登记，不清理）

- `foundation/src/protocol/dlt698_codec.c` 中 `/** @brief 释放递归分配的 A-XDR 数据资源 */` 是 REFACTOR-01 后错位到 `#define DLT698_DECODE_MAX_DEPTH` 上方的遗留注释，与本单无关；按“只改必须改的”原则保留，建议后续独立清理。

## `HOLD`

无。
