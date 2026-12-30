# 双生态契约：语义字典 + hx 点表单一源与 foundation 纯字节 codec 同源

EdgeC（Linux 生态）与 modular-001（非 Linux 固件生态）共享两样东西，
其余各自演进：**对象语义**（语义字典为源，固件对齐字典 ID）与
**纯字节 codec 源码**（同一份 C 源双端编译）。点表本身不共享新格式：
统一走既有 hx（cautonwong/eureka）+ `kind: edge_point_mapping`。
本文件是同源抽取清单与验证方法的记录；可运行示例在
examples/dual-ecosystem-contract/（一键验证 run_checks.sh，已接入 CI）。
modular-001 仓库本阶段不改动，只证明共享头可被其风格包含。

## 1. 方案 B：淘汰新生成器，hx 单一事实源

Stage 3 曾新增 gen_point_table.py（已删除） 及一套新 YAML
方言（table/version/points + protocols 映射），生成 edgec_points.json /
point_table_fw.h / acceptance_vectors.json。复审确认：项目此前已淘汰
点表生成、确立 hx + edge_point_mapping 体系（targets/iems/mappings/
iems_modbus_mapping.yaml 与 profiles/*.yaml 由 hx schema
validate|gen|verify 消费），新方言产物在仓内零消费者，与单一事实源
目标相悖。wong 拍板方案 B，据此删除生成器、新 YAML 方言与全部
零消费者产物（固件表 double 字段问题随之消解）。

方案 B 分工：

| 事实 | 单一源 | 消费方 |
|---|---|---|
| 点表（地址/类型/倍率/读写） | hx `edge_point_mapping` YAML | EdgeC targets（hx gen .rodata 表）；固件侧未来经 hx 导出后端 |
| 对象语义（中文名/单位/量程/ACL） | catalog/semantic-dict/dict.json | 双端查阅；固件只对齐字典 ID |
| 固件对齐清单 | examples/dual-ecosystem-contract/fw_dict_ids.json | check_dict_ids.py 在 CI 校验每个 ID 在字典中存在 |

升级触发条件：出现**首个双端产品**（同一产品同时交付 EdgeC 目标与
modular-001 固件、且点表需双端同源生成）时，再为 hx 增加固件导出
后端/适配（输入仍是 edge_point_mapping，不新造格式；固件表用定点
整数 + scale_exp，不用 double）。在此之前不预建导出器。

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
- `foundation/include/protocol_log.h` 把诊断宏展开为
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
| T2 | `components/dlt698_codec/src/dlt698_codec.c`（1138 行，698 帧/FCS/A-XDR） | 包含 stdio.h/stdlib.h（无实际调用，属冗余包含）；头含 net_buf.h 且引用 23 处 | 删冗余包含；span 化；体积最大，最后抽 |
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

- 单一事实源：`foundation/include/edge_crc16.h` 是唯一一份实现。
  EdgeC 生产代码经 `edge_common_types.h`（直接 #include 它）编译，
  modular-001 固件包含同一文件；状态码/事件等产品词汇留在
  edge_common_types.h，不进共享头。
- host 测试：同目录 test_edge_crc16.c，期望值取 CRC 目录规格
  校验值（输入 "123456789"：Modbus 0x4B37、X.25 0x906E）与
  Modbus RTU 请求帧线缆 CRC（01 03 00 00 00 0A → 0xCDC5），
  非实现反推。
- 防漂移：run_checks.sh 断言仓内 CRC16 实现只有一份（grep 计数
  ==1），且生产路径与共享头路径输出逐行一致；校验已接入 CI。
- 固件包含证明：fw_include_probe.c 以 modular-001 风格
  （调用方缓冲、状态返回、无 IO）包含共享头与字典 ID 表，
  -std=c11 -Wall -Wextra -Werror -pedantic 编译通过，
  nm -u 为空（零 malloc、零 OS/IO 未定义符号；host 默认栈保护
  注入的运行时符号以 -fno-stack-protector 对齐裸机工具链后
  排除），且固件侧源文件无 stdio/stdlib/pthread/unistd
  包含（脚本 grep 断言）。

## 4. 双端编译验证方法（每抽一个组件照此四道门）

1. **已知答案门**：host 编译运行规格向量测试，期望值来自
   协议规格/CRC 目录，不从实现输出反推。
2. **固件包含门**：-std=c11 -Wall -Wextra -Werror -pedantic
   编译包含探针，nm -u 为空，OS 头 grep 为空。本机无 ARM
   交叉编译器，当前证据为 host C11 严格模式；后续有交叉
   工具链时在此门追加目标架构编译，不改变前三道门。
3. **防漂移门**：CRC16 实现仓内只有一份（grep 计数 ==1），
   生产路径与共享头路径输出 diff 一致。
4. **契约一致门**：fw_dict_ids.json 每个 ID 在语义字典中存在
   （check_dict_ids.py，含变异自检）；hx schema validate 真实
   edge_point_mapping 文件（iems 映射 + profiles）全过。

四道门由 examples/dual-ecosystem-contract/run_checks.sh 一键执行，
任一失败非零退出。

## 5. Stage 9：三协议 codec 剥离为 CBB（2026-12-30）

`dlt698-codec`、`dlms-cosem-codec`、`modbus-codec` 已从 foundation
`edge_codec` 剥离为独立可消费组件（`components/dlt698_codec/`、
`components/dlms_cosem_codec/`、`components/modbus_codec/`，各带
`component.meta` provides/requires 与独立 CMake 目标
`edge_dlt698_codec` / `edge_dlms_cosem_codec` / `edge_modbus_codec`）。
既有 API 与线缆行为不变，消费者（io_drivers、dcu、iems、tests、fuzz）
直连新目标；`edge_codec` 只保留其余编解码。消费者端口仍是
`net_buf`（调用方分配）与 DLMS 安全关联的 `hal_crypto`；§2 的
span 化/日志端口化前置未做，不在本批范围。新增面只有两处定点换算：
DLMS `scaler_unit`（A-XDR 解码 + micro 定点互转）与 Modbus
`modbus_decode_regs_fixed`（字序定点解码，与既有写编码互逆），
均为整数+溢出检查。黄金向量与畸形包 fuzz 在
`tests/test_proto_codec_golden.c`，`fuzz/fuzz_protocol_decoder.c`
改打真实解码入口。语义字典单源与 hx 点表（方案 B）不变，
未新增任何点表生成器。
