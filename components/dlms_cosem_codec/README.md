# dlms-cosem-codec

IEC 62056 DLMS/COSEM 纯字节编解码 CBB：HDLC 链路帧（SNRM/DISC/RR/I/UI、
FCS）、A-XDR 基础编解码、COSEM APDU（AARQ/AARE/GET/SET、GBT 分块）、
安全关联（经消费者端口 `hal_crypto`）、scaler_unit 定点换算
（`dlms_scaler_unit.h`，micro 单位 int64，全程整数+溢出检查）。

- 源码：`src/dlms_*.c`，公开头 `include/dlms_*.h`
- CMake 目标：`edge_dlms_cosem_codec`（静态库，纯 C11，零堆分配；
  `CONFIG_EDGEC_PROTO_DLMS=n` 时退化为接口目标）
- provides：`dlms-cosem-codec`
- requires：`foundation:net_buf`、`foundation:hal_crypto`（消费者端口）
- OBIS 语义不在本组件：查 `catalog/semantic-dict`，点表走 hx
  `edge_point_mapping`（方案 B，无新生成器）。

Stage 9 从 foundation `edge_codec` 剥离（scaler_unit 为新增定点换算），
既有 API 不变；黄金向量与畸形包 fuzz 见
`tests/test_proto_codec_golden.c`，既有覆盖见 `tests/test_dlms_*.c`、
`tests/test_fuzz_dlms_dlt698.c`。
