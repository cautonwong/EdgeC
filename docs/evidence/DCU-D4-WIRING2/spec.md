# DCU-D4-WIRING2 五栏规格：Class 18 文件传输与 Class 25/26 通信参数接入对象模型

## 1. 业务规则
1. 将 Batch 5 已实现的 `dcu_698_file.{h,c}`（`0xF000..0xF002`）与 `dcu_698_comm.{h,c}`（`0x4500..0x4501`, `0x4510..0x4517`）接入 `cmd/dcu/dcu_698_object_model.c`、`cmd/dcu/dcu_698_axdr.c` 与 `cmd/dcu/dcu_north_adapter.c`：
   - `0xF001`：打开 A2/A3 读与 M7/M8/M9/M10 方法，接入 `dcu_698_file` 会话引擎；未注入 DFU 端口时激活/回滚仍诚实回 DAR 5。
   - `0x4500..0x4501` / `0x4510..0x4517`：接入 `dcu_698_comm` 配置读写与 A-XDR 编解码；保留 `0x4510 A5` 从 `dcu_comm_info` 读取真实物理单播 MAC 的既定行为。
2. 保持 `cmd/dcu/dcu_north_adapter.c <= 205` 行。
3. 同步更新受影响的旧测试断言，并补端到端 `dcu_north_resolve_axdr` / `dcu_north_accept_action` 用例。

## 2. 不变量
- 零动态内存；`dcu_north_adapter.c <= 205` 行；`4510 A5` MAC 行为不回归。

## 3. 可观测输出
- `0xF001` M7+M8+M10 端到端通过；`0x4500`/`0x4510` 配置 SET/GET 端到端通过且 `4510 A5` 仍返回物理单播 MAC。

## 4. 验收判据
- Clean Release build 0 warning、`ctest -R 'dcu|dlt698'` 全绿、`run_guard_selftest.py` 全绿、ASAN 绿。

## 5. 非目标
- 不修改 `modules/edge_core` 或受保护的 `foundation/include/` 头文件。
