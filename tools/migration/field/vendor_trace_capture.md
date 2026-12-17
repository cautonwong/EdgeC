# 厂商设备轨迹采集：24 个适配器名册与 trace 契约

> 状态：采集规范，未采集任何真实轨迹。本文中的 JSON 只是 schema 示例，**不是证据**。
> 来源：`/home/edge/iems_v3/src/adapter/**`（只读，24 个厂商 `.c`，不含
> `common_adapter.c`/`pe_adapter.c`）、`targets/iems/app/vendor/iems_vendor_*.c`、
> `docs/design/pcs-vendor-capabilities.md`、`docs/design/trace-format.md`。
> 现场项在 `docs/evidence/IEMS-FIELD-KIT/README.md` 中保持 BLOCKED，直到真实轨迹
> 按本文验收并签字。

## 1. 名册（24）

PCS 16 家：

| # | v3 源文件 | EdgeC compatible | 主要 tag（现场需逐一确认） |
| ---: | --- | --- | --- |
| 1 | `pcs/coepo_pcs.c` | `coepo` | OutPowerSet, OutReactivePower, WorkMode, StopCtr, setConnect |
| 2 | `pcs/enjoy_pcs.c` | `enjoy` | ActPowSet, ReactPowSet, WorkMode, StartStopCtr, setConnect, Online, SetGridModel |
| 3 | `pcs/feilton_pcs.c` | `feilton` | SetPwrMode, WrtActPowSet/A/B/C, StartReady, StopState, Start=5395790, Stop=5461072 |
| 4 | `pcs/gsstes_pcs.c` | `gsstes` | ActPowSet, ReactPowSet, ActivePower, ReactivePower, StartStopCtr, WorkMode, setConnect, DevFault |
| 5 | `pcs/huazhi_pcs.c` | `RTC` | ActPowSet, ReactPowSet, StartStopCtr, WorkMode, setConnect, DevFault, OnOff |
| 6 | `pcs/inovance_pcs.c` | `inovance` | ActPowSet, ReactPowSet, RunStatu, StandbyCtr, StartCtr, WorkMode, setConnect |
| 7 | `pcs/inpower_pcs.c` | `inpower`, `inpower-3p4w`, `inpower_x3`, `inpower_x4` | ActPowSet, ReactPowSet, A/B/C SplitPhase*(Act|React)PowSet, ControlMode, RunStatu, SetGridModel, SetRemoteLocal, Stoppage, FaultRun, FaultStop |
| 8 | `pcs/kelong_pcs.c` | `kelong` | ActPowSet, ReactPowSet, StartStopCtr, WorkMode, setConnect, DevFault |
| 9 | `pcs/nengfeng_pcs.c` | `nengfeng` | ActPowSet, ReactPowSet, Online, StartStopCtr, WorkMode, setConnect |
| 10 | `pcs/sinexcel.c` | `sinexcel` | ActPowSet, ReactPowSet, RunStatu, TotalStart, TotalStop, WorkMode, setConnect |
| 11 | `pcs/unsigned_pow.c` | `unsigned_pow` | ActPowSet, BatteryChargeDischargeCmd (0xAA/0xBB/0xCC), EnergyManageMode, GridMode, GridStatus, QT, RunStatu, StartStopCtr, WorkMode |
| 12 | `pcs/xiankong_pcs.c` | `xiankong` | ActPowSet, StartReady, OnOffSet, WorkMode, ModeOnOffStatus, CurWorkMode |
| 13 | `pcs/xinai_pcs.c` | `xinai` | ActPowSet, ReactPowSet, StartStopCtr, WorkMode, setConnect, DevFault, Alarm_3 |
| 14 | `pcs/xinhuasan.c` | `xinhuasan`, `xinhuasan-3p4w` | 分相功率/无功 tag, GridOnOff, PCSStart, PCSStop, RunStatu, SetConnect, Stoppage, WorkMode |
| 15 | `pcs/yingbo_100_modbus.c` | `yingbo` | 同 xinhuasan 的标签组（独立实现） |
| 16 | `pcs/zhongteng.c` | `zhongteng` | ActPowSet, ReactPowSet, OnOff, GridOn, GridOff, GridModelOn, GridModelOff, StartCtr, StopCtr, setConnect |

非 PCS 8 家：

| # | v3 源文件 | EdgeC compatible | 主要 tag |
| ---: | --- | --- | --- |
| 17 | `bms/bms.c` | `bms` | 模板扩展（`adapter_function_get_double`），无自有 tag |
| 18 | `meter/meter_grid.c` | `grid` | 模板扩展，无自有 tag |
| 19 | `mppt/absolute.c` | `absolute_mppt` | 绝对功率策略，无自有 tag |
| 20 | `mppt/percentage_abs.c` | `percentage_abs` | OutPowerSet |
| 21 | `mppt/percentage_relative.c` | `percentage_relative` | 相对功率策略 |
| 22 | `mppt/yuntianshuneng.c` | `mppt_ytsn` | InputPower1..4 |
| 23 | `pv/absolute_pv.c` | `absolute_pv` | 绝对功率策略 |
| 24 | `hybrid/livotek_hybrid.c` | `livotek_hybrid` | ActivePower, ReactivePower, L1/L2/L3Power, StartStopCtr, GridStatus, RunStatu, EnergyManageMode, 电池/发电量 tag |

tag 名以 v3 源码为准，现场必须以设备手册和实际报文确认；名册中的 tag 只是采集清单起点。

## 2. trace 文件格式 `iems-vendor-trace/v1`

JSON Lines（每行一个对象，UTF-8，`\n`），第一行是 header，其后是事件。文件按
`(t_ms, 行序)` 单调不减。字段名固定，未知字段忽略。该格式是**采集证据**，
不是 `docs/design/trace-format.md` 的回放 oracle；如需对拍，另导出为 trace v1。

Header：

```json
{"record":"header","schema":"iems-vendor-trace/v1","vendor":"feilton","edgec_adapter":"feilton","source_file":"src/adapter/pcs/feilton_pcs.c","device":{"model":"<现场填写>","firmware":"<现场填写>","serial":"<现场填写>","channel":"RS485_1","protocol":"modbus_rtu","unit_id":1,"baud":9600,"parity":"N"},"site":"<站点>","operator":"<姓名>","site_permit":"<许可单号>","captured_utc":"2026-12-12T00:00:00Z","edgec_commit":"<sha>","v3_commit":"<sha>","synthetic":false,"capture":{"tool":"tcpdump|interceptty|socat|other","command":"<原样命令>","raw_file":"capture.pcap","raw_sha256":"<hex>"}}
```

事件：

```json
{"record":"event","v":1,"t_ms":0,"op":"set_power","event":"write","tag":"WrtActPowSet","value":50.0,"raw":{"fc":16,"addr":1234,"words":["0x0000","0x01F4"],"bytes":"0000 01F4"},"decoded":{"type":"s32","scale":0.1,"sign":"UNCHECKED","unit":"kW","value":50.0},"result":{"rc":0,"exception":null},"note":""}
```

字段语义：

| 字段 | 约束 | 说明 |
| --- | --- | --- |
| `record` | `header`/`event`/`observation` | 行类型 |
| `v` | 整数 1 | 事件格式版本 |
| `t_ms` | 整数 >= 0，单调不减 | 采集主机单调时钟，毫秒 |
| `op` | 见 §3 的 14 个方法 | 触发该事件的 vtable 操作 |
| `event` | `read`/`write`/`connect`/`disconnect`/`error`/`not_sent` | `not_sent` 用于未实现/未执行方法 |
| `tag` | 厂商 tag 名；无 tag 时为空串 | 与 v3 源码一致 |
| `value` | 数字/字符串/布尔/null | 工程值；失败时为 null |
| `raw` | 对象或 null | fc、addr（0 基 PDU 地址）、words、原始字节；RTU/TCP 均记录 |
| `decoded` | 对象或 null | type/scale/sign/unit/value；sign 未知写 `UNCHECKED` |
| `result` | `{rc,exception}` | rc 与驱动/适配器返回一致；异常记录 Modbus exception code |
| `note` | 字符串 | 现场观察，不得改写 raw |

`observation` 行用于记录不在 vtable 内的发现（未知 tag、未映射值、设备拒绝）：

```json
{"record":"observation","v":1,"t_ms":10,"topic":"unknown_tag","detail":"tag FooBar read as 0x0002"}
```

## 3. 采集步骤

1. **许可与安全**：取得站点书面许可；先只读。写命令按 v3 适配器顺序执行，功率先给 0，
   明确停机/断开的安全态；不得用现场不允许的幅值试验。
2. **设备识别**：记录型号、固件、序列号、通道、协议、unit id、波特率/校验、模板文件；
   确认 `compatible` 命中 EdgeC 注册表（§1）。
3. **原始抓包**：Modbus TCP 用 `tcpdump -i <if> -s0 -w capture.pcap 'tcp port 502'`；
   RTU 用串口嗅探（如 `interceptty`/硬件分析仪），命令原样写入 header。记录抓包文件
   SHA256；抓包期间不改配置。
4. **激励序列**：对 §3.1 的 14 个方法逐个触发，每次间隔 >= 2 s；每个写操作后如设备
   支持读回，再采一条 `read`。不支持的 vtable 方法记 `event:"not_sent"`，**不得**编造
   报文。
5. **导出**：把原始字节按事件填入 `raw.bytes`，用声明的 `scale/sign` 复算 `decoded.value`；
   CRC 必须能重算通过。原始文件不改写。
6. **签收**：现场工程师核对 header 的设备、许可、SHA256 与完整性清单后签字；把
   `.jsonl`、原始抓包、签字页放入 `docs/evidence/` 对应条目的附件目录。

### 3.1 每个厂商必须覆盖的 vtable 操作

`init`, `set_power`, `set_repower`, `set_mode`, `set_onoff`, `set_connect`,
`get_power`, `get_repower`, `get_mode`, `get_onoff`, `get_connect`,
`set_value`, `get_int_value`, `get_double_value`。

未实现的操作用 `not_sent` 明确记录；已实现的写操作必须覆盖至少一个合法值、一个
边界值（如 0 功率）和一个拒绝路径（非法值或设备异常）。feilton/xiankong 还必须
覆盖 `docs/design/pcs-vendor-capabilities.md` §5 的 UNCHECKED 项，尤其是：

- feilton：SetPwrMode 0/512/其他；StartReady 0/1/2；Start/Stop 魔数；StopState 非 0/1；
  功率单位/符号/缩放/分相 1/3 切分。
- xiankong：StartReady 非 0 就绪假设；OnOffSet 极性/确认；WorkMode/CurWorkMode 不对称；
  CurWorkMode 0/3；ActPowSet 截断。

## 4. 验收字段

文件级（缺一不可）：

- `schema` 精确等于 `iems-vendor-trace/v1`，`vendor` 与 `edgec_adapter` 在 §1 名册内；
- 设备型号/固件/序列号/通道/协议/unit id/波特率齐全，非占位符；
- `site_permit`、`operator`、`captured_utc`、`edgec_commit`、`v3_commit` 齐全；
- 原始抓包文件存在，`raw_sha256` 与实际文件一致；
- `synthetic` 为 `false`（合成文件见 §5）。

事件级：

- `t_ms` 单调不减；每条有 `op`、`event`、`result`；
- `read`/`write` 事件有完整 `raw`（fc/addr/words/bytes）与 `decoded`；
- 原始 CRC 可重算；`decoded.value` 与 `raw` 按 `scale/sign` 复算一致；
- 14 个 vtable 操作都有记录（`not_sent` 可接受，缺失不可）；
- 所有写操作至少有一条成功 readback 或一条明确的设备拒绝记录；
- 未知 tag/未知枚举值进入 `observation`，不得静默丢弃；
- 文件内不得有手工修改过的原始字节；修订只能追加新事件或 `note`。

## 5. 合成轨迹规则

- 合成文件只能放在 `examples/`，文件名以 `.synthetic.jsonl` 结尾，header 必须
  `"synthetic": true`，并在 `note` 写明生成方式。
- 合成文件不满足 §4，不得写入 `docs/evidence/` 作为现场证据，不得用于 G3/G5 验收。
- 本文的 JSON 块是格式说明，不是可回放轨迹，也不得复制成 `.jsonl` 冒充采集。

## 6. 关联

- 厂商能力与 UNCHECKED 清单：`docs/design/pcs-vendor-capabilities.md`
- 回放轨迹格式：`docs/design/trace-format.md`
- PCS 寄存器探针：`tools/migration/field/pcs_probe.py`（只采值，不替代本轨迹）
- 现场工具包状态：`docs/evidence/IEMS-FIELD-KIT/README.md`
