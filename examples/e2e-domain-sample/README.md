# 南北端到端领域样板（回环验证，非真机）

一条可运行的完整回环，把南向采集、语义映射、北向上送串起来。
所有对端都是本机回环模拟器：**不是真机表计、不是真实 broker、
不是真实主站**，不作任何真机结论。

```
Modbus TCP 模拟表 (FC3) ─┐
                         ├─► 统一语义样本 {name, name_zh, unit,
DL/T 698.45 模拟表 (GET) ─┘    value, quality, source_ts}
                                    │
                    ┌───────────────┴───────────────┐
                    ▼                               ▼
        MQTT PUBLISH (回环假 broker)     DL/T 698.45 主站 GET
        edgec/e2e-domain/telemetry       样板作终端应答
```

## 映射来源（方案 B，不新增点表 DSL/生成器）

样板只写三条绑定（Modbus 点名 ↔ 698 OI/OAD），其余全部运行时
从现有单一来源读取，漂移即红：

| 量 | Modbus 侧（hx 点表） | 698 侧（语义字典） |
|---|---|---|
| 电压 | `VOLTAGE_PHASE_A`，scale 0.1 V | OI `0x2000` 电压，scale_exp -1，long-unsigned |
| 有功功率 | `GRID_POWER`，scale 1.0 W | OI `0x2004` 有功功率，scale_exp -1，double-long |
| 电网频率 | `GRID_FREQUENCY`，scale 0.01 Hz | OI `0x200F` 电网频率，scale_exp -2，long-unsigned |

- Modbus 点表：`targets/iems/mappings/iems_modbus_mapping.yaml`
  （`edge_point_mapping`，hx 单一来源，CI 以 `hx schema validate`
  校验；地址/功能码/寄存器类型/scale/unit/量程都取自该表）。
- 698 语义：`catalog/semantic-dict/dict.json`（中文名/unit/
  scale_exp/data_type 取自字典条目）；OAD 取
  `targets/dcu/app/dcu_router.h` 的既有定义。
- 两侧单位必须一致；两侧原始标度不同（如功率 Modbus 为原始 W、
  698 为 0.1 W 单位），换算后工程量必须相等，否则该点降为
  `quality="bad"` 而不是发布一个半可信的数。

## 两轮断言

1. **正常轮**：模拟真值 220.5 V / 12345 W / 49.98 Hz。MQTT 载荷
   逐点带 `value/quality="good"/source_ts/unit/name_zh`；698 主站
   对三个 OAD 发 GET-Request.Normal，终端按字典标度重新编码
   应答，主站解码值与南向工程量一致（HCS/FCS/OAD/A-XDR 全验）。
2. **降级轮**：电压南向双路故障（Modbus 异常响应 + 698 FCS
   损坏）。MQTT 发布 `value=null, quality="bad"` 并带新时标；
   698 北向应答 DAR（临时失效，2）而不是旧的好值；其余两点
   保持 good，证明质量是逐点传播、不是全局开关。

时标为注入的确定性 `source_ts`（`--now-ms`，默认与既有样板
一致的 1720000000000），断言其原样贯通到 MQTT 载荷。698
GET-Response 本身不携带时标/质量字段，质量在该通道的表达就是
DAR 与数据二选一，样板不臆造非标准字段。

简化声明：698 电压属性在真实 DCU 中是 A/B/C 三相数组，本样板
沿用 `examples/extension_apps/northbound-698` 的单值
long-unsigned 形态，只证明映射与回环，不证明三相对象模型。

## 运行

```sh
python3 examples/e2e-domain-sample/e2e_domain_sample.py --root .
python3 ci/scripts/check_e2e_domain_sample.py --root .            # CI 门禁
python3 ci/scripts/check_e2e_domain_sample.py --root . --selftest # 负例
```

样板打印一行 `E2E_EVIDENCE {json}`（绑定、两轮样本、MQTT 点、
主站回读值），门禁独立解析并断言；`--selftest` 篡改 hx 点表
scale、字典 unit、字典 scale_exp 与缺失文件，四者都必须变红。
门禁已登记进 CI arch gates、`ci/scripts/run_arch_gates.sh`
（parity 同步）与 `ci/scripts/run_guard_selftest.py`（selftest）。
