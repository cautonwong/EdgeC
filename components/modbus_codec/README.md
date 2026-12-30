# modbus-codec

Modbus 纯字节编解码 CBB：RTU 帧（含 iems_v3 高字节先发 CRC 变体）、
TCP/MBAP 帧、写寄存器编码与定点解码（`modbus_decode_regs_fixed`，
四种字序 ABCD/CDAB/BADC/DCBA，micro 单位 int64，溢出检查）。

- 源码：`src/modbus_codec.c`，公开头 `include/modbus_codec.h`
- CMake 目标：`edge_modbus_codec`（静态库，纯 C11，零堆分配；
  `CONFIG_EDGEC_PROTO_MODBUS=n` 时退化为接口目标）
- provides：`modbus-codec`
- requires：`foundation:net_buf`（调用方分配缓冲，消费者端口）
- 寄存器点表不在本组件：走 hx `edge_point_mapping`（方案 B，
  无新生成器），类型/字序/倍率由消费方经点位描述传入，codec 不猜。

Stage 9 从 foundation `edge_codec` 剥离（定点解码为新增，
与既有写编码互逆），既有 API 不变；黄金向量与畸形包 fuzz 见
`tests/test_proto_codec_golden.c`，既有覆盖见
`tests/test_modbus_*.c`、`tests/test_fuzz_modbus.c`。
