# 标识分层（Identifier Layers）短文档

> 状态：现行（ADR-0010 / ADR-0011 / ADR-0019）。本文件只定义标识分层与归属，不重复架构全文。

产品之间、协议之间、进程边界上的标识不是同一个东西。每一层只在自己的边界内生效，跨层必须经过产品自己的防腐适配层（ACL）显式翻译。

| 层 | 例子 | 唯一所有者 / 落位 | 约束 |
| --- | --- | --- | --- |
| 1. 协议原生标识（wire id） | DL/T 698 OAD（`0x20000200`）、645 DI、Modbus 寄存器地址、IEC 104 IOA、CAN ID | 产品映射目录 `targets/<product>/mappings/`（或产品静态规则表） | 只出现在 `targets/<product>/`；驱动编解码器只收发协议原生标识，不认识产品点名 |
| 2. 产品点位标识（product point/tag） | iEMS 的 `IEMS_TAG_VOLTAGE_PHASE_A = 1001`、DCU 的 OAD 槽位/点位表 | 产品聚合根与适配层 `targets/<product>/app/*_adapter.*` | 产品本地命名空间，不跨产品共享；不得引入全局数字池或全局点表 |
| 3. 进程内稠密句柄（dense handle / slot） | `point_store` 槽位（`device_id * stride + dense_idx`、`app_base + slot`） | 进程内 `point_store` / DataHub 宿主 | 只表示本进程存储位置；不是协议地址，也不是北向名称 |
| 4. 北向名称与 JSON 字段（metric name） | `VOLTAGE_PHASE_A`、`product.iems.bms.soc.avg`、MQTT/JSON 键名 | 产品北向适配层 / 应用清单 | 面向主站与应用；与 C 头文件 ABI 解耦 |

## 规则

1. **一层一个真相**：同一含义只在表中对应的一层定义；不要在一个协议分支里复制量纲或点位映射。
2. **驱动零业务**：南向驱动只认识层 1；层 1 → 层 2 的翻译归产品适配层。
3. **DataHub 只做通道**：DataHub / `point_store` 只认层 3 的句柄；不再充当全局测点字典。
4. **无全局契约编译器**：不存在跨产品的 `contracts.h`、连续全局数字标签池或由中心 YAML 生成的全局查表库（ADR-0010）。
5. **新增点位**：改产品映射（声明式 YAML / 产品静态表），经 `hx schema validate` 与产品测试验证；不要改中心库。
