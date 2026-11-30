# DCU-AUDIT-02 独立验证

- 分支：`dcu/AUDIT-02-class18`
- 基线：`9127375d`，已 merge 最新 `feat/dcu`（main `818ac482`）到 `acba4cb4`
- 红测试：`072ff1d3`；修复：`43ef0cdb`；证据：`1a2ead4f`
- 状态：全量验证完成

## 1. 独立预期推导

依据 `docs/698_parsed.md` 表 176/177 与 `docs/evidence/DCU-AUDIT-02/spec.md`。

- A3 命令结果：标准 enum，成功值 100 = `0x64`，A-XDR 编码 `16 64`。F001 全部块写完后 `cmd_result=100`，A3 应返回 `16 64`，不是位图。
- A4 传输块状态字：标准 bit-string，bitN=1 表示第 N 块成功。两块都写成功时内部 LSB 位图 `0x03`，线上 MSB-first 翻转后为 `0xC0`，位数为 2，编码 `04 02 C0`。
- M9 读文件：参数 `structure(1){块序号}`，应答 `structure(1){块数据 octet-string}`。读第 0 块且块长 44 时，ACTION Data 应为 `02 01 09 2C` 加 44 字节块数据，总长 48。
- M7 启动传输：标准 `structure(3)`，文件信息为 `structure(6){源文件, 目标文件, 文件大小, 文件属性 bit-string(3), 文件版本, 文件类别}`，后接传输块大小 long-unsigned 和校验 `structure(2)`。按此顺序解析才接受标准帧。
- M10 软件比对：标准 `structure(5)`；产品无 ESAM/软件镜像来源，合法帧应回 DAR 5，形状错回 DAR 7。

## 2. 观测

| 命令 | 原始结果 |
| --- | --- |
| 旧实现 + 标准帧用例（红） | p4 matrix 编译红（缺 `action_result`）；`test_dcu_698_file` `-20 != -21`、`3 != 2`；`test_dcu_698_axdr` `-21 != 0`、`-22 != 0`；object mask `0c != 1c`；driver `0 != 1` |
| focused 9 测试（合并分支复跑） | 9/9 passed，5.29s |
| `run_mutation_guards.py --only DCU-AUDIT-02-f001-a3-enum` | 变异红 rc=8，恢复绿 rc=0 |
| ASAN 6 目标，`detect_leaks=1` | 6/6 passed |
| Release clean build | 833 目标，0 error、0 warning |
| 静态门禁 | build warning、protocol ID isolation、plane isolation、stack、doc references、component boundary、alloc null、zero dynamic memory、resource discipline、public structs、caller-allocated storage 全 rc=0 |
| 全量 `ctest -j4 -E '^app_platform_e2e$'`（合并树） | 441/441 passed，70.76s |
| acceptance 3 连 | dcu_acceptance clean 3/3，dcu_northbound clean 35/35，退出码 0 |
| 全量 mutation | 43/43 guards sensitive，无失败 |
| formal strict DCU | 20 行，152s，21820 属性，绿 |

## 3. 契约评审

- `action_result` 只加一个可选函数指针，`accept_action` 签名和 106 个调用点不变。
- 驱动只在 `accept_action` 返回 0 后调用一次；取不出数据按失败 DAR 回，不伪装成功。
- `edge_slave_plane.h` 已在 `core_readonly_whitelist.txt`，AUDIT-02 登记注释已加；架构签字随合入申请。
- 两次调用耦合已写入端口注释：结果只在紧随 `accept_action` 的调用内有效。

## 4. 结论

**VERIFIED**。标准 A3/A4、M7/M8/M9/M10 的 focused 正反例、驱动线级、ASAN、全量 441/441、acceptance 3 连、全量 mutation 43/43 和 formal strict 都通过。

## 5. 残余风险

- F001 内存会话是进程单例，沿用既有行为。
- 文件名保留 63 字节产品上限。
- M4 校验、持久文件存储、DFU 激活/回滚、ESAM/软件镜像仍是非目标，回 DAR 5。
- `action_result` 的时序耦合需要后续调用方遵守。
