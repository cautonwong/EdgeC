# Profile UNCHECKED → VERIFIED 升格判据与清单

> **状态：待实机执行 / 未实测。** 当前仓库 19 份 Modbus Profile 全部为
> `UNCHECKED` 占位，没有任何真机证据。本文定义上板后逐 profile、逐字段
> 核对与升格/降格规则；本批不修改任何 profile。

## 1. 范围与术语

- **Profile**：`kind: edge_point_mapping`、`protocol: modbus`、每点带
  `address: { unit_id, fc, addr, reg_type, count }` 的声明式点表 YAML。
- **UNCHECKED**：字段值是占位，无厂商手册页码对照与真机读数证据；
  不得作为现场点表使用。
- **VERIFIED**：该 profile 的每个点位、每个字段都已按设备手册页码核对，
  并有真机只读轮询/面板同屏与异常响应证据，报告与原始日志可复查。
- **升格不是 CI 绿灯**：`catalog/check_catalog.py`、`hx schema validate`、
  `tools/free/profile_check.py` 只证明结构/语义自洽，不证明地址/量纲与
  真实设备一致；没有真机证据不得升 `VERIFIED`。

## 2. 全部现存 Profile 清单（本批盘点）

盘点口径：`catalog/seeds/*/profiles/*.yaml`（16 份）+
`targets/iems/mappings/profiles/*.yaml`（3 份），共 **19 份**。
每个点位有 **7 个占位字段**：`address.unit_id`、`address.fc`、
`address.addr`、`address.reg_type`、`address.count`、`scale`、`unit`。
（文件头注释点名的 `addr/scale/reg_type/fc/unit` 是其中 5 个；
`unit_id` 与 `count` 同样在每个 `address: { ... }` 里是占位，故按 7 个计。
未找到其他 YAML 形式的设备 Profile。）

| # | 路径 | 设备 / 用途（文件头） | 点位数 | UNCHECKED 占位字段数（7×点） |
|---|---|---|---:|---:|
| 1 | `catalog/seeds/building-retrofit-pack/profiles/modbus-ahu-brand-a.yaml` | 楼宇 AHU 通用旧 Modbus（brand A） | 6 | 42 |
| 2 | `catalog/seeds/building-retrofit-pack/profiles/modbus-meter-brand-b.yaml` | 楼宇电表（brand B） | 6 | 42 |
| 3 | `catalog/seeds/ess-pv-pack/profiles/pcs-brand-a.yaml` | 通用 Modbus PCS（vendor A） | 7 | 49 |
| 4 | `catalog/seeds/ess-pv-pack/profiles/pcs-brand-b.yaml` | PCS（vendor B，F32/1% SOC/I16 占位） | 7 | 49 |
| 5 | `catalog/seeds/ess-pv-pack/profiles/pv-brand-c.yaml` | 通用 Modbus 光伏逆变器（vendor C） | 5 | 35 |
| 6 | `catalog/seeds/irrigation-pack/profiles/pump-valve-brand-c.yaml` | 泵/阀控制器（vendor C） | 7 | 49 |
| 7 | `catalog/seeds/irrigation-pack/profiles/soil-sensor-brand-a.yaml` | 土壤传感器（vendor A） | 4 | 28 |
| 8 | `catalog/seeds/irrigation-pack/profiles/weather-station-brand-b.yaml` | 气象站（vendor B） | 5 | 35 |
| 9 | `catalog/seeds/marine-pack/profiles/marine-battery-bms-brand-b.yaml` | 船用电池 BMS（brand B） | 10 | 70 |
| 10 | `catalog/seeds/marine-pack/profiles/marine-genset-brand-a.yaml` | 船用发电/岸电/电池网关（brand A） | 10 | 70 |
| 11 | `catalog/seeds/mining-oilgas-pack/profiles/compressor-brand-b.yaml` | 压缩机（vendor B） | 4 | 28 |
| 12 | `catalog/seeds/mining-oilgas-pack/profiles/gas-detector-brand-d.yaml` | 固定式 CH4/H2S 气体探测器（vendor D） | 4 | 28 |
| 13 | `catalog/seeds/mining-oilgas-pack/profiles/pumpjack-brand-a.yaml` | 抽油机控制器（vendor A） | 4 | 28 |
| 14 | `catalog/seeds/mining-oilgas-pack/profiles/vent-fan-brand-c.yaml` | 通风风机驱动（vendor C） | 4 | 28 |
| 15 | `catalog/seeds/water-utility-pack/profiles/flow-pressure-transmitter.yaml` | 水厂流量/压力/液位/水质变送器 | 6 | 42 |
| 16 | `catalog/seeds/water-utility-pack/profiles/pump-vfd.yaml` | 泵 VFD/电机保护（4 泵状态/运行小时/启停） | 12 | 84 |
| 17 | `targets/iems/mappings/profiles/example_bms.yaml` | 厂商 BMS 示例 | 8 | 56 |
| 18 | `targets/iems/mappings/profiles/feilton_pcs.yaml` | PCS（feilton 示例） | 7 | 49 |
| 19 | `targets/iems/mappings/profiles/xiankong_pcs.yaml` | PCS（xiankong 示例） | 7 | 49 |
| | **合计** | | **123** | **861** |

说明与边界：

- 上表 19 份的文件头都明确写有 `UNCHECKED`（`targets/iems` 三份写明
  `addr/scale/unit below are UNCHECKED placeholders`；种子 profiles 写明
  `addr/scale/reg_type/fc/unit ... UNCHECKED placeholders`）。
- `catalog/seeds/ev-station-pack/` 没有 YAML profile 文件；其两个品牌
  占位 `brand-a-ac7kw`、`brand-b-dc60kw` 是 C 内建表（`ev_station.c`，
  `EV_PROFILE_UNCHECKED`），无地址/量纲字段，不在上表计数内，同样不得
  宣称已验证。
- 非 Profile 的 `kind: edge_point_mapping` 文件（不按本表 UNCHECKED 计数）：
  - `catalog/seeds/building-retrofit-pack/config/edge_point_mapping.yaml`
    （BACnet 示例，无 `address/scale` 占位字段）；
  - `examples/extension_apps/southbound-xbus/config/edge_point_mapping.yaml`
    （XBus 示例，无 Modbus 地址占位）；
  - `targets/iems/mappings/iems_modbus_mapping.yaml`（IEMS 产品 Modbus
    点表单一来源，已由生成头/守卫对拍，不是厂商占位 profile）。
- 盘点命令（可复现）：
  ```sh
  find catalog/seeds -path '*/profiles/*.yaml' | sort
  find targets/iems/mappings/profiles -name '*.yaml' | sort
  python3 tools/free/profile_check.py targets/iems/mappings/profiles/*.yaml
  python3 tools/free/profile_check.py catalog/seeds/*/profiles/*.yaml
  .local/linux-x86_64/bin/hx schema validate catalog/seeds/ess-pv-pack/profiles/pcs-brand-a.yaml
  ```
  本批在 x86_64 上实测：19 份均通过 `hx schema validate`；`profile_check.py`
  结构校验通过，其中 3 份含 F32 的 profile 产生 5 条「reg_type 'F32' 未在
  仓内 profiles 出现」警告（`pcs-brand-b` points[1]、`marine-battery-bms-brand-b`
  points[4]、`marine-genset-brand-a` points[0/2/3]；`profile_check.py` 的
  `REG_WIDTH` 尚未收录 F32，以 hx 为准；不加 `--strict-warnings` 时退出码 0）。
  这不等于真机核对，也不等于 `catalog/check_catalog.py` 全量通过
  （后者还依赖 Go/PyYAML 等环境前置）。

## 3. UNCHECKED → VERIFIED 逐项判据表

**每个点位每个字段都要有手册页码、实测值、证据记录；任一字段不满足即
整个 profile 不得升格。** 升格报告里逐点填下表，不要只写「已核对」。

| 字段 | 当前占位 | 手册对照要求 | 实测方法 / 证据 | PASS 判据（逐字段） |
|---|---|---|---|---|
| `address.unit_id` | 每点 1/2/5 等占位 | 手册从站地址/站点号页；记录手册名、版本、章节、页码 | 读设备面板/拨码/上位机从站号；抓请求帧的 slave id；与配置一致 | 请求帧 slave id 与手册及设备实际设置三者一致；多从站时逐从站记录 |
| `address.fc` | 读点 3、写点 6/16 占位 | 手册功能码表页（读 FC03/04，写 FC06/16 等） | 抓 RTU/TCP 请求/响应帧（FC、长度、异常码）；对照手册 | 读点 FC 与该设备实际支持一致；RW 点写 FC 与手册一致且经隔离台架写回读验证（见下） |
| `address.addr`、`address.count` | 0/1/…/2000 等占位 | 手册寄存器地址表页；必须注明手册是 0-based 还是 1-based/4xxxxx，并记录换算公式 | 抓请求帧寄存器起始地址与数量；读取已知值/面板值；检查相邻点无重叠 | 帧中 addr/count 与按手册换算后的值逐位一致；`count` 与宽度一致；同 (unit_id, fc) 无重叠 |
| `address.reg_type` | U16/I16/U32/I32/F32 占位 | 手册数据类型/寄存器宽度页（U16/I16/U32/I32/F32 等，含符号） | 构造/读取已知正负值或使用设备面板当前值；核对原始寄存器字节与解码 | 类型、符号、宽度与手册一致（U16/I16=1，U32/I32/F32=2）；解码值在面板同屏误差限内 |
| 字节序（`byte_order`） | **当前 YAML 无此字段**；多寄存器默认按 ABCD（`components/modbus_codec/include/modbus_codec.h`） | 手册多寄存器字节序/字序页（ABCD/CDAB/BADC/DCBA） | 用已知值（如面板显示或已知量程）比对原始 2/4 寄存器字节；记录实测原值 | 设备实际字节序与解码一致。**若手册要求 CDAB/BADC/DCBA 而当前 profile schema/runtime 不能表达，禁止升格**，先开 schema/runtime ticket；仅 ABCD 时在 YAML 注释和报告记录手册页码与默认依据 |
| `scale` | 0.1/0.01/1.0 等占位 | 手册量纲/分辨率/倍率页（如 0.1 kWh/LSB）；记录换算公式 | 同屏读取原始寄存器与面板/上位机工程量；至少 10 个样本或 3 个不同工况；附原始帧与换算 | `raw × scale` 与面板显示一致：原始寄存器值必须一致；工程量差 ≤ 1 个 LSB（`|scale|`）或面板最小显示位 ±1（F32 允许相对误差 ≤1e-4）；不得二次缩放 |
| `unit` | `%`/`kW`/`V`/`"degC"` 等占位 | 手册单位/符号约定页 | 对照面板/上位机单位与符号；记录正负号含义（如 PCS 充放、关口购售） | 单位字符串与语义（含正负方向）与手册/面板一致；`min`/`max` 覆盖手册范围 |
| `access`、`value_type`、`min`、`max` | RO/RW、F64/U64、量程占位 | 手册读写属性与量程页 | RO 点只读轮询；RW 点仅在隔离模拟/允许写的台架做写+回读+回滚验证，记录写前后值 | access 与手册一致；`value_type` 与数值语义一致；min/max 不窄于手册且能覆盖实测范围；RW 未验证前不得按 RW 接线 |
| `handle`、`name`（内部字段） | 已分配 | 不来自设备手册；属于种子/点表契约 | `catalog/check_catalog.py`、`profile_check.py` 唯一性与命名检查 | 升格时**不改变** handle/name（避免破坏引用）；如需改名另开契约变更 |

### 3.1 异常响应处理（必测）

对每个待升格 profile 至少覆盖以下异常，并记录请求帧、响应帧（或超时）、
耗时、驱动/应用行为：

1. **非法功能码**（如设备不支持 FC04 或 FC16）：期望 Modbus 异常码 0x01，
   或按协议超时；驱动不得把异常帧当数据。
2. **非法数据地址**（读未映射地址/越界 count）：期望异常码 0x02；不得
   返回伪造 0/上一次旧值作为 good。
3. **断线/超时/CRC 错**：断开模拟从站或注入坏 CRC，观察请求超时/重试；
   恢复连接后自动恢复采集；错误期间点位质量应为 bad/stale（不是 good）。
4. **写失败回滚（仅 RW 点）**：在隔离台架/模拟设备上验证写失败/回读不一致
   的处理（若运行时支持 shadow/rollback，按产品实际能力记录；不支持的写
   点不得宣称可安全写）。

PASS 判据：每一种异常都有预期响应或超时，驱动 fail-closed（不产出假好值），
恢复后可继续轮询；证据含原始帧/日志与时间戳。

### 3.2 连续轮询稳定性（必测）

- 在真实设备或等价隔离台架上，以生产轮询周期连续只读轮询 **至少 30 分钟**；
  若轮询周期 >2s，则至少 **100 次请求**且 ≥30 分钟（两者取长）。
- 期间记录：请求/响应计数、超时/CRC/异常码计数、每个点的原始值/工程量、
  设备是否重启/告警。
- PASS 判据：成功率 100%（0 超时、0 CRC 错、0 非预期异常）；所有点值在
  量程内且与面板/上位机同屏误差满足 §3 表；无设备重启；24h 长稳作为
  现场/发版前加强项记录，不替代 30min 最低门槛。
- 失败即保持 UNCHECKED；修复/换固件后重新从 §3 全量核对，不得只补失败项。

## 4. 升格时 YAML 的改法

1. **文件头注释**：把 `UNCHECKED: no real-hardware evidence ...` 改为可复查的
   `VERIFIED` 块，至少包含：
   - 报告编号与证据路径（例如 `report=OPI5-2027-001`,
     `evidence=docs/evidence/<report-id>/summary.md`，路径必须真实存在）；
   - 设备品牌/型号/固件版本/序列号（或资产号）、测试日期；
   - 手册标题、版本/修订、逐点页码索引（可放报告，头注至少给手册版本与
     报告编号）；
   - 实测人姓名/GitHub ID 与签名日期、复核人姓名/GitHub ID 与日期。
2. **逐点注释**：删除 `# UNCHECKED placeholder` 与
   `# UNCHECKED placeholder address ...` 等占位说明；只改当前 profile 的
   占位注释，不要顺手删除文件里其他既有 why 注释。
3. **字段**：按 §3 填入核实的 `address.unit_id/fc/addr/reg_type/count`、
   `scale`、`unit`；确认 `reg_type` 与 `count` 宽度一致
   （`catalog/check_catalog.py` 的宽度表：U16/I16=1、U32/I32/F32=2、
   U64/I64/F64=4）；保留 `handle`/`name`/`access`/`value_type`/`min`/`max`
   除非手册证明必须修正（修正须在报告说明并在 `profile_check.py` 通过）。
4. **字节序**：不新增未定义 YAML 键（`hx`/`profile_check.py` 可能拒绝或
   警告未知字段）；若实测为默认 ABCD，可在点位或文件头加注释
   `# byte_order: ABCD (manual <version> p.<page>)`，并在报告记录实测原值。
   若实测不是 ABCD，保持 UNCHECKED 并开 schema/runtime 变更 ticket。
5. **校验命令**（在开发机仓库根执行，输出贴入报告）：
   ```sh
   .local/linux-x86_64/bin/hx schema validate <profile.yaml>
   python3 tools/free/profile_check.py <profile.yaml>
   # 仅当已确认 profile 不含 F32（或接受 F32 已知警告）时才加 --strict-warnings
   python3 catalog/check_catalog.py --root .          # 涉及 catalog 种子且工具链齐全时
   ```
   hx 是权威校验与生成器（`tools/free/README.md`）；`profile_check.py` 对
   F32 的「未在仓内 profiles 出现」是工具 `REG_WIDTH` 缺口（5 个既有 F32
   点位），不是 profile 错误，用 hx 结果为准并在报告说明；`check_catalog.py`
   缺少 Go 等前置会明确报失败，不静默跳过。如消费方需要生成头，
   再跑 `hx schema gen <profile.yaml> -o <gen-dir>` 并记录生成结果。
   `profile_check.py` 只是结构子集预检，通过它不等于通过 hx，更不等于真机。
6. **证据链接**：报告与原始日志放 `docs/evidence/<ID>/`（至少
   `summary.md` + 原始帧/日志文件）；profile 头注只引用真实存在的路径，
   不引用 `~`/板卡本地路径/截图临时目录。

## 5. 谁有权升格

- **实测人**：实际完成手册核对、只读轮询、异常测试并保留原始日志的人，
  在报告与 profile 头注签名（姓名或 GitHub ID + 日期）；对数据真实性负责。
- **报告编号**：每份升格必须有唯一报告编号并归档到
  `docs/evidence/<ID>/summary.md`；无编号/无原始日志不受理。
- **复核人**：另一名维护者复核手册页码、原始帧、同屏误差与异常证据后
  签字批准；实测人不能单独批准自己的升格（两人签字）。
- 只凭交叉编译、CI 绿灯、fake host 或模拟器结果**无权**升格。

## 6. 降格条件

出现以下任一情况，立即降回 `UNCHECKED` 并记录原因/日期（保留历史报告）：

- 任意字段与设备手册/面板/原始帧不符，或发现二次缩放/位宽/字节序错误；
- 设备型号、固件版本、硬件改版或手册修订导致点表变化；
- 只读轮询出现无法解释的超时/CRC/异常码，或设备重启；
- 异常响应测试发现驱动/应用把坏数据当 good（fail-open）；
- RW 点写测试失败、回读不一致且无可靠回滚，或发生安全事件；
- 证据缺失/不可复现、原始日志被删除、报告编号不可追溯；
- 证据超过 12 个月未在变更后复测（或该设备退回 `wip`/停止维护）。

降格操作：把头注改回 `UNCHECKED`（写明降格原因、日期、原报告编号），
移除 `VERIFIED` 字样与升格声明；保留修正后的字段值时必须注明
「未验证/已降格，引用禁用」，并由下一次升格重新走 §3 全量流程（含当前
未过项）。若现场已按该 profile 布线，先停用该点表/关闭控制写并 fail-closed，
不得带病运行。
