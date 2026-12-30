# dlt698-codec

DL/T 698.45 纯字节编解码 CBB：帧封装/解帧、HCS/FCS（CRC-16/X.25）、
A-XDR 数据编解码、GET/SET/ACTION/REPORT 服务 APDU 构造与解析。

- 源码：`src/dlt698_codec.c`，公开头 `include/dlt698_codec.h`
- CMake 目标：`edge_dlt698_codec`（静态库，纯 C11，零堆分配）
- provides：`dlt698-codec`
- requires：`foundation:net_buf`（调用方分配缓冲，消费者端口）
- 语义/点表不在本组件：OAD 语义查 `catalog/semantic-dict`，
  点表走 hx `edge_point_mapping`（方案 B，无新生成器）。

Stage 9 从 foundation `edge_codec` 原样剥离，API 不变；
黄金向量与畸形包 fuzz 见 `tests/test_proto_codec_golden.c`，
既有覆盖见 `tests/test_dlt698_*.c`、`tests/test_fuzz_dlms_dlt698.c`。
