# 双生态契约：点表单一源与 foundation 纯字节 codec 同源（Stage 3B）

EdgeC（Linux 生态）与 modular-001（非 Linux 固件生态）共享两样东西，
其余各自演进：**点表契约**（同一份点定义生成双端表 + 验收向量）与
**纯字节 codec 源码**（同一份 C 源双端编译）。本文件是同源抽取清单
与验证方法的记录；可运行示例在 examples/dual-ecosystem-contract/
（生成器在 `tools/point_table/gen_point_table.py`，一键验证为该示例
目录下的 run_checks.sh）。modular-001 仓库本阶段不改动，只证明
产物可被其风格包含。

## 1. 点表单一源

单一源为 YAML：点名、类型、单位、量程、倍率、读写属性、协议映射
（Modbus 寄存器/数量/字序、DL/T 698 OAD、DL/T 645 DI、IEC 104 IOA）。
同一源生成三样产物，生成物带源文件 sha256：

| 产物 | 消费方 | 形态 |
|---|---|---|
| edgec_points.json | EdgeC | JSON 点表 |
| point_table_fw.h | modular-001 | static const 表、零 malloc、仅 stdint/stdbool/stddef |
| acceptance_vectors.json | 双端验收 | 每点 min/mid/max 接受、越界两侧拒绝向量 |

生成器校验（任一失败即拒绝生成）：点名重复、类型非法、量程
lo≥hi 或超出类型位宽、倍率非正、未知键/未知协议、Modbus 数量与
类型位宽不一致、Modbus 寄存器区间重叠、698 OAD / 645 DI 非 4 字节
十六进制或重复、104 IOA 越界或重复。`--check` 模式重生成并与
已入库产物逐字节比对，防手改与过期。示例的一致性脚本独立解析
源与三样产物，断言点数、顺序、类型、单位、量程、倍率、读写与
全部协议地址对齐。

固件表用量程/倍率的 double 字段：const 表只读不运算，小 MCU 上
不引入浮点运算代码；若目标连 double 常量池都敏感，后续可加
定点（毫单位 int32）生成模式，契约字段不变。

## 2. foundation 纯字节 codec 盘点

盘点对象为 `foundation/src/protocol/` 全部编解码源及
`foundation/src/edge_tlv.c`、`foundation/src/simd_cdd_codec.c`、
`foundation/src/iec_cp56time.c` 与对应公开头。结论先行：
**.c 文件大多已是纯字节逻辑，真正的 OS 依赖拖在头文件上。**

两个共性阻塞项（依赖审计证据，2026-12-28 基线 f0bf4a91 实测）：

- `foundation/include/net_buf.h` 包含 pthread.h 与 endian.h；
  13 个 codec 公开头中有 12 个包含它（仅 simd_cdd、edge_tlv、
  iec_cp56time、cia402 例外）。即 .c 再纯，包含其头就拖入
  pthread 声明面。`foundation/src/net_buf.c` 本身用 calloc、
  pthread 互斥/条件变量与 clock_gettime，明确不可共享。
- `foundation/src/protocol/protocol_log.h` 把诊断宏展开为
  fprintf(stderr, ...)：dlms_codec、dlms_cosem、dlms_gbt、
  dlms_hdlc、iec_asdu 五个 .c 包含它。固件侧无 stderr，
  抽取时须换成消费者端口式日志钩子或编译期关闭。

零 malloc 证据：上述全部 codec .c 无 malloc/calloc/realloc/free
调用（grep 实测，dlt698 仅注释提及）；分配都在调用方缓冲
（net_buf）里完成——这正是可共享的前提，也是抽取时要保留的
「调用方分配」纪律。

### 2.1 分档清单

| 档 | 组件 | 现状证据 | 抽取前置 |
|---|---|---|---|
| T0 现在可共享 | CRC16 两函数（`foundation/include/edge_common_types.h` 内 edge_crc16_modbus / edge_crc16_ccitt） | 仅 stddef/stdint，static inline，无全局无日志 | 已抽取，见 §3 |
| T0 | `foundation/src/edge_tlv.c`（41 行） | .c 仅 string.h，头仅 stdint/stddef | 无，直接同源 |
| T0 | `foundation/src/simd_cdd_codec.c`（180 行，含 CRC32 表） | .c 仅 string.h，头无 net_buf | 无；CRC32 表为 const，可共享 |
| T0 | cia402 头（79 行） | 仅 stdint/stdbool 的枚举/位定义 | 无（纯定义） |
| T1 小改后共享 | can_codec、ydt1363_codec、iec101_link、ipc_binary_flow_codec | .c 仅 string.h（ydt1363 连 string.h 都不用），但头包含 net_buf.h | 缓冲参数改调用方 span（指针+长度），或提供 net_buf 兼容垫片头 |
| T1 | `foundation/src/protocol/dlt645_codec.c`（142 行，含 CS 校验、BCD 转换） | .c 用 math.h 的 pow 做小数位缩放；头含 net_buf.h | pow 换整数查表；span 化 |
| T1 | dlms_hdlc（198 行，HDLC 帧/FCS）、dlms_codec（126 行，A-XDR 基础编解码） | 含 protocol_log.h；dlms_codec 另含 assert.h；头含 net_buf.h | 日志钩子端口化；assert 改返回值；span 化 |
| T2 需专项 | modbus_codec（530 行，含 CRC16 表与 RTU/TCP 帧） | 3 处 fprintf(stderr) 直写；float.h/math.h；头含 net_buf.h | 日志端口化；浮点转换确认固件 FPU/软浮点预算；span 化 |
| T2 | `foundation/src/protocol/dlt698_codec.c`（1138 行，698 帧/FCS/A-XDR） | 包含 stdio.h/stdlib.h（无实际调用，属冗余包含）；头含 net_buf.h 且引用 23 处 | 删冗余包含；span 化；体积最大，最后抽 |
| T2 | dlms_cosem（306 行）+ dlms_gbt（44 行）+ dlms_security（176 行） | 含 protocol_log.h/stdio.h；security 依赖 hal_crypto 消费者端口 | 日志端口化；hal_crypto 端口契约本身可共享（消费者定义端口正是双生态纪律），实现不共享 |
| T2 | iec104_apci（333 行）+ iec_asdu（291 行）+ iec_cp56time（43 行） | .c 直调 clock_gettime(CLOCK_MONOTONIC/REALTIME)；apci 头已包含时钟端口头但 .c 未走端口 | 时钟改走消费者端口注入；span 化 |
| T2 | sparkplug_b 头（88 行，含 varint 编码） | varint 直接写 net_buf_simple，头含 net_buf.h | varint 改 span 写入后可升 T0 |
| 不共享 | net_buf 实现、edge_log、thread/allocator 端口实现、hal_crypto 注册表实现、GSL 数学后端 | pthread/calloc/第三方库 | 只共享端口契约形状，不共享实现 |

注：foundation 内无独立 varint 组件，唯一的 varint 在
sparkplug_b 头内且与 net_buf 耦合（上表 T2）。

### 2.2 抽取纪律

- 共享单位是「纯字节函数 + 调用方缓冲」，不共享产品词汇：
  状态码、事件 ID、PHY 参数等 EdgeC 语义不进共享头
  （CRC16 抽取即按此切分，见 §3）。
- 协议 ID（698 OAD、645 DI、Modbus 寄存器、104 IOA）只出现在
  点表契约与组合根，不进共享 codec——与现有协议 ID 隔离守卫
  同向。
- 每抽一个组件，同步带走其已知答案向量（规格值，非实现反推），
  双端跑同一组向量。

## 3. 首个共享组件闭环：CRC16

选 CRC16 为首个最小共享组件：Modbus CRC 与 DLMS/HDLC FCS
（CRC-CCITT X.25）双生态都要用、零依赖、且有独立规格校验值。

- 抽取物：examples/dual-ecosystem-contract/shared_codec/edge_crc16.h，
  两函数与 `foundation/include/edge_common_types.h` 原文逐字一致，
  仅去掉状态码/事件等产品词汇。
- host 测试：同目录 test_edge_crc16.c，期望值取 CRC 目录规格
  校验值（输入 "123456789"：Modbus 0x4B37、X.25 0x906E）与
  Modbus RTU 请求帧线缆 CRC（01 03 00 00 00 0A → 0xCDC5），
  非实现反推。
- 防漂移：crc_probe_foundation.c 经 foundation 原头计算同一组
  值，run_checks.sh 逐行 diff 两端输出；任一端改动未同步即红。
- 固件包含证明：fw_include_probe.c 以 modular-001 风格
  （调用方缓冲、状态返回、无 IO）同时包含共享头与生成的固件
  点表头，-std=c11 -Wall -Wextra -Werror -pedantic 编译通过，
  nm -u 为空（零 malloc、零 OS/IO 未定义符号；host 默认栈保护
  注入的运行时符号以 -fno-stack-protector 对齐裸机工具链后
  排除），且三份固件侧源文件无 stdio/stdlib/pthread/unistd
  包含（脚本 grep 断言）。

## 4. 双端编译验证方法（每抽一个组件照此四道门）

1. **已知答案门**：host 编译运行规格向量测试，期望值来自
   协议规格/CRC 目录，不从实现输出反推。
2. **固件包含门**：-std=c11 -Wall -Wextra -Werror -pedantic
   编译包含探针，nm -u 为空，OS 头 grep 为空。本机无 ARM
   交叉编译器，当前证据为 host C11 严格模式；后续有交叉
   工具链时在此门追加目标架构编译，不改变前三道门。
3. **防漂移门**：共享源与 foundation 原件输出 diff（或生成物
   --check 逐字节比对），单边改动必红。
4. **契约一致门**：点表三产物与单一源的对齐脚本
   （点数/类型/量程/协议地址）。

四道门由 examples/dual-ecosystem-contract/run_checks.sh 一键执行，
任一失败非零退出。
