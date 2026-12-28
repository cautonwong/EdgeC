# 工业网关装配层

盘点基线 main f0bf4a91。装配 = 按清单选协议通道（南向主站/北向从站或服务）→ 校验 → 生成装配计划，产品组合根照计划接线。本层不改 CMake、不下载依赖。

## 文件

- inventory.json — 协议驱动盘点：14 项（Modbus RTU/RTUHiCRC/TCP、645、698、DLMS、IEC101/104、CAN、CiA402、MQTT JSON、Sparkplug B、YD/T 1363、OPC UA），含方向、注册函数、源码位置、许可证、装配方式。
- license-ledger.json — 许可证台账（与 NOTICE、ci/third-party.json 对齐）。
- assemble.py — 一键装配校验 + 生成装配计划（纯标准库）。
- examples/modbus-gateway.json — 示例：南向 Modbus RTU + 645，北向 Modbus TCP + 698 + OPC UA；examples/modbus-gateway.plan.json 为其生成的装配计划。

## 关键事实与边界

- Modbus TCP/RTU 驱动均含主站请求与从站应答，南北向皆可装配，角色由通道 direction 决定；RTUHiCRC 为 CRC 高字节先发迁移变体。
- open62541 v1.5.10 已 vendored 在 third-party/open62541 并接入构建（历史访问 + OpenSSL 加密端点），许可证 MPL-2.0（部分 CC0-1.0），无需下载引入。OPC UA 服务层目前在 iems 目标内，尚非通用网关库：通用网关装配 OPC UA 前需先抽服务层或在产品组合根复用，assemble.py 对此给 warning 而非假装已通。
- IEC101 已知潜伏缺陷（缺 req_priv_size），装配校验给 warning。
- MPL-2.0 为文件级 copyleft：改过的 open62541 源文件须以 MPL-2.0 提供源码；未改上游时义务为随附许可证与源码可得性说明（见台账）。

## 用法

    python3 catalog/assembly/assemble.py catalog/assembly/examples/modbus-gateway.json --out /tmp/plan.json
    python3 catalog/assembly/assemble.py --self-test
