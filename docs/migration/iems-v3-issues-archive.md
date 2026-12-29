# iems_v3 迁移 issue 档案（#421–#441）

Stage 0 残留处置时由 GitHub issue 正文原样归档，关闭后以本文+关闭态 issue 为档案。

---

## #421 [MIG-01] 点位模型与厂商适配迁移

## Parent

Reference: `iems_v3` `src/tag.h`、`src/proto_forward.c`、`src/adapter/**`、`config/tag_addr_map.json`；EdgeC `cmd/iems/iems_driver_adapter.h`、`modules/edge_core` DataHub。
数据格式全文见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.1 / A.3 / A.8；可写性判定见 A.15。

## 架构先决：点位模型归属（必读）

**点位访问 API 全表（迁移逐函数对照基准）见 [附录 N](https://github.com/cautonwong/EdgeC/issues/438)**：`tag_t` 39 个字段、14 个读 API、7 个写 API、回调机制（64/点上限）、`tag_value_t` 三态值、以及到 `iems_access_t` 的逐函数映射。


见 [ADR-001 v3](https://github.com/cautonwong/EdgeC/issues/440)。**EdgeC 现状：没有 manifest、没有契约编译器、没有代码生成器——全是产品 ACL 里手写的静态表，由组合根注入。**

```c
// cmd/iems/iems_driver_adapter.c（436 行，现状就这么写的）
static const edge_tag_meta_t s_iems_tag_metadata[] = { {.id=4001,.name="BATTERY_SOC",...}, ... };  // 14 条
static const iems_tag_slot_map_t s_iems_tag_slots[] = { {IEMS_TAG_BATTERY_SOC, 7, 1000}, ... };
static const modbus_map_t s_modbus_points[] = { {.key=261,.tag_id=...,.dense_idx=7,...}, ... };
static const driver_contract_injection_t s_modbus_injection = { ... };

int iems_tag_map_fn(uint32_t tag_id, uint32_t device_id) {          // 手写分派
    for (i...) if (slots[i].tag_id == tag_id) return device_id * 16 + slots[i].offset;   // 16 硬编码
    return -1;
}

// cmd/iems/main.c:400-417（组合根装配）
.tags = iems_get_tag_metadata(&tag_count), .map_fn_v2 = iems_tag_map_fn,
.datahub_capacity = 1024
```

据此确定的四个真缺口：
1. **点位规模**：手写表 14 条 / `IEMS_TAG_*` 12 个，现场 500~1500 点（×40~100 工作量）
2. **`SLOTS_PER_DEVICE` 硬编码 16**：BMS 单设备 361 点，装不下，`tag_map_fn` 静默返回 -1
3. **`datahub_capacity = 1024`**：只够 64×16，现场需 8192+
4. **业务取值 API 缺失**：iems_v3 的 `dev_get_dev_tag_float(DEV_NO, "SOCmax")` 无对等物

**点位标识跟着协议走，产品不自造 ID**（ADR-001 §4.1 已按此改写）：

| 层 | 标识 | 形态 |
|---|---|---|
| ① 别名表（边界层 → 协议 ID） | iems_v3 点名 `EMS.SOCmax` | 直写数组 |
| ② 协议映射表（协议 ID → 槽位） | 698 OAD / 645 DI / Modbus 寄存器 / CAN 报文 ID | 直写数组，每协议一张 |
| ③ 命令/事件分派（协议 ID → 领域方法） | 698 **OI**（`0x8000` 等）/ CAN 报文 ID | **switch，每协议一份，放 `cmd/iems/`** |

**不用生成器、不用 X-macro、不为点位造枚举**。switch 只用在 ③：那里每个分支调不同领域方法、需求常变、`-Wswitch-enum` 能查漏。① ② 是纯数据，写成 case 只是噪音。Modbus 无命令语义 → 不 switch，写寄存器即写点位。

## What to build

把 iems_v3 的「设备 → 通道 → 点位(tag) → 适配器(adapter)」四层结构迁移为 EdgeC 现行模式（ADR-001 v3，纯 C）：

1. **`cmd/iems/iems_alias.c`** —— 别名表：iems_v3 点名 → `{protocol, native_id, device}`，直写数组
2. **`cmd/iems/iems_point_maps.c`** —— 协议映射表：`dlt698_map_t` / `dlt645_map_t` / `modbus_map_t` / `can_map_t` 各一张直写数组（`dense_idx / scaler / length / access`）
3. **`cmd/iems/iems_dispatch_{dlt698,can,dlt645}.c`** —— 命令/事件 `switch`，键为协议标准常量；Modbus 无此文件
4. **`iems_tag_map_fn` 槽位公式**：`cabinet_id * SLOTS_PER_CABINET + type_ordinal * SLOTS_PER_DEVICE + dense_idx`，配 `_Static_assert`
5. **`cmd/iems/iems_access.{h,c}`** —— `iems_get_f/i/set_f(acc, tag_id, cabinet_id)`，替代 iems_v3 的按名字取值
6. **协议常量下沉**：`OI_*` / CAN 报文 ID 从 `cmd/dcu` 移到 `modules/edge_protocol`
7. **组合根**：`datahub_capacity` 1024 → 8192，注入 `iems_access_t`

## 协议清单（六类，不只是 MODBUS/DLT645/CAN）

| 协议 | EdgeC 现状 | 说明 |
|---|---|---|
| MODBUS RTU/TCP | ✅ 驱动已有 | 主用 |
| DL/T 645 (1997/2007) | ✅ | 含广播抄表 |
| CAN | ✅ | 厂商私有报文适配（`proto_can_adp` 按报文 ID 分派 → injection 的 `lookup_by_key`） |
| **UPS** | ❌ 需新增 | `ups.c`，串口收发 + 命令帧 |
| **YDT 1363** | ❌ 需新增 | `ydt1363.c`，**码表是业务资产**（开关量/告警码） |
| **CUSTOM（脚本）** | ❌ 需新增 | `custom.c` 只是串口/TCP 句柄；脚本执行在 EdgeC 用 QuickJS/WASM |

详见 [附录 S](https://github.com/cautonwong/EdgeC/issues/439) S.8。

## 数据契约（必须原样支持）

### 设备清单 `device_config.json`

```json
{"dev_class":[{"type":"METER","devs":[{
  "no":"GRID_METER","name":"Grid_Meter","type":"GRID","channel":"RS485_1",
  "template":"METER_96j_MODBUS.json","protocol":"modbus_rtu",
  "user_def":"frame_wgap=100;","addr":"1"}]}]}
```

- `dev_class[].type` ∈ `METER PCS CELL BMS AC TMS OTHERS HYBRID SWB`
- `devs[].type` 是**角色**（`GRID/PV/DG/PCS`），策略层按角色取数，不是按 `no`
- `devs[].template` 指向的点位模板文件**不在仓库内** → 开工前置第 1 条

### 点位模板（`*_MODBUS.json`，外部文件，格式由解析器决定）

由 `src/port_transf.c:936-1032` 与 `rate_fig.json` 共同消费；每点的最小字段集：

| 字段 | 类型 | 说明 |
|---|---|---|
| name | string | `设备.点` |
| function_code | 1..4 | Modbus 功能码 |
| addr | string | 十进制或 `0x` |
| data_type | enum | `bool int uint float bits short ushort str` |
| data_order | enum | `A AB BA ABCD DCBA BADC CDAB ABCDEFGH GHEFCDAB BADCFEHG HGFEDCBA` |
| coefficient | float | 工程值 = 原始 × coefficient |

### 报文模板 `rate_fig.json`

`vendor + mode + agreement` 三元组匹配，`send_N` 数组里裸名字是待填槽位（例 `zone0_DAY`），`645_CR` 是校验占位。示例：

```json
{"vendor":"COMMON","mode":"COMMON","agreement":"DLT645","adapter":[0,1,2,3,4,5],
 "read_en":"true","write_en":"true","delay_time":500,"protocol":"A",
 "write":{"send_0":["FEFEFEFE...33","33","zone0_DAY","zone0_MON","645_CR","16"],
          "read_0":["FEFEFEFE680000000000006894006416"]}}
```

## 字段级映射表

| iems_v3 | EdgeC 目标 | 映射规则 |
|---|---|---|
| `devs[].no` + `tag.name` | slot key | `"{no}.{point}"`，禁止重排或截断 |
| `data_type` | 槽位标量类型 | 见上表一一对应；`bits` → bitfield |
| `data_order` | 编解码端序 | 直接透传到 `modbus_codec` |
| `coefficient` | 缩放 | 读乘 / 写除，**W 时反向**，需单测 |
| `function_code` | FC | 1..4 直通 |
| `devs[].template` | injection 模板 ID | 一个 template 文件 = 一个模板 |
| `adapter[]` 数组 | 模板适用设备 | 用于选择模板 |

## 源证据

- `src/tag.h:86-102` 协议枚举；`:180-200` 点位与 proto 绑定
- `src/port_transf.c:936-1032` 寄存器解码、`:1248-1290` 编码写回
- `src/modbus_tcp_ser.c:330-368` 点表解析（6 列真实取值）
- `src/common.c:193-212` 类型表、`:323-346` 字节序表、`:362-388` 地址解析
- `src/adapter/pe_adapter.c:11-41`、`src/adapter/pcs/enjoy_pcs.c:12-58`

## 目标落点

`iems_driver_adapter.h`（`iems_tag_map_fn` / `iems_get_tag_poll_interval_ms`）+ `driver_manager.c` + `modbus_codec.h` / `dlt645_codec.h`。

## 验收标准

- [ ] 别名表覆盖现场点表全部点名（按 `(cabinet_id, 点名)` 比对 diff 为空）。
- [ ] 协议映射表直写数组：无重复原生 ID / `dense_idx`；`_Static_assert` 拦住 `slot` 越界。
- [ ] 命令分派 `switch` 覆盖协议命令 ID 全集（`-Wswitch-enum` 无警告）；**Modbus 不出现分派 switch**。
- [ ] `SLOTS_PER_DEVICE=512` 下 BMS 361 点全部有槽位，4 柜互不覆盖。
- [ ] `datahub_capacity=8192` 下 `slot < capacity` 静态断言通过。
- [ ] **静态表生成器**：改 manifest 后重新生成 `iems_slot_map_t[]` 并进版本库；引用不存在的 slot 时编译报错，不运行期静默错配。
- [ ] **快照单测**：任一策略可仅凭 `iems_snapshot_t` 单测，不需要 DataHub 与 I/O（ADR-001 核心收益）。
- [ ] 用 iems_v3 的真实 `device_config.json` + 模板文件直接导入 EdgeC，不改 C 代码即可完成注册。
- [ ] 选 6 个点位做逐点对照（bool/int/float/str 各至少 1，含 1 个 `coefficient≠1`、1 个 `data_order` 非 `AB`），读到值与 iems_v3 完全一致。
- [ ] 写路径：`coefficient=0.1` 的 float 点写 100 → 总线上出现原始值 1000，且码序正确。
- [ ] `pointInfo` 行只有 5 列时启动失败并报出具体行号（不得静默把系数当 0）。
- [ ] 新增一家 PCS 只改模板文件，二进制零改动。

## 风险

- 点位命名空间（`EMS.*`/`PCS.*`/`DIDO.*`）在北向点表里被现场主站引用，重命名等于现场返工。
- `adapter/*.c` 里除了寄存器映射还有**写序列**（先切模式再写功率），模板化会丢失，需单独用 injection 回调表达。

## 已知遗漏点

- **槽位上限是样例残留**：`tag_map_fn` 里 `device_id * 16 + offset` 的 16 是样例值，不改会静默装不下 BMS（361 点），表现为"点位一直不更新"且无告警。`datahub_capacity=1024` 也只够 64×16。
- **别名表/映射表是手写资产**：1500 行人工转换必然出错，必须配一次性转换脚本 + 抽样回读（读一个点与现场点表地址比对）；脚本不进构建。
- **协议常量散落**：`OI_*` 现在只在 `cmd/dcu/dcu_router.h`，多产品共用前需下沉到 `modules/edge_protocol`。
- **`dense_idx` 一旦发布不可重排**：重排等于历史数据与告警错位，必须纳入回归基线。
- **命名漂移**：同一物理量在 iems_v3 不同点表里可能叫法不同（`EMS.BmsLimited` vs `BmsLimited`），合并时以现场主站点表为准。

虚拟设备（BAU 聚合 15 点、7 种聚合方式）在 iems_v3 里是运行时注册进 UA 地址空间的真实节点，北向可像读真实设备一样读。EdgeC 槽位模型需静态声明或动态注册，见 [附录 J](https://github.com/cautonwong/EdgeC/issues/438) J.1.4。

## 开工前置

1. 找到 `METER_96j_MODBUS.json` 等模板文件的实际产出来源（仓库里没有）。
2. 导出 3 类设备的完整模板各一份作为格式基准。
3. 从 `adapter/*.c` 的 `set_*` 接口反查可写点位表（A.15）。

## Blocked by

None - can start immediately


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #422 [MIG-02] 南向采集通道与轮询调度迁移

## Parent

Reference: `iems_v3` `src/port_transf.c`、`src/proto_forward.c`、`config/port_config.json`、`config/proto_sys.json`；EdgeC `modules/edge_io/src/bus_orchestrator.c`、`driver_manager.c`。
数据格式见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.4 / A.11；协议枚举见 A.1。

## What to build

把「每通道一条采集线程 + 按 protocol_type 分派」迁移为 EdgeC 的总线编排 + 驱动轮询。

**只保留三条行为契约**（详见 [附录 O](https://github.com/cautonwong/EdgeC/issues/439)）：合并读、写优先、周期块优先于连续块。**不实现** `chunks_interv[]` / `chunks_nonstop[]` / `write_sem` / `wirte_list` / 512 块上限。
点位读回后的赋值与变化判定见 [附录 P](https://github.com/cautonwong/EdgeC/issues/439)（三态值、严格相等变化判定、首帧强制变化）。**超时/重试/离线/重连的五个阈值与判定链见 [附录 Q](https://github.com/cautonwong/EdgeC/issues/439)。通道占用/暂停握手（两段式：请求→当前帧结束后确认）见 [附录 R](https://github.com/cautonwong/EdgeC/issues/439) R.1。**

## 数据契约

### 通道 `port_config.json`

```json
{"dev_cfg":{
  "uart":{"attr":[{"name":"RS485_1","baud":9600,"data_bit":8,"stop_bit":1,"parity":"N"}]},
  "lan":{"attr":[{"name":"lan","type":"static","ip":"10.0.0.1","mask":"255.255.255.0"}]}}}
```
- `parity` ∈ `N/E/O`；485 口 8×9600-N-1 为现网默认
- 通道名 `RS485_1..8` 被 `device_config.json.channel` 引用

### 采集节拍 `proto_sys.json`

```json
{"sample_rate":60,"data_persistence":1,"history_rolling":48,"snapshoot_interval":15,"db_update_interval":60}
```
`sample_rate` 为**秒**，是整条通道的轮询周期（`ems/main.c:1288-1293`）。

### 协议类型（`tag.h:86-102`）

`NONE SCRIPT MODBUS_TCP MODBUS_RTU DLT645_2007 DLT645_1997 EMS UPS BMSER_BIN CAN OPCUA LC MODBUS_RTU_RCRC IEC104_CLIENT CUSTOM YDT1363_2014`

## 时序契约（必须复刻）

| 行为 | iems_v3 实现 | 迁移要求 |
|---|---|---|
| 通道内串行 | 一个通道一个 `prot_transf_loop` 线程 | 同一 `bus_id` 上的请求严格串行 |
| 写优先 | `channel_lock` 抢锁后写（`port_transf.c:1248`） | 写请求插到下一次读之前，最多等当前读完成 |
| 广播抄表 | DLT645 额外起 `NetGetDltTask`（`:6063-6072`） | 广播与点对点抄表并行，不互相阻塞 |
| 帧间隔 | `user_def` 里的 `frame_wgap=100`（ms） | 作为通道参数透传 |
| 设备离线 | 通道返回值 <0 触发 `net_get_modbus_task` 兜底（`:6052-6057`） | 离线判定与重入轮询要与旧版同阈值 |
| 轮询周期 | `sample_rate` 秒一轮 | 可热更新 |

## 源证据

- `src/port_transf.c:6029-6075` 分派 switch（MODBUS / DLT645 / 其它）
- `src/proto_forward.c:191-216` 每通道建线程、线程名 = 通道名
- `src/port_transf.c:1248-1290` 写路径 + 锁
- `src/ems/main.c:1054-1056` 采集初始化与配置加载

## 目标落点

`bus_orchestrator.c`（总线占用）+ `driver_manager.c` + `driver_modbus_rtu.c` / `driver_modbus_tcp.c` / `driver_dlt645.c` / `driver_can.c` + `io_executor_linux.c`。

## 验收标准

- [ ] 一条 485 挂 5 台设备（地址 1..5），写命令在 ≤1 个轮询周期内发出，且日志可见"写插队"。
- [ ] `sample_rate` 从 60 改 10 秒热生效，实测周期 10±1s。
- [ ] 拔掉设备 3：连续 N 次超时后标记离线；插回后 ≤2 个周期恢复在线。
- [ ] DLT645 广播抄表线程运行时，点对点抄表帧间隔无变化（对比实测）。
- [ ] 同总线同设备量下，一轮完整采集耗时相对 iems_v3 偏差 ≤20%。
- [ ] **合并读**：707 个输入寄存器在 60s 周期内抄完，帧数 ≤ 旧版 +10%（附录 O.5）。
- [ ] **写优先**：写命令从入队到上总线 ≤1 个事务时长。
- [ ] **`write_gap` 生效**：连续写同一设备的帧间隔 ≥ 配置值（抓包验证；缺失会导致厂商拒帧）。
- [ ] **重试阈值对齐**：MODBUS 连续错误 >5 次重开通道；DLT645 阈值 ×2（10 次）。
- [ ] **错误分流对齐**：非超时 IO 错误（拔串口）立即重开；超时累计 5 次才重开。
- [ ] **离线判定对齐**：最后一次成功读后 120s 置离线（**不是**按失败次数），一次成功读即刻恢复。
- [ ] 在线状态作为 quality 位可被告警订阅。
- [ ] **两段式暂停握手**：外部请求占用端口后，协议线程在当前帧结束后才让出（抓包无截断帧）；恢复后下一帧立刻继续（附录 R.1.1）。

## 风险

- EdgeC 单事件循环，任一驱动阻塞即全站卡死；所有 I/O 必须走异步 executor，禁止同步 poll 套接字/串口。
- 部分厂商要求"读后立即写"的固定序列，会被总线编排打断 → 需要"事务"粒度而不是"帧"粒度。

## Blocked by

- MIG-01


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #423 [MIG-03] 微网状态机迁移

## Parent

Reference: `iems_v3` `src/ems/microgridtopology.h`、`microgridtopology_ac.c`、`microgridtopology_dc.c`、`microgridtopology_hybrid.c`；EdgeC `cmd/iems/iems_microgrid_coordinator.h`。
枚举全文见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.5（`mode_microgrid`）；三拓扑（AC/DC/Hybrid）的状态行为函数与策略可用性差异见 [附录 H](https://github.com/cautonwong/EdgeC/issues/437) H.2；电池宏观态的迟滞判定见 [附录 G](https://github.com/cautonwong/EdgeC/issues/437) G.1。

## What to build

迁移微网主状态机。iems_v3 用「状态表 + 每状态三元组 `handover_detect / behaviour_func / init`」实现，EdgeC 必须重建为显式状态机（禁止退化成 if-else 链）。

## 数据契约

### 状态枚举（`microgridtopology.h:1085-1104`）

| 状态 | 值 | 语义 | 位图 `BIT_STATE_*` |
|---|---|---|---|
| `STATE_AWAIT` | 0 | 待机 | 1 |
| `STATE_CONNECT_GRID` | 1 | 市电并网 | 2 |
| `STATE_OFF_GRID` | 2 | 离网 | 3 |
| `STATE_CF_CONNECT_GRID` | 3 | 柴发并网 | 4 |
| `STATE_INIT` | 4 | 初始 | 5 |
| `STATE_ABNORMAL` | 5 | 异常 | 6 |
| `STATE_DEFAULT` | 6 | 默认 | 7 |

### 开关态 `SWB_STATE_E`（`:217-223`）

`SWB_STATE_OFF_GRID=0` / `SWB_STATE_GRID=1` / `SWB_STATE_CF_GRID=2` / `SWB_STATE_ABNORMAL=3`

### 电池宏观态 `_STATE_BATTERY`（`:174-180`）

`STATE_UK=-1` 未知 / `STATE_EMPTY=0` 放空 / `STATE_FULL=1` 满充 / `STATE_OR=2` 可充可放

### 状态项结构（`:1107-1123`，迁移后仍要保留三个钩子）

```c
struct STATE_INFO {
    RELEVANCE_STATE (*handover_detect)(RELEVANCE_STATE);   // 切换识别 + 退出处理
    int             (*behaviour_func)(RELEVANCE_STATE);    // 本状态周期行为
    RELEVANCE_STATE (*init)(RELEVANCE_STATE last, RELEVANCE_STATE self); // 进入初始化
    RELEVANCE_STATE state_self;
    int action_step_idx;        // 分步执行索引
};
```

### 拓扑选择 `system_cfg.json`

`mode_microgrid` → `MODE_MICROGRID_DC` / `_AC` / `_HYBRID`，分发在 `micro_dev_model.c:6757-6762`。

## 源证据

- `microgridtopology.h:1085-1123`、`:217-223`、`:174-180`
- `microgridtopology_ac.c:915-1050`（状态机初始化与动作索引推进）
- `microgridtopology_ac.c:2412-2457`（并网态策略分派）
- `microgridtopology_dc.c:1734`、`microgridtopology_hybrid.c:688`（各自线程入口）
- `micro_dev_model.c:6742-6772` `MicrogridtopologyIni`

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `current_stat_t.ac_state.major_state` | `iems_grid_sm_t.state`，投影到 DataHub `EMS.EMS_CURRENT_STATE` |
| `current_stat_t.last_state` | `iems_grid_sm_t.prev_state`，随每次转换写审计 |
| `action_step_idx` | `iems_grid_sm_t.init_step`，允许跨周期 |
| `state[i].behaviour_func` | 每状态一个 handler 函数指针表 |
| `swb_state` | 独立字段，参与转换条件但不独立成状态 |
| `battery_sta` | 输入量，参与"能否充放"门控 |

## 验收标准

- [ ] 7 状态 × 合法转换表全部实现；非法转换被拒绝并记 `state_rejected` 事件。
- [ ] 电池宏观态迟滞：按附录 G.1 的 8 个 SOC 点表驱动，状态序列与旧版一致。
- [ ] DC 拓扑下 `choose_func = CHARGING_PILES / DYNAMIC_DEMAND` 时行为与旧版一致（不动作、不报错）。
- [ ] 时段切换时执行复位序列（`pcs_limit_reset` + 防逆流窗口清空 + `pcs_stop` + `mppt_stop`）。
- [ ] 进入动作可分步（一个状态可跨 ≥2 个控制周期完成初始化），`init_step` 可观测。
- [ ] 并网→离网→柴发并网→并网 全链路演练通过，PCS 模式切换序列与 iems_v3 一致。
- [ ] `battery_sta = EMPTY` 时禁止放电、`FULL` 时禁止充电（与 B.1 一致）。
- [ ] AC/DC/HYBRID 三种拓扑可配置选择，策略代码同一份。

## 风险

- 旧代码把"状态归属"和"策略执行"耦合（并网态里直接调策略）。迁移必须先拆开，否则 MIG-04 返工。
- 离网/柴发现场样本少，规则来自代码推演，需现场补验证。

## Blocked by

- MIG-01、MIG-02


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #424 [MIG-04] 六套运行策略迁移

## Parent

Reference: `iems_v3` `src/ems/strategy/**`、`microgridtopology_ac.c:2412-2457`、`config/calendar_config`；EdgeC `cmd/iems/iems_microgrid_coordinator.h`。
算法原文见 [附录 B](https://github.com/cautonwong/EdgeC/issues/437) B.4 / B.5 / B.6；策略输出到设备的 5 道关卡见 [附录 D](https://github.com/cautonwong/EdgeC/issues/437)；削峰填谷 P1/P2/P3 公式、K1/K2/K3 分摊、P1 滤波器、充电桩 9 个常量与三态机见 [附录 F](https://github.com/cautonwong/EdgeC/issues/437)；策略消费的 100+ 参数点位映射见 [附录 I](https://github.com/cautonwong/EdgeC/issues/438) I.1。

## What to build

迁移 6 套运行策略 + 选择规则 + 备电短路优先。EdgeC 现有 `TOU_ACTION_STANDBY/CHARGE/DISCHARGE` 只覆盖削峰填谷的一部分。

## 策略清单与判据

| # | 策略 | 枚举 | 触发/输入 | 输出 | 源文件 |
|---|---|---|---|---|---|
| 1 | 削峰填谷 | `STRATAGY_TYPE_PERIOD_CTRL` | 计划表 `plan_statu` ∈ 峰/平/谷 | PCS+PV 目标功率 | `microgridtopology_ac.c:2277-2315` |
| 2 | 变压器增容（固定需量） | `STRATAGY_TYPE_DEMAND_FIXED` | 月度需量门限 12 段 | 削峰功率 | `strategy_demand_fixed.c` |
| 3 | 光伏消纳 | `STRATAGY_TYPE_PV_STORAGE` | 光伏余量 | PV/PCS | `microgridtopology_ac.c:2318` |
| 4 | 应急备电 | `STRATAGY_TYPE_STANDBY` | 备电 SOC | 保留容量 | `microgridtopology_ac.c:2334` |
| 5 | 充电桩协同 | `STRATAGY_TYPE_CHARGING_PILES` | 桩负荷 | 储能削峰 | `strategy_chargingpile.c:819` |
| 6 | 动态需量 | `STRATAGY_TYPE_DYNAMIC_DEMAND` | 窗口平均需量 | 削峰功率 | `strategy_demand_ctrl.c:1984` |
| P | 备电 SOC 保持 | （短路优先，非 `choose_func`） | `EnSocKeepMode` | 补电功率 | `strategy_sockeep.c` |

## 数据契约

### 策略参数 `ems_cfg.json`（策略直接消费）

| 字段 | 策略 | 用途 |
|---|---|---|
| `Pmlmax` | 1/3/6 | 并网最大功率，防逆流上限 |
| `SOCmax` / `SOCmin` | 全 | 充放边界 |
| `EnProtectDOD` | 全 | 是否启用 SOC 比例限幅（B.1） |
| `EnBmsAlarm` | 全 | BMS 告警是否参与控制 |
| `cab_power` / `Pset` / `Adjpreriod` | 1/2 | 柜功率、设定值、调整周期 |
| `EnSocKeepMode` / `SocKeepActiveSOC` / `SocKeepMargin` / `SocKeepChargePower` | P | 备电参数 |
| `SetPcsPowerFactor` / `EnPcsRpComp` | 1 | 无功/PF |

### 需量参数（点位，非文件）

`DEMAND_MARGIN_POWER`（余量，clamp 5..target）、`DEMAND_CHARGE_ENABLE`（允许充电）、`DemandThreshold1..12`（12 个月门限，见 A.1 点表）、`DemandPeriodStartHour/Min`（窗口锚点）、`GRID_DEMAND_VALUE`（上窗口需量）。

### 常量（`strategy_demand_ctrl.c:18-25`）

`DEMAND_ADJUST_RATIO=1.0`、`DEMAND_TARGET_MARGIN=1.0`、`DEMAND_OVER_ADJUST_ENABLE=1`、窗口默认 15min。

## 源证据

- `microgridtopology_ac.c:2412-2457` 策略分发 switch 与备电短路
- `microgridtopology_ac.c:2277-2315` 削峰填谷三时段
- `microgridtopology_ac.c:2318` 光伏消纳、`:2334` 应急备电
- `strategy_demand_ctrl.c:1984-2037` 动态需量主流程、`:1731-1900` 目标功率
- `strategy_chargingpile.c:819` 充电桩协同
- `strategy_sockeep.c` / `strategy_period_ctrl.h:10-13`（PID KP=0.3 KI=0.4）
- `strategy_basic.h:26-42` 柜级禁充/禁放位与效率 0.92

## 字段级映射（策略 → EdgeC）

| iems_v3 | EdgeC 落点 |
|---|---|
| `microgrid_ctrl.choose_func` | `iems_strategy_ctx.active` |
| `microgrid_ctrl.plan_statu` | `iems_tou_action_t`（峰→DISCHARGE，谷→CHARGE，平→STANDBY） |
| `microgrid_ctrl.DemandCtrlMode` | `iems_demand_mode_t {MANUAL, AUTO, STABLE}`（0/1/2） |
| `get_sockeep_status()` | `iems_strategy_ctx.sockeep_active`，短路在所有策略之前 |
| `accord_soc_cal_supportpower()` | `iems_bms_cluster_engine` 的可充放能力输出 |

## 验收标准

- [ ] 6 套策略各自可用表驱动单测：输入（快照 + 计划 + 参数）→ 输出目标功率。
- [ ] 备电短路：`EnSocKeepMode=1` 且 SOC < 触发值时，6 套策略全部让位（单测断言）。
- [ ] 削峰填谷三时段行为与 B.5 表一致（峰:PV→负载→储能→市电；平:禁用市电充电；谷:按计划功率充）。
- [ ] 动态需量与附录 B.4.1 公式逐项对齐，窗口末尾处理单独有用例。
- [ ] 策略切换时功率爬坡受 `iems_multi_pcs_dispatcher` 限速，不产生阶跃。
- [ ] 与 iems_v3 同输入下目标功率偏差 ≤1%。

## 风险

- `strategy_demand_ctrl.c` 2057 行与 `micro_dev_model.c` 功率分配强耦合，直接搬会带出全局变量；只能按"纯函数 + 上下文结构体"重写。
- 充电桩策略若复用 EdgeC `cmd/evse`，需先确认两套桩控制不会同时下命令。

## Blocked by

- MIG-03、MIG-08


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #425 [MIG-05] PCS 运行状态层迁移

## Parent

Reference: `iems_v3` `src/ems/bess/pcs_ctrl/**`；EdgeC `cmd/iems/iems_pcs_controller.h`、`iems_multi_pcs_dispatcher.h`。
优先级表见 [附录 B](https://github.com/cautonwong/EdgeC/issues/437) B.7。

## What to build

在 EdgeC 的 PCS 控制器之上补"运行状态层"。EdgeC 现只有模式（PQ/VSG/黑启动）+ PQ 执行，缺故障/低 SOC 的优先级抢占。

## 数据契约

### 状态与优先级（`pcs_state.h:9-33`）

| 状态 | priority | 触发事件 | 行为要点 |
|---|---|---|---|
| `SYS_ERR` | 0 | `PCS_EVENT_SYS_ERR` | 停机 + 断开 |
| `FAULT` | 20 | `PCS_EVENT_FAULT` | 停机 |
| `LOW_SOC` | 50 | `PCS_EVENT_LOW_SOC` | 用 `low_soc_power` 限功率，`low_soc_enable` 控制开关 |
| `NORMAL` | 99 | `PCS_EVENT_NORMAL` | 正常跟设定点 |

### 状态虚表（`pcs_state.h:22-32`）

```c
int  (*power_on)(state, ctrl);  int (*power_off)(state, ctrl);
void (*set_power)(state, ctrl, float power);
int  (*set_connect)(state, ctrl, int mode);
```
控制对象另有 `trigger_event(ctrl, event, is_active)`（`pcs_ctrl.h:26`）。

### 相关参数

`low_soc_power`（float, kW）、`low_soc_enable`（bool）；低 SOC 门限来自 `SOCmin` + 回差（B.1/B.2 的 `SOCminReturnDiff`）。

## 源证据

- `bess/pcs_ctrl/pcs_ctrl.h:1-30`、`pcs_state.h:9-33`
- `bess/pcs_ctrl/pcs_{normal,low_soc,fault,sys_err}_state.c` 各自 `set_power` 实现
- `micro_dev_model.c:1762-1811`（SOC → 充放限幅，状态层的输入）

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `Pcs_ctrl_t.current_state` | `iems_pcs_ctrl_t.state` |
| `state->priority` | 抢占比较键（数值越小越优先） |
| `low_soc_power` / `low_soc_enable` | `iems_pcs_ctrl_t.low_soc_*` |
| `trigger_event(...)` | `iems_pcs_raise_event(pcs, ev)` |
| 故障源 | 来自 MIG-09 告警等级 + MIG-14 自诊断 |

## 验收标准

- [ ] 4 状态 + 优先级抢占：NORMAL 运行中注入 FAULT，同一控制周期内即进入 FAULT 行为。
- [ ] FAULT 恢复后回 NORMAL 有回差，不抖动（给出回差秒数）。
- [ ] LOW_SOC 门限可配，进入/退出用不同门限。
- [ ] 状态变化作为领域事件广播（含 from/to/触发原因）。
- [ ] 多 PCS 场景下每台 PCS 独立状态，总调度仍由 `iems_multi_pcs_dispatcher` 收口。

## 风险

- 各厂商 PCS 停机序列不同（`adapter/pcs/*_pcs.c`），状态层只做决策，序列必须由 MIG-01 的模板承载。

## Blocked by

- MIG-01、MIG-03


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #426 [MIG-06] 防逆流/需量/过载安全闭环迁移

## Parent

Reference: `iems_v3` `micro_dev_model.c:1816-2057`（防逆流）、`:1665-1811`（SOC 限幅/归中）、`deviceLayer.c:463-555`；EdgeC `iems_microgrid_coordinator.h`（PID 防逆流雏形）。
**公式全文见 [附录 B](https://github.com/cautonwong/EdgeC/issues/437) B.1 / B.2 / B.3；限幅→分配→节流全链路见 [附录 D](https://github.com/cautonwong/EdgeC/issues/437)。**

## What to build

迁移三组安全闭环。EdgeC 现有 PID 死区实现只等价于 iems_v3 的一小部分，以下必须逐条复刻：

1. SOC 比例限幅（B.1）
2. SOC 归中（B.2）
3. 防逆流 10 点窗口算法（B.3）
4. 防过载 / 需量门限缓冲（`deviceLayer.c:463-555`）

## 数据契约

### 参数

| 名称 | 来源 | 默认 | 说明 |
|---|---|---|---|
| `anti_reflux` 防逆流余量 | 点位 `20731` / `EMS` 参数 | — | 单位 kW |
| `filter` 滤波带宽 | `deviceLayer.c:520` 滑动窗口配置 | — | kW，小偏差不动作 |
| `pcs_max_output` / `pcs_min_output` | 由 SOC 限幅算出 | — | kW，符号：放电正 |
| `SOCmaxReturnDiff` / `SOCminReturnDiff` | `microgrid_ctrl` | — | % |
| `DEF_OVERLOAD_VALUE` | `strategy_basic.h:39` | `-6e6` | 防过载默认值 |
| `DEF_ANTIFLUX_VALUE` | `strategy_basic.h:40` | `6e6` | 防逆流默认值 |
| `WINDOW_SIZE` | `micro_dev_model.c:1823` | `10`（硬编码） | 窗口点数 |

### 关键公式（复述）

- 限幅：`pcs_discharge = |out| × (SOC − SOCmin) / SOCminReturnDiff`（仅当 `SOCmin < SOC ≤ SOCmin+SOCminReturnDiff`）
- 防逆流：`期望功率 = min(窗口) − anti_reflux + PCS实际输出`
- 触发：`arr[cnt] < 0`（已逆流）或 `cnt_min ≥ 3` 或 `cnt_max == 10` 或窗口超时 10s
- 调整后空转：`anti_reflux_cnt < 4` 时不再算平衡点

## 源证据

- `micro_dev_model.c:1665-1750` `homingAlgorithmSOC`
- `micro_dev_model.c:1762-1811` `BMS_protect_to_ctrl_PCS`
- `micro_dev_model.c:1816-2057` `antiReflux`（含 `:1823` 窗口常量）
- `micro_dev_model.c:2059` / `:2305` / `:2496` 三个同族变体
- `deviceLayer.c:463-555` 余量/窗口/需量缓冲
- `strategy_basic.h:39-42` 默认阈值与效率 0.92

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `antiReflux()` 静态状态 | `iems_anti_reflux_t` 显式结构（禁止函数内 static） |
| `arr[10]` | `iems_anti_reflux_t.window[10]` + `cnt` |
| `min` / `pcs_power` / `pcs_output_last` | 同名结构体字段 |
| PID 段（EdgeC 已有） | 保留，但需与窗口算法二选一由配置决定 |

## 验收标准

- [ ] 窗口算法表驱动单测：用附录 B.3 的数值示例（40/5/40 → 75；逆流 −2 → 33）作固定用例。
- [ ] 三次采样逆流（`arr[cnt]<0`）必须当拍触发，不允许等窗口满。
- [ ] 调整后 3 拍内不再重算平衡点（`anti_reflux_cnt` 行为可观测）。
- [ ] SOC=8、SOCmin=5、回差=5 时放电限幅 = 0.6×额定（单测精确到 1e-6）。
- [ ] 归中算法保留 `RTM_min_SOC = soc_max − diff` 的原始语义（不得"修正"）。
- [ ] 关口录波回放：新旧功率轨迹偏差 ≤5%，且全程无反向倒送。

## 风险

- 函数内 static 状态保证"单实例"；迁移到结构体后若多柜各自实例，行为会与旧版不同（旧版是全局单例）→ 需明确：全站一个实例，按柜拆分在分配层做。
- `antiReflux_v1` 等三个变体的差异未完全摸清（`EMS_CFG_AF_ENUM`），开工前置：确认现场启用哪一个。

## 开工前置

1. 确认现场实际调用的防逆流变体（`antiReflux` / `_v1` / `xl_` / `xl_LV_`）。
2. 打开 `antiReflux.log` 与 `micro.log` 采集一段现场录波作为回归基准。

## Blocked by

- MIG-03、MIG-04


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #427 [MIG-07] 能量流向核算与电量计量迁移

## Parent

Reference: `iems_v3` `src/ems/energy_allocate.h`、`src/ems/n_store_elecEnergy.{c,h}`、`src/ems/energy_flow_account.c`；EdgeC 无对应实现。
口径见 [附录 B](https://github.com/cautonwong/EdgeC/issues/437) B.8；混合逆变器的功率路径与 AC 路径的差异见 [附录 G](https://github.com/cautonwong/EdgeC/issues/437) G.4；虚拟 BAU 的 15 个点位与 7 种聚合方式见 [附录 J](https://github.com/cautonwong/EdgeC/issues/438) J.1（多簇电量合成口径依赖于此）。

## What to build

迁移能量流向核算与 17 项电量计量。

## 数据契约

### 累计量字段表（`n_store_elecEnergy.h:12-33`，单位 kWh）

| 字段 | 语义 | 符号约定 |
|---|---|---|
| `grid_opEnergy` | 电网侧正向有功（受电） | ≥0 |
| `grid_fpEnergy` | 电网侧反向有功（倒送） | ≥0 |
| `pv_opEnergy` | 光伏发电量 | ≥0 |
| `dg_opEnergy` | 柴发发电量 | ≥0 |
| `bess_opEnergy` | 储能放电量 | ≥0 |
| `bess_fpEnergy` | 储能充电量 | ≥0 |
| `charge_Energy` | 充电桩用电量 | ≥0 |
| `load_Energy` | 负载用电量 | ≥0 |
| `other_loadEnergy` | 其它负载 | ≥0 |
| `hybrid_ACInEnergy` / `hybrid_ACOutEnergy` | 混合逆变器交流进/出 | ≥0 |
| `hybrid_PVGenEnergy` | 混逆 PV 发电 | ≥0 |
| `hybrid_BessChEnergy` / `hybrid_BessDischEnergy` | 混逆电池充/放 | ≥0 |
| `hybrid_LoadEnergy` | 混逆负载 | ≥0 |

每条记录带 `long time`（秒级时间戳）。

### 流向结构（`energy_allocate.h:4-40`）

```c
PvEnergyAllocate   { toLoadEnergy; toBessFpEnergy; toGridOpEnergy; }
GridEnergyAllocate { toLoadEnergy; toBessEnergy; }
BessEnergyAllocate { toLoadEnergy; toGridOpEnergy; }
dgEnergyAllocate   { toLoadEnergy; toBessEnergy; }
DevEnergyAllocate  { long time; pvEnergy; gridEnergy; bessEnergy; dgEnergy; }
```

守恒：每个源的三个去向之和 = 源总能量（允许损耗，见风险）。

## 源证据

- `energy_allocate.h:4-40`
- `n_store_elecEnergy.h:12-33`、`.c:165`（`store_elecEnergy_thread`）、`.c:498`（`energy_allocate_thread`）
- `ems/main.c:194-195` 初始化调用点
- `energy_flow_account.c`（流向计算实现）

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `MeterElecEnergy` | `iems_energy_t`（内部 double，对外 float） |
| `DevEnergyAllocate` | `iems_energy_flow_t`，每周期一条快照 |
| 线程 `store_elecEnergy_thread` | StreamEngine sink stage 或 `iems_node_step` 内定时任务 |
| 落库 | `modules/edge_infra/sqlite_service.h` |

## 验收标准

- [ ] 17 个累计量全部实现，字段名与顺序与旧版一致（便于对账脚本复用）。
- [ ] 流向守恒：单周期 |Σ源 − Σ去向 − 损耗| ≤ 0.5%，损耗按 `BESS_EFFICIENCY=0.92`（`strategy_basic.h:38`）单列。
- [ ] 跨零点、重启、断网后累计量不丢不重（与 MIG-13 联动，用注入断电测试）。
- [ ] 与现场电表对账：日电量误差 ≤1%，月电量 ≤0.5%。
- [ ] 混合逆变器 5 项独立量不与通用量重复计入总量。

## 风险

- iems_v3 用 `float` 累加，长跑有精度损失。EdgeC 内部用 double 会让"逐位一致"验收失败 → 验收口径改成"允许偏差 + 长期不回退"。
- 损耗口径未在代码中显式建模（只有 0.92 常数），迁移需与业主确认损耗如何入账。

## 开工前置

从现网导出一份 `opc-history.db` 的电量记录，作为新旧对账基准。

## Blocked by

- MIG-01、MIG-03


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #428 [MIG-08] 分时计划表与日历迁移

## Parent

Reference: `iems_v3` `src/ems/strategy/base/calendar_config.{c,h}`（1922 行）、`emsctrlProc.c:300-326`、`config/price.json`；EdgeC `iems_tou_planner_t`。
枚举见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.7 / A.12。

## What to build

把 EdgeC 的 24 槽位简化计划表升级为 iems_v3 的多模式 + 延迟 + 云端源计划体系。

报文与落盘格式见 [附录 C](https://github.com/cautonwong/EdgeC/issues/436) C.3 / C.4 / C.5；**两套解析器与两种键名（camelCase 文件 / PascalCase 云端）**、`Schedule` 7 天应答格式、北向计划优先级见 [附录 M](https://github.com/cautonwong/EdgeC/issues/439) M.3。

## 数据契约

### 计划表文件（真实结构，`jsonct.c:786-859` 反推）

```json
[ {"Date":"2025-06-01","socUp":95,"socLow":10,
   "schedule":[{"startTime":"8:0","endTime":"11:30","power":50},
               {"startTime":"13:0","endTime":"17:0","power":-40}]} ]
```

| 字段 | 约束 |
|---|---|
| 顶层数组 | ≤ `MAX_DAY_YEAR = 366`，一天一条 |
| `Date` | `YYYY-MM-DD`，`sscanf("%d-%d-%d")` 失败整包作废 |
| `socUp` / `socLow` | int，当天全局；缺省 -1（不限） |
| `schedule` | ≤ `NUM_TOU_SEG_MAX = 10` 段/天 |
| `startTime`/`endTime` | `"H:M"` |
| `power` | int，正=放电 负=充电 |

被代码强制的默认（源文件里没有）：`RePower = 0`、每段 `SocUp/SocLower = -1`（`jsonct.c:851-853`）。

落盘路径：`/app/config/strategy_plan.json`（全年）、`remote_tou_period_config.json`（远端 TOU）、`remote_demand_period_config.json`（远端需量）。

### 云端下发帧（`ems_upgrade.c:1349-1425`）

```
[4 字节大端：解压后长度][LZ4 压缩的 JSON]
```
主题 `/v1/iems/did/down/newStTou`；成功回 `{"result":"0"}` 到 `/v1/iems/did/up/strategy`；`emms2_write_operation_enabled()` 为假时回 `-2` 且不落盘。

### 需量窗口（`jsonct.c:694-712`）

`NUM_DEMAND_MAX = 1` —— **只支持一个需量窗口**，命中判定左开右闭 `start < now ≤ end`，未命中返回 -1（调用方按待机 0 功率处理）。

### 时段条目结构（`calendar_config.h:43-53`）

```c
typedef struct { int mode; /* + 功率/起止时间等字段，见 .c 解析 */ } ControlInfo;
```

时段时间粒度为 **分钟**，字段组合（来自查询接口族）：

| 查询接口 | 返回 |
|---|---|
| `ems_get_current_cfg_plan(&mode, &power)` | 当前时段模式 + 目标功率 |
| `ems_get_current_cfg_mode(&mode)` | 当前模式 |
| `ems_get_current_cfg_time(&sh,&sm,&ss,&eh,&em,&es)` | 当前时段起止 |
| `ems_get_cfg_time_by_mode(mode, ...)` | 按模式反查时段 |
| `ems_get_mode_str(mode)` | 模式名（日志用） |
| `ems_period_with_delay_check(check_type, value[], &power, delay_type)` | 带延迟的时段命中判定 |

### 模式枚举（A.12）

`MODE_IDLE=0` / `MODE_DEMAND_CTRL=1` / `MODE_DEMAND_TOU=2` / `MODE_TOU=3`

### 延迟类型（A.12）

`NONE=0` / `START=1` / `END=2` / `BOTH=3`

### 电价（`price.json`）

按月分组 `[{month:[1,2,3], top, peak, flat, valley}]`，单位 元/kWh。与 `rate_fig.json` 的时段位图共同决定分时策略输入。

### 刷新驱动

| 触发 | 周期 | 代码 |
|---|---|---|
| `update_calendar_cfg(source, flush_flag)` | 1 秒 | `ems/main.c:218` |
| `all_plan_task` 按天重载计划文件 | 每日 | `emsctrlProc.c:300-314`，置 `g_reflush_all_plan` |
| 云端刷新 | 事件 | `UPDATE_STATE_UPDATING/SUCCESS/FAIL` 状态机 |

## 源证据

- `calendar_config.h:18-62`（模式、更新状态、延迟、接口族）
- `emsctrlProc.c:300-326`（按天刷新 + `all_plan_init` 建线程）
- `ems/main.c:218`（1 秒调用）

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `ControlInfo.mode` | `iems_tou_schedule_slot_t.action`（需扩展为 4 值模式） |
| 时段起止 (h,m,s) | `start_hour/start_minute/end_hour/end_minute`（秒需保留） |
| 延迟类型 | 新增 `delay_type` + `delay_sec` |
| `CALENDAR_UPDATE_STATE` | `iems_plan_source_state_t` |
| `plan_statu`（峰/平/谷） | `iems_tou_action_t` |

## 验收标准

- [ ] 一天内任意时段可同时携带 `mode + power + delay`，字段全部持久化。
- [ ] 6 个查询接口等价实现（含按模式反查时段），单测覆盖跨零点。
- [ ] 延迟生效期间保持上一时段功率，功率无阶跃（采样验证）。
- [ ] 云端覆盖本地时写入审计日志（来源、时间、旧值、新值）。
- [ ] 按天刷新在跨天 00:00 后 ≤5 秒内生效。
- [ ] `price.json` 的月度四段电价被正确折算到时段（给出 3 个月的换算表）。
- [ ] 两套解析器分别验收：本地 camelCase 文件 + 云端 PascalCase 下发，互不串字段。
- [ ] 计划来源优先级：北向通道计划 > 本地文件（附录 M.2.2）。

## 风险

- 各客户对"平段"的业务解释不同（有的当充电段），迁移保留 `mode` 原值，不做语义归一。
- 格式已从解析器反推（C.4），但仍需导出 2 份真实计划文件核对边界（如跨零点、>10 段）。

## Blocked by

- MIG-04


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #429 [MIG-09] 告警引擎与自动控制规则迁移

## Parent

Reference: `iems_v3` `src/alarm_control/**`、`config/automatic_control.json`；EdgeC 无 IEMS 告警引擎（`cmd/dcu/dcu_soe_event_engine` 是 DCU 语义，不可直接复用）。
格式见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.9 / A.14。

## What to build

告警引擎 + 自动控制规则执行器。

**架构先决认知（见 [附录 K](https://github.com/cautonwong/EdgeC/issues/438)）**：
- **判定规则在 C 代码里**（`alarm_define.c:9-115` 的 `alarm_config_list[]`，15 类型 / 66 条，编译期固定）
- **文案在 JSON 里**（`alarminfo/{zh_CN,en_US}/alarm_def.json`，16 vendor_model / 3821 条）
- **两者用 `alarmCode`（+ `reasonCode`）关联**——`20004` 这种码被 20+ 条规则复用，必须 `alarmCode+reasonCode` 才唯一

## 规则表事实（不要按 JSON 建规则引擎）

| 项 | 值 |
|---|---|
| 规则表位置 | `alarm_define.c:9-115`，`alarm_config_list[]` |
| 设备类型 | 15（EMS/LC/METER/AC/OTHERS/TMS/AIRECOND/DIDO/LIQUID_COOL/HUMITURE/BMS/PCS/PV/MPPT/UPS） |
| 规则条数 | 66 |
| 单类型上限 | `DEV_DEFINE_ALARM_NUM = 32` |
| 从柜实例化 | `$DEV_NO.` 前缀运行时替换 |
| 条件枚举 | `GT/GE/EQ/LT/LE` = 0..4 |
| 告警码段 | `10000` 通讯 / `20000` 业务 |

## 数据契约

### 文案库 `alarminfo/{zh_CN,en_US}/alarm_def.json`（**仓库内有，可直接开工**）

实测 3.17 MB，**16 个 vendor_model / 3821 条告警**，结构见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.14：

```json
{"lang":"zh_CN","vendor_models":[{"type":"EMS","vendor":"Livoltek","model":"EMS",
  "tags":[{"tag":"Online","alarmCode":10000,"alarmInfo":"EMS控制器通讯故障",
           "categoryDisplay":"通讯","severityDisplay":"严重","entityTypeDisplay":"EMS控制器",
           "reasonCode":0,"reason":"EMS控制器通讯故障","additionalInfo":"",
           "additionalInfoParas":"","solution":"排查现场网络,或者4G流量超上限"}]}]}
```

- 告警条目 **11 字段**：`tag / alarmCode / alarmInfo / categoryDisplay / severityDisplay / entityTypeDisplay / reasonCode / reason / additionalInfo / additionalInfoParas / solution`
- `alarmCode` 按段编号：`10000` 段=通讯、`20000` 段=业务
- `additionalInfo` 是**文案模板**，`%s` 由运行值填充（例：`设定功率%skw,当前电网功率%skw`）
- `tag` 与点表同命名空间；`NULL1/NULL2` 为无绑定占位
- 生成工具：`tools/alarm_excel_to_json.py`

运行时内存模型（装载后）：`alarm_define.h:83-190`。规模上限（`alarm_define.h:38-45`）：

| 常量 | 值 | 含义 |
|---|---|---|
| `ALARM_CHILD_NUM_MAX` | 512 | 单条告警最多子条件（PCS 现有 361） |
| `ALARM_CHILD_CONDS_NUM_MAX` | 16 | 每个子条件最多判定项 |
| `ALARM_CONDS_CB_NUM` | 100 | 条件变更回调上限 |
| `ALARM_RAISE` / `ALARM_RECOVERY` | 1 / 0 | 触发 / 恢复 |

告警状态字段（`alarm_real_t` / `alarm_tag_t`，`:124-190`）：告警码、等级、来源点位、当前值、触发时间、恢复时间、是否已上报。

屏蔽清单：`/app/config/emms2_alarm_disable_list.json`（按告警码）。

> 告警定义文件已在仓库，**不需要向现网导出**；仍缺的只有现场生成的屏蔽清单 `emms2_alarm_disable_list.json`。

### 自动控制规则 `automatic_control.json`

```json
[{"name":"EMS.IoProtect","reset":1,"resetValue":0,
  "conditionInfo":[{"actVal":1,"conditionList":[
    {"mode":0,"and_list":[
      {"name":"DIDO.DI3","condition":"=","value":1},
      {"name":"EMS.EnIoProtect","condition":"=","value":1}]}]}]}]
```

语义：顶层 OR → `conditionList` 内 OR → `and_list` 内 AND；成立写入 `actVal` 到 `name`；`reset=1` 且不成立写 `resetValue`。

## 源证据

- `alarm_define.h:15-16`（文件路径）、`:38-45`（规模与 RAISE/RECOVERY）、`:83-190`（结构体族）
- `alarm_control.c:43-68` 初始化（队列/库/哈希表/容灾恢复/屏蔽清单）
- `alarm_control.c:400-423` 告警线程 `alarm_event_task`
- `alarm_database.c:249` `flush_alarm_db_to_database`
- `automatic_control.json`（规则样例）

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `alarm_info_t` 定义项 | `iems_alarm_def_t`（码、等级、条件树、文案 key） |
| `alarm_condition_t` | `iems_alarm_cond_t`（or_list → and_list 两层） |
| `alarm_real_t` | `iems_alarm_state_t`（落 sqlite `alarm_real` 表） |
| `alarm_forbidden_t` | 屏蔽表，支持热更新 |
| `alarm_event_task` | `iems_node_step` 内判定 + 领域事件广播 |
| `automatic_control.json` | 复用同一条件树引擎，输出写点位而不是发告警 |

## 验收标准

- [ ] **66 条内置规则**逐条：构造点位值 → 断言 `(alarmCode, reasonCode)` 与 raise/recovery 正确。
- [ ] `$DEV_NO.` 实例化：LC1/LC2 各自独立告警，不串号。
- [ ] `20004` 复用码按 `reasonCode` 区分（覆盖 5/8/10/11~20）。
- [ ] `alarminfo/zh_CN/alarm_def.json` 直接导入不报错：**16 个 vendor_model / 3821 条**逐条 diff 为空。
- [ ] `additionalInfo` 的 `%s` 模板能正确渲染（至少覆盖 EMS 的 140 条）。
- [ ] 512 × 16 规模下单周期判定耗时实测（目标 ≤20ms/周期，给出实测值）。
- [ ] 触发/恢复时序与旧版一致：**1 秒巡检、无防抖**、条件成立即 raise、下一拍不成立即 recovery（旧版无防抖窗口，见附录 K.9）。若 EdgeC 要加防抖，作为显式增强并单列差异。
- [ ] 去重键 = `alarmCode + reasonCode + tag` 三键（附录 K.9）。
- [ ] 重启后未恢复告警完整还原（数量、时间戳、当前值一致）。
- [ ] 屏蔽清单格式 `{"forbidden":[...]}`，**只按 alarmCode 屏蔽**（不能按 reasonCode），热更新后 1 个周期内生效。
- [ ] 自动控制规则跑通至少 1 条现网规则（如 `EMS.IoProtect` 由 DI3/DI4 + 使能位驱动）。
- [ ] 告警变更为领域事件，北向可订阅。

## 风险

- **规则与文案分离**：C 表改了码、JSON 没改文案 → 现场显示空告警。必须有"码集合一致性检查"（C 表产生的所有 `alarmCode+reasonCode` 都能在 JSON 里查到）。
- 两条规则同时写同一点位时的优先级未在代码中定义 → 需与业务确认，迁移时显式排序。
- 仓库 `tag_addr_map.json` 只有 189 点（样例），无法据此验证全部告警绑定，见附录 K.5。
- **码表与文案库不同步**：实测 10 条规则查不到文案（附录 K.13），迁移前必须补齐或定兜底文案。
- 屏蔽粒度只有 alarmCode：现场屏蔽 `20004` 会连带屏蔽 20+ 条业务告警。

## 开工前置

1. ~~导出 `alarm_def.json`~~ —— 已完成，直接读 `alarminfo/zh_CN/alarm_def.json`；规则表在 `alarm_define.c`。
2. 导出屏蔽清单 `emms2_alarm_disable_list.json` 样本（现场生成）。
3. 确认 `additionalInfo` 的 `%s` 占位顺序与取值来源（逐条对照 `alarm_define.h` 的 `additionalInfoParas`）。
4. 确认 `alarmCode` 段位规则是否与云平台共用。
5. **补 10 条缺失文案**（附录 K.13 实测）：`alarmCode` `10020`（通道锁）、`20023`（CPU）、`20024`（MEM）、`20025`（磁盘），以及 `20004` 的 reasonCode `15..20`（用户停充/停放三档）、`20004/0`（LC 系统异常）。

## Blocked by

- MIG-01


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #430 [MIG-10] LC 多柜主从协同迁移

## Parent

Reference: `iems_v3` `src/ems/lc.c`、`src/ems/slave_ems.c`、`src/cc_lc_com/**`、`src/frpc_proxy/**`、`config/ems_lc_list.json`、`config/dev_group_cfg.json`；EdgeC 无对应实现。
设备清单与点位命名规则见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.3 / A.5；**多柜发现是周期广播帧而非连接建立**（`write_self_pcs_val_and_k3` / `get_extern_agv_pcs_val` / 急停立即广播）见 [附录 R](https://github.com/cautonwong/EdgeC/issues/439) R.3；**主从配置同步走 UA 方法调用**（`ua_client_call_read_cfg` / `write_cfg`）见 [附录 S](https://github.com/cautonwong/EdgeC/issues/439) S.7。

## What to build

多柜主从协同（LC）：从柜发现 → 接入 → 分组同步 → 模板下发 → 总功率拆分。

## 数据契约

### 从柜清单 `config/ems_lc_list.json`

```json
{"devices":[{"sn":"00000000001","name":"Cabinet1","no":"LC1",
             "type":"vlc","disabled":0,"ipaddr":""}]}
```

| 字段 | 语义 |
|---|---|
| `sn` | 从柜序列号 |
| `no` | 从柜编号（`LC1..LCn`），也是设备分组前缀 |
| `name` | 显示名 |
| `type` | `vlc`（本地控制器） |
| `disabled` | 0/1 启用标记 |
| `ipaddr` | 留空表示由发现流程填充 |

### 设备分组 `config/dev_group_cfg.json`

```json
[{"group":"Group1","devices":[
    {"mp":"LC1","mpd":"Cabinet1","type":"PCS","no":"PCS","name":"PCS1"},
    {"mp":"LC1","mpd":"Cabinet1","type":"BMS","subtype":"BCU","no":"BMS","name":"BMS1"}]}]
```

| 字段 | 语义 |
|---|---|
| `group` | 分组名 |
| `mp` | 主柜（master point / 柜编号） |
| `mpd` | 主柜显示名 |
| `type` | 设备大类（PCS/BMS/…） |
| `subtype` | 子类（如 BMS 的 `BCU`） |
| `no` / `name` | 设备编号与名字 |

### 从柜访问接口（`slave_ems.h:26-41`）

```
new_slave_ems(url, no, name, en_data_sub) → slave_ems*
slave_ems_start(slave)
slave_ems_get_ro_tags(slave, dev_name, &num) / _rw_tags
slave_ems_get_dev / _get_dev_oline / _get_dev_info / _get_dev_tree / _get_dev_group_info
slave_ems_set_dev_group_info(slave, json_str)
```

### 主柜下发（`lc.h:41-55`）

`update_lc_info` / `check_lc_group_info` / `lc_init` / `flush_dev_group_info_file` / `copy_remote_template_to_local(ip, lc_no)` / `add_frpcaddr_info_to_lc_list` / `set_ChDischStatus(no, cur_power)`。

### 隧道

`frpc_proxy` 为从柜提供反向代理；`tcp_modbutcp2rtu_task.c` 做 TCP↔RTU 透传。

## 源证据

- `lc.h:8-55`（状态枚举、`lc_info`、frpc 地址表、组信息与模板下发）
- `slave_ems.h:26-41`（从柜 UA 客户端接口全表）
- `ems/main.c:1070-1102`（`EMS_MODE_ZC` 主从分支：`load_lc_list` → `creat_lc_devs_dir` → `new_slave_ems` → `slave_ems_start`）
- `emsctrlProc.c:1559-1585`（`set_lc_power` / `set_ChDischStatus`）
- `cc_lc_com/lc_discovery.c`、`collector-api.c`
- `frpc_proxy/tcp_modbutcp2rtu_task.c`

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `lc_info` | `iems_lc_t`（sn/no/name/ip/online/type） |
| `lc_list[]` | `iems_lc_master_t.units[]` |
| `slave_ems*` | 从柜会话对象（DDS/UA 客户端二选一） |
| `dev_group_cfg.json` | 分组配置，主从双向同步 |
| `set_lc_power(total)` | `iems_lc_split_power(total)` → 各柜目标 |

## 功率拆分规则（必须复刻）

以柜容量比例为基础，再按各柜剩余可充放能力裁剪；拆分结果之和 = 总目标（不能因裁剪而超发或欠发）。约束来源：`micro_dev_model.c` 的 `ac_cab_scale_calculate()`（`:2830`）与 `get_all_bms_ava_charge_power()`（`:2459`）。

## 验收标准

- [ ] 主柜自动发现并纳管 ≥8 个从柜；断电/断网后重连，`disabled` 的柜不参与。
- [ ] 分组信息双向同步后，主从两侧 `get_dev_group_info` 输出字节级一致。
- [ ] 拆分后各柜目标功率之和 = 总目标（浮点误差 ≤0.1kW）。
- [ ] 多柜发现：3 柜场景下 `K3 合计 = 另两柜之和`；急停广播延迟 ≤1 个广播周期，且**不排队**。
- [ ] 某从柜离线：其余柜按规则接管配额，总功率仍不超目标。
- [ ] 从柜模板下发可在从柜本地生成同名文件，内容校验一致。
- [ ] 与 IEMS-01 passthrough 互斥：同一时刻只有一方持有总线，冲突出现在日志中。

## 风险

- 依赖 frpc 反向隧道与现场网络拓扑，属部署资产，代码迁移无法闭环，必须现场联调。
- 主从模式的开关位置会影响 MIG-03/04 的输入，须先定 `system_cfg.json.en_lc` 的接管点。
- 从柜通信介质（UA over TCP / DDS）未定，需与 EdgeC 现有 DataHub 后端能力对齐，避免并存两套。

## 开工前置

1. 确认现场 `en_lc=1` 的实际部署规模（柜数、IP 规划）。
2. 确认 frpc 服务端由谁维护。

## Blocked by

- MIG-03、MIG-04


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #431 [MIG-11] 北向协议映射迁移

## Parent

Reference: `iems_v3` `src/iec104_server/**`、`src/modbus_tcp_ser.c`、`src/ems/mqtt_north.c`、`src/opcua/**`、`src/automatic_north/**`；EdgeC `modules/edge_protocol/src/iec104`、`modbus_codec`、`driver_sparkplug_b.c`、`cloud_sync_service.c`。
点表格式见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.1 / A.2 / A.10 / A.13；云端主题全表与上报载荷见 [附录 C](https://github.com/cautonwong/EdgeC/issues/436) C.1 / C.2；**上行 LZ4 压缩帧格式与分片规则见 [附录 H](https://github.com/cautonwong/EdgeC/issues/437) H.1**；运行时生成的北向配置格式（含 15 个设备类、遥测独立地址空间、地址分配规则）见 [附录 E](https://github.com/cautonwong/EdgeC/issues/436)。
**云平台主通道 EMMS2（`mqtt_emms2`，3929 行，主题 `emms2/{方向}/{SN}/{funcId}` + 信封报文）见 [附录 L](APPENDIX-L-EMMS2.md)** —— 这是四条北向之外最容易漏的一条，且是现场主用通道。

## What to build

驱动层 EdgeC 已有，本 issue 迁**业务映射与配置生成**：4 条北向 + 1 个自动生成器。

## 六条北向通道（不是四条）

| # | 通道 | 模块 | 行数 | 配置 | 协议风格 |
|---|---|---|---|---|---|
| 1 | 站控 IEC 104 | `iec104_server/` | ~1200 | `iec104_config.json` / `north/iec104_north_map.json` | 电力标准 |
| 2 | 站控 Modbus TCP 从站 | `modbus_tcp_ser.c` | ~1100 | `tag_addr_map.json` | 工业标准 |
| 3 | 监控 OPC UA | `opcua/` | 3307 | 证书 + 4840/4841 | OPC UA |
| 4 | 云平台 EMMS2 | `mqtt_emms2/` | 3929 | `HXD610.json` + `mqtt_pub_dev_list.json` | 私有信封 `{funcId,lcSN,seq,time,...}` |
| 5 | 云平台 PSD1000 | `iot/` | 6360+ | `stactrl_mqtt.json` | REST 风格 `/v1/iems/did/...` |
| 6 | **north_mqtt 多通道** | **`north_mqtt/`** | **2066** | `north/mqtt_north_cfg.json` | MQTT 多通道 + 计划下发 |

EMMS2 与 PSD1000 可同时在线（最多 4 实例，按 `station_id` 区分）。

> ⚠️ **编译范围待确认（复核发现）**：`src/Makefile:38-77` 与 `wscript:36-50` 的 SOURCES **都不含** `mqtt_emms2/`、`mqtt_dp/`、`north_mqtt/`、`frpc_proxy/`、`cloud/`（共约 10,273 行），且被编译代码中无对它们的函数引用。当前 `ems_core` 实际编译进的是：IEC104 / Modbus TCP 从站 / OPC UA / `ems/mqtt_north.c`（简化版）/ `iot/`（PSD1000）。
> **断网补传契约**（20 分片库、序列化 blob、补传走**历史压缩主题**、隧道 OK 才补传、每条 100ms）见 [附录 S](https://github.com/cautonwong/EdgeC/issues/439) S.2。**EMMS2 与 north_mqtt 是否在现场固件中，需向对方确认构建方式后再定范围**（见 [覆盖核查表](https://github.com/cautonwong/EdgeC/issues/435) §0）。
north_mqtt 的计划优先级：**北向通道计划 > 本地 `emms2_plan.json`**；其 lz4 压缩走 `topic/lz4` 独立主题（与其他模块的"4 字节长度头"完全不同）。**计划表有两套解析器与两种键名**（camelCase 文件 vs PascalCase 云端），详见 [附录 M](https://github.com/cautonwong/EdgeC/issues/439) M.3。

## 数据契约（逐点对齐）

### IEC 104 点表

```json
{"ver":2,"periodReportEnable":0,"reportInterval":1000,
 "pts":[{"commonAddr":1,"pointInfo":[["EMS.BmsLimited","1","bool",1,1.0],
                                    ["EMS.DemandThreshold1","16385","int",1,1.0]]}]}
```
- IOA 为字符串，可 >65535（样本里 `16385` 起）
- `periodReportEnable` / `reportInterval`(ms) 控制周期全量上报
- ⚠️ 样本中 `EMS.Pmlmax` 的 IOA 也是 `16396`，与 `DemandThreshold12` 重复 → **现网点表有冲突，迁移前须与主站核对**

### Modbus TCP 从站表

见 A.1（`tag_addr_map.json`）。`server_port` 默认 502（`modbus_tcp_ser.c:863`）。
四区起始/数量：`start_input_bits/nb_input_bits`、`start_bits/nb_bits`、`start_registers/nb_registers`、`start_input_registers/nb_input_registers`。

### OPC UA

- 端口 4840（LC 模式 4841），`ua-server.c:2230-2236`
- `en_encryption=1` 时加载证书（`SERVER_CERT_CERT` / `SERVER_CERT_KEY` / `CLIENT_CERT_CERT`），失败 `exit(0)`（`:2258-2270`）
- `--disable-security` 启动参数（`-u`）关闭安全策略

### 北向 MQTT / 云平台

| 文件 | 字段 |
|---|---|
| `stactrl_mqtt.json` | host/port/user/pass/reportInterval/changeReportInterval/saveDisconnectData/enable_tls/disable_lz4 |
| `north/mqtt_north_cfg.json` | standard[{name,index,enable}] + interval{EMS,PCS,BMS,CELL,DIDO,AIRCOND} |
| 云侧参数号 | `20730` 防逆流使能、`20731` 防逆流限制（A.13） |
| 云端请求路径 | 日志导出 `/v1/iems/did/down/log`、固件升级 `/v1/iems/did/down/firmware`、历史 `/v1/iems/did/down/hisdata`（`iot/mqtt.c:295-310`） |

### 自动北向生成器（`automatic_north/`）

**不是读 Excel**：从内部点表生成三套配置（`/app/config/north/*_north_map.json`），Excel 是导出的说明书。三份配置的逐字段格式见附录 E.3/E.4/E.5；三类点位（RemotePoint/RemoteMeas/RemoteCtrl/RemoteRegu）与**遥测独立地址空间 `addr_S`** 见 E.2。

## 源证据

- `iec104_server.c:1132-1145` 初始化；`:457-471` 遥控写入；`:894-936` 周期上报；`:960-1090` 点表解析
- `modbus_tcp_ser.c:863` 端口；`:330-368` 点表解析；`:1248+` 写回
- `ua-server.c:2230-2298` 端口/证书/安全策略
- `mqtt_north.c:948-1104` `mqtt_cycle_task`
- `iot/mqtt.c:295-310` 云端请求表
- `data_up.c:951-956` / `data_command.c:463-469` 参数号
- `automatic_north/{iec104_create,modbus_create,mqtt_create,base_tag_sort}.c`

## 验收标准

- [ ] IEC 104 从站接入调度主站：遥测/遥信值正确，总召与变化上送都工作。
- [ ] C_SC_NA_1 / C_DC_NA_1 遥控能写到底层点位，并在 `iec104_server.c:457` 同点位生效。
- [ ] Modbus TCP 从站：用第三方主站读四区，逐点与 iems_v3 对照表一致（附对照表 CSV）。
- [ ] OPC UA 客户端可浏览设备树，数值与 IEC104 一致；证书模式下无警告。
- [ ] 云端 `20730/20731` 下发后策略参数变化可观测（日志 + DataHub）。
- [ ] Excel → 三套北向配置生成可重复执行，两次输出 `diff` 为空。
- [ ] **断网补传**：断 30 分钟后恢复，补传条数 = 断网期间产生条数，全部走 `compressHisData`；补传中再断网不丢不重。
- [ ] **EMMS2 通道**：主题与信封与旧版**逐字节一致**（协议兼容硬要求；实现须 EdgeC 原生，不搬 `mqtt_emms2` 的代码结构）；浮点 2 位小数；`seq` 重启不回退。
- [ ] **EMMS2 离线缓存**：断网期间缓存、恢复后补传；心跳 3 次无回应判离线。
- [ ] **EMMS2 白名单**：`mqtt_pub_dev_list.json` 整份导入，上报点集 diff 为空。
- [ ] `ProxyFrpc`（拼写保留）下发的隧道地址生效（不依赖本地静态配置）。
- [ ] **north_mqtt 第 6 条通道**：多通道独立计划、北向计划优先于本地文件、lz4 走 `topic/lz4`。
- [ ] **计划表双解析器**：camelCase 本地文件 + PascalCase 云端下发互不串字段（附录 M.3）。

## 风险

- 现场主站按 iems_v3 的点号取数，**点号冻结**；任何重排等于现场返工。需把点表纳入回归测试基线。
- EMMS2 与 PSD1000 两套云协议并存，`stactrl_mqtt.json` 被两者共用但字段集不全相同，改动配置需两边同时验证。
- `mqtt_pub_dev_list.json` 是现场资产（白名单），缺失会导致云端少点，仓库内只有样例。
- **仓库外模块**：`src/accident/`、`src/rate/` 被 `mqtt_emms2.c` 直接 include 但仓库里不存在；`parse_all_plan` 有声明无定义。迁移评估前必须先要到这三个东西（附录 M.6）。
- EMMS2 定义 33 个 funcId，实际处理 24 个；`OtaUpdate/Upgrade/Progress` 未实现说明云端 OTA 走的是 `iot/` 通道，别对错落点。
- IEC104 样本存在 IOA 冲突（见上），迁移时必须先确认真实映射，不能照抄样本。

## Blocked by

- MIG-01


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #432 [MIG-12] 下级设备 OTA 分包升级迁移

## Parent

Reference: `iems_v3` `src/ota_upgrade/**`、`src/iot/ems_upgrade.c`；EdgeC 无下级设备 OTA（`modules/edge_mgmt` 只管自身应用）。

报文模板格式见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.8；固件下发/回执报文见 [附录 C](https://github.com/cautonwong/EdgeC/issues/436) C.1；**分包结构（镜像头定粒度、逐包 CRC32、断点靠文件偏移、模板填充器）见 [附录 S](https://github.com/cautonwong/EdgeC/issues/439) S.6**。

## What to build

通过南向总线给下级设备升级：分包传输 + 批量选择 + 通道独占 + 云端触发。

## 数据契约

### 升级任务（`ota_upgrade.h:17-40`）

```c
typedef struct ota_info {
    char dev_type[64];                 // 设备类型
    char file_name[128];               // 升级文件名
    int  sn_cnt;                       // SN 数量
    char sn[MAX_DEV_NUM][DEV_NO_LEN];  // SN 列表
    protocol_type_t proto_type[MAX_DEV_NUM];
    int64_t upgrade_time;              // 开始时间
} ota_info_t;

typedef struct sn_config { char sn[DEV_NO_LEN]; uint32_t addr; } sn_config_t;

typedef struct south_channel_upgrapde_config_t {
    int com_index;                 // 通道序号
    sn_config_t sn_config[256];    // 每通道最多 256 台
    int sn_config_num;
    channel_t *channel_p;          // 通道句柄
} south_channel_upgrapde_config_t;
```

### 云端升级请求（`iot/mqtt.c:301`）

```json
{"type":"","url":"xxx","md5":"","daddr":"","firmtype":"","firmsize":""}
```
路径 `C_psd1000_firmware_update` → `/v1/iems/did/down/firmware`。

## 源证据

- `ota_upgrade.h:17-40`（结构体）
- `ota_upgrade.c:21-135`（`build_upgrade_config` 校验、`ota_upgrade_start`）
- `ota_upgrade/modbus_grade.c`（2548 行，Modbus 分包）、`can_grade.c`（CAN 分包）
- `iot/ems_upgrade.c`（1512 行，云端升级编排）

## 时序契约

| 阶段 | 要求 |
|---|---|
| 配置构建 | 按 `ctrl_mode` + SN 列表生成；超 `sn_config_num` 上限直接拒绝 |
| 通道独占 | 升级期间 `channel_lock` 持有，常规轮询暂停 |
| 分包 | 每包写完等应答，超时重试；重试上限与旧版一致 |
| 收尾 | 校验（md5/长度）通过才置成功，否则标记失败并保留设备可用 |
| 恢复 | 释放通道锁，轮询自动恢复 |

## 验收标准

- [ ] Modbus 与 CAN 两条路径各完成一次整机升级。
- [ ] **分包粒度由镜像头决定**（`_fined_img_flag` 找头 → `_split_hook` 切分），不是固定包长。
- [ ] **断点续传按文件偏移**（不是按已发包数）；中途断电重启从偏移继续。
- [ ] 逐包 CRC32；篡改任一包必须中止且设备保持原固件。
- [ ] 升级期间目标通道上抓不到轮询帧（抓包证明）。
- [ ] 断点重试：人为断线后恢复，升级从中断处继续或安全回滚。
- [ ] 批量 8 台，2 台失败时报告精确列出成功/失败 SN 与失败原因。
- [ ] md5 不匹配时拒绝下发，设备保持原固件可用。
- [ ] 升级结束 ≤2 个轮询周期内恢复常规采集。

## 风险

- `modbus_grade.c` 里大量硬编码延时是厂商私有节奏，EdgeC 异步模型下需逐厂商重新标定。
- 升级失败可能导致设备变砖 → 必须有人工确认门禁与回滚路径。

## 开工前置

确认哪些厂商设备支持远程升级，以及各自的分包大小与超时（从 `adapter/*.c` 与 `rate_fig.json` 反查）。

## Blocked by

- MIG-02、MIG-11


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #433 [MIG-13] 历史存储/快照/断电续传迁移

## Parent

Reference: `iems_v3` `ua-server.{c,h}`（历史后端）、`src/snapshoot/snapshoot.c`、`src/local_data_lasting.c`、`config/proto_sys.json`；EdgeC `modules/edge_infra/sqlite_service.h`、DataHub SHM。
参数见 [附录 A](https://github.com/cautonwong/EdgeC/issues/436) A.11；**历史落库判定（history_type 归一化、写入节拍、单表多行重设计）见 [附录 P](https://github.com/cautonwong/EdgeC/issues/439) P.5/P.6**。

## What to build

三层本地存储：历史落库 / 快照 / 断电续传。

**存储模型必须重设计，不能照搬**：iems_v3 是**每个点位一张 sqlite 表**（1500 点 → 1500 张表）且 `time` 无索引、数值存在 `VARCHAR(64)`、主键列拼写成 `INTEDER`（等于没主键）。EdgeC 用单表多行：

```sql
history(slot_id INTEGER, cabinet_id INTEGER, ts INTEGER, val REAL, quality INTEGER)
PRIMARY KEY(slot_id, cabinet_id, ts);
CREATE INDEX idx_history_ts ON history(ts);
```

对齐的只是**写入节拍与类型归一化规则**（附录 P.5），不是表结构。

## 数据契约

### 运行参数 `proto_sys.json`

| 字段 | 示例 | 语义 | 代码 |
|---|---|---|---|
| `data_persistence` | 1 | 断电续传开关 | `ems/main.c:1301-1305` |
| `history_rolling` | 48 | 历史滚动保留（小时），≤0 时取默认 2 天 | `:1319-1327` |
| `snapshoot_interval` | 15 | 快照间隔（秒）；缺省按板型 15 / 6ULL 30 | `:1306-1314` |
| `db_update_interval` | 60 | 持久化刷盘间隔（秒） | `:1333-1338` |

启动参数 `-p` 强制开启持久化回滚；`-d` 删除历史库（`ems/main.c:1444`、`:1518-1521`）。

### 存储位置

| 用途 | 路径 | 定义 |
|---|---|---|
| 历史库 | `/app/database/opc-history.db` | `ua-server.h:34` |
| 从柜历史库 | `/app/database/lc_opc-history.db` | `ua-server.h:39`（LC 模式） |
| 快照目录 | `get_disk_path()` 挂载点 | `snapshoot.c:677` |
| 共享内存 | `SHM_NAME` | `proto_forward.c:177` |

### 前置条件

- 快照：`snapshoot_interval > 0` **且** SSD 已挂载（`is_mounted(get_disk_path()) == 0`），否则线程不启动并记 `no ssd or snapshoot_interval is zero`（`snapshoot.c:677-689`）。
- 历史：`open_history` 为真才起 `HistoryCycleTask`；线程创建失败直接 `exit(0)`（`ems/main.c:1187-1195`）。

## 源证据

- `ua-server.h:34`、`:39`
- `ems/main.c:1183-1196`（HistoryCycleTask）、`:1268-1348`（`load_sys_cfg` 全部参数）
- `snapshoot.c:674-690`（初始化 + SSD 检查）、`:640`（时间对齐触发）
- `local_data_lasting.c:584-593`（`data_presistence_start`）、`:580`（周期刷盘）

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `DBFILE` | 配置项 `storage.history_path`（禁止硬编码 `/app`） |
| `HistoryCycleTask` | `sqlite_service` 的周期写入任务 |
| 快照文件 | `storage_ops.h` 的快照接口，命名规则沿用旧版以便现场工具兼容 |
| 共享内存续传 | DataHub SHM ring + `persistence_mgr.h` |
| `history_rolling` | 清理任务参数（小时） |

## 验收标准

- [ ] 历史按点位/区间查询，返回采样点数量与采样率匹配（60s 采样，1 小时 = 60 点 ±1）。
- [ ] **写入节拍对齐**：`period` 点每 `sample_rate` 秒一条；`change` 点"有变化且距上次 ≥ sample_rate"才写。
- [ ] **类型归一化对齐**：`both`/`period` 行为一致（都按 period）；SWB 设备不落历史；`DIDO` 按变化；`Online` 不落快照。
- [ ] 单表多行模型：1500 点开通历史后表数量 = 1（旧版 1500），1000 万行按时段查询 P95 ≤200ms。
- [ ] `history_rolling=48` 时，49 小时前的数据被清除，47 小时前的保留。
- [ ] 无 SSD 时快照线程不启动，日志与 iems_v3 同义；插上 SSD 后重启即生效。
- [ ] 注入断电：重启后点位回滚到最近一次刷盘状态，历史无断裂段。
- [ ] 库路径、快照目录、滚动小时全部可配置。
- [ ] 单库 100 万点写入后查询 P95 ≤200ms。

## 风险

- iems_v3 的历史是 OPC UA 节点后端，迁到槽位模型后表结构必须重设计，旧库不可读 → 需一次性迁移脚本。
- 共享内存续传与 DataHub 的无锁读模型一致性未验证，需专项测试。

## Blocked by

- MIG-01


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #434 [MIG-14] 自诊断与日志导出迁移

## Parent

Reference: `iems_v3` `src/ems/self_diagnosis.c`、`emsctrlProc.c:1540-1555`、`src/iot/ems_dev_log_export.c`、`wscript:1-38`；EdgeC 无对应实现。

## What to build

自诊断 + 系统自检门禁 + 版本信息 + 日志导出。

## 数据契约

### 诊断项结构（`self_diagnosis.h:35-78`）

```c
typedef enum self_diagnosis_status { ... } self_diagnosis_status;
typedef enum self_diagnosis_it_status { ... } self_diagnosis_it_status;
typedef struct self_diagnosis_it {
    char *no;                                   // 诊断项编号
    int (*fun)(char *no, self_diagnosis_it *);  // 诊断方法
    ...
} self_diagnosis_it;
typedef struct self_diagnosis {
    char *name; int it_size; self_diagnosis_it *it; ...
} self_diagnosis;
```
接口：`self_diagnosis_new/delete/deinit/start/stop/stop_handle`（`:73-78`）。

### 系统状态（策略门禁）

`device_layer_selftest()` → `SYSTEM_STATUS` 点位：
- `0` 失败 → `EMS_SYSTEM_EXCEPT`
- 成功 → `EMS_SYSTEM_NORM`（`emsctrlProc.c:1540-1555`）

> 该状态是所有控制策略的**前置条件**：EXCEPT 时策略必须输出安全值。

### 版本信息

`wscript:1-38` 在构建时生成 `src/hx_version_cfg.h`：

```c
#define EMS_CORE_VERSION "<VERSION>"
#define EMS_CORE_BUILD_TIME "<YYYY-MM-DD HH:MM:SS>"
```

### 日志导出

`src/iot/ems_dev_log_export.c` 打包上传；云端路径 `/v1/iems/did/down/log`，请求字段 `{"daddr","logtype","st","et","filurl"}`（`iot/mqtt.c:295-296`）。

## 源证据

- `self_diagnosis.h:35-78`（结构与接口）
- `self_diagnosis.c:561`（诊断线程创建）
- `emsctrlProc.c:1540-1555`（自检 → SYSTEM_STATUS）
- `ems/main.c:1384-1388`（日志模块与启动日志）
- `wscript:1-38`（版本头生成）
- `iot/ems_dev_log_export.c`、`iot/mqtt.c:295-296`

## 字段级映射

| iems_v3 | EdgeC |
|---|---|
| `self_diagnosis_it[]` | `iems_diag_item_t[]` 注册表，启动时装配 |
| `self_diagnosis_status` | `iems_diag_result_t`（OK/WARN/FAIL） |
| `SYSTEM_STATUS` 点位 | DataHub `EMS.SYSTEM_STATUS`（0/1），供 MIG-04 门控 |
| `hx_version_cfg.h` | EdgeC 构建注入宏（不生成独立头） |
| 日志导出包 | `cloud_sync_service` 的一个上传任务 |

## 验收标准

- [ ] 诊断项可注册/启停；单项抛错不影响整体，结果按项记录。
- [ ] `SYSTEM_STATUS=EXCEPT` 时，6 套策略全部进入安全输出（单测覆盖）。
- [ ] 版本号/构建时间可经北向读到，且与 `strings 二进制` 一致（用 EdgeC 构建注入，不搬 `hx_version_cfg.h` 生成方式）。
- [ ] 日志按时间区间导出并上传，云端可下载解压（文件清单可核对）。
- [ ] 诊断结果作为领域事件广播。

## 风险

- 诊断项与硬件强相关（板型/外设/temperature 传感器），不能照搬到不同机型；需按 EdgeC 目标机型逐项取舍。

## 开工前置

列出 iems_v3 现有诊断项清单（从 `self_diagnosis_new(...)` 的调用点反查），标注每项依赖的硬件。

## Blocked by

- MIG-03


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #435 [REF-0] iems_v3 迁移资料索引（README + 覆盖核查表）

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

## 推进顺序（依赖已写进各 issue 的 Blocked by）

```
M1 底座   #421 点位模型 → #423 状态机前置；#422 采集；#433 存储
M2 可控   #423 状态机 → #424 策略 → #425 PCS 状态 / #426 逆流需量 / #427 计量 / #428 计划表
M3 对外   #429 告警 / #431 北向 / #432 OTA
M4 规模   #427 计量 / #430 主从 / #434 自诊断
```

- 起点只有 **#421**（无 Blocked by），它决定后面全部接口形态，见 #440（点位模型决策）
- 第一个可执行交付是 **#441 纵向切片**（5.5 人日，打通 20 点的全链路），通过后再灌 1500 点
- **#422 / #433 可与 #421 并行**，其余按上表依赖推进

## 全量索引

| # | 类型 | 标题 |
|---|---|---|
| [#421](https://github.com/cautonwong/EdgeC/issues/421) | 任务 | MIG-01 点位模型与厂商适配迁移 |
| [#422](https://github.com/cautonwong/EdgeC/issues/422) | 任务 | MIG-02 南向采集通道与轮询调度迁移 |
| [#423](https://github.com/cautonwong/EdgeC/issues/423) | 任务 | MIG-03 微网状态机迁移 |
| [#424](https://github.com/cautonwong/EdgeC/issues/424) | 任务 | MIG-04 六套运行策略迁移 |
| [#425](https://github.com/cautonwong/EdgeC/issues/425) | 任务 | MIG-05 PCS 运行状态层迁移 |
| [#426](https://github.com/cautonwong/EdgeC/issues/426) | 任务 | MIG-06 防逆流/需量/过载安全闭环迁移 |
| [#427](https://github.com/cautonwong/EdgeC/issues/427) | 任务 | MIG-07 能量流向核算与电量计量迁移 |
| [#428](https://github.com/cautonwong/EdgeC/issues/428) | 任务 | MIG-08 分时计划表与日历迁移 |
| [#429](https://github.com/cautonwong/EdgeC/issues/429) | 任务 | MIG-09 告警引擎与自动控制规则迁移 |
| [#430](https://github.com/cautonwong/EdgeC/issues/430) | 任务 | MIG-10 LC 多柜主从协同迁移 |
| [#431](https://github.com/cautonwong/EdgeC/issues/431) | 任务 | MIG-11 北向协议映射迁移 |
| [#432](https://github.com/cautonwong/EdgeC/issues/432) | 任务 | MIG-12 下级设备 OTA 分包升级迁移 |
| [#433](https://github.com/cautonwong/EdgeC/issues/433) | 任务 | MIG-13 历史存储/快照/断电续传迁移 |
| [#434](https://github.com/cautonwong/EdgeC/issues/434) | 任务 | MIG-14 自诊断与日志导出迁移 |
| [#436](https://github.com/cautonwong/EdgeC/issues/436) | 证据 | 附录 1/4：数据契约与协议（A/C/E/L） |
| [#437](https://github.com/cautonwong/EdgeC/issues/437) | 证据 | 附录 2/4：算法与控制（B/D/F/G/H） |
| [#438](https://github.com/cautonwong/EdgeC/issues/438) | 证据 | 附录 3/4：运行时与点位 API（I/J/K/N） |
| [#439](https://github.com/cautonwong/EdgeC/issues/439) | 证据 | 附录 4/4：采集·存储·北向（M/O/P/Q/R/S） |
| [#440](https://github.com/cautonwong/EdgeC/issues/440) | 决策 | ADR-001 点位模型归属与迁移策略 |
| [#441](https://github.com/cautonwong/EdgeC/issues/441) | 切片 | SLICE-01 20 点位纵向切片实施方案 |

阅读顺序：#435（本页）→ #440（决策）→ #441（切片）→ 按依赖顺序读 #421–#434。

下方为原始索引与覆盖核查表。


---

<!-- file: README.md -->

# iems_v3 → EdgeC 业务迁移 issue 索引

> 上游：`iems_v3`（`src/` 154 个 .c，129,813 行，HEAD `3b5c73f`）
> 下游：EdgeC `cmd/iems/`（IEMS 聚合根）+ `modules/edge_protocol|edge_io|edge_stream|edge_infra`
> 原则：**只迁业务语义与数据契约，不迁代码**。事件循环、协议编解码、内存管理复用 EdgeC 既有平面。
> **硬约束**：附录里的 `hash_intptr` / `chunks_interv` / `write_sem` / 函数内 `static` 等一律只作"旧版行为是什么"的说明，**禁止照搬实现**。禁止继承的 12 条反模式见 [PRD「迁移边界」](../../../IEMS_V3_MIGRATION_PRD.md#迁移边界只搬逻辑不搬实现)。

每个 issue 都包含：`数据契约`（真实格式 + 字段表）、`源证据`（文件:行号）、`目标落点`、`字段级映射`、`验收标准`（带数值）、`风险`、`开工前置`。

- [**覆盖核查表**](https://github.com/cautonwong/EdgeC/issues/435) —— 154 个 .c 逐模块对账：已覆盖/部分/未覆盖/**不参与编译的 5 个目录**
- [附录 S：iot/OTA/LC/协议小件](https://github.com/cautonwong/EdgeC/issues/439) —— iot 6 线程、断网补传（20 分片库/走历史压缩主题）、HTTP 上传、OTA 分包（镜像头+CRC32+偏移续传）、LC 的 UA 方法调用、UPS/YDT1363/CUSTOM/CAN 四类协议
- [附录 R：平台层](https://github.com/cautonwong/EdgeC/issues/439) —— 通道两段式暂停握手、透传文本读写、多柜广播发现、云端参数号上下行、裸 socket、硬件监控
- [附录 Q：采集可靠性](https://github.com/cautonwong/EdgeC/issues/439) —— 五个阈值（重试 5 次 / 离线 2 分钟 / 串口 2 分钟 / 重开 10 次 / 帧间隔）、错误分流、在线状态机、通道自愈
- [附录 P：点位生命周期与历史落库](https://github.com/cautonwong/EdgeC/issues/439) —— 五阶段生命周期、三态值、严格相等变化判定、history_type 归一化、**每点一表的反模式与单表多行重设计**
- [附录 O：采集调度逻辑](https://github.com/cautonwong/EdgeC/issues/439) —— **只抽三条行为契约**（合并读/写优先/周期块优先），明确不实现 `chunks_*` 数组与信号量
- [附录 A：数据契约](https://github.com/cautonwong/EdgeC/issues/436) —— 15 份配置文件 / 点表 / 枚举的字段级说明
- [附录 B：控制算法](https://github.com/cautonwong/EdgeC/issues/437) —— SOC 限幅、SOC 归中、防逆流窗口、需量公式（逐行可复现）
- [附录 C：北向/云侧报文](https://github.com/cautonwong/EdgeC/issues/436) —— 35 条 MQTT 主题全表、上报载荷、计划表 LZ4 帧格式
- [附录 D：功率下发链路](https://github.com/cautonwong/EdgeC/issues/437) —— 限幅→归中→防逆流→柜比例→节流 5 道关卡
- [附录 E：北向配置生成器](https://github.com/cautonwong/EdgeC/issues/436) —— 15 个设备类、三份配置逐字段格式、地址分配规则
- [附录 F：削峰填谷与充电桩](https://github.com/cautonwong/EdgeC/issues/437) —— P1/P2/P3、K1/K2/K3、P1 滤波器、9 个桩常量
- [附录 G：限幅组合与混逆](https://github.com/cautonwong/EdgeC/issues/437) —— 电池态迟滞、5 条硬置零、混逆路径差异
- [附录 H：上行压缩与三拓扑](https://github.com/cautonwong/EdgeC/issues/437) —— LZ4 帧格式、200/300 点分片、AC/DC/Hybrid 对照
- [附录 I：参数点位与动态增容](https://github.com/cautonwong/EdgeC/issues/438) —— 100+ 参数点位映射全表、动态增容算法
- [附录 J：虚拟 BAU 与 DC 策略](https://github.com/cautonwong/EdgeC/issues/438) —— 15 点位 7 聚合、虚拟 EMS 直发、三重变压器保护、光伏均衡
- [附录 N：点位访问 API 全表](https://github.com/cautonwong/EdgeC/issues/438) —— `tag_t` 39 字段、14 读/7 写 API、回调 64/点上限、逐函数映射到 `iems_access_t`
- [附录 M：北向全景与计划双解析](https://github.com/cautonwong/EdgeC/issues/439) —— **6 条北向**、north_mqtt 多通道、camelCase/PascalCase 双解析器、仓库外模块清单
- [附录 L：云平台 EMMS2](https://github.com/cautonwong/EdgeC/issues/436) —— 主题 `emms2/{方向}/{SN}/{funcId}`、信封报文、离线缓存、27 个 funcId
- [附录 K：告警运行时](https://github.com/cautonwong/EdgeC/issues/438) —— 规则表 66 条（C）、文案库 3821 条（JSON）、**1s 巡检无防抖**、去重三键、屏蔽格式、**码表缺失 10 条实测**

父文档：[`IEMS_V3_MIGRATION_PRD.md`](../../../IEMS_V3_MIGRATION_PRD.md)（问题陈述、迁移原则、范围与非目标、总验收口径）

**第一个可执行动作**：[`SLICE-01 20 点位纵向切片`](https://github.com/cautonwong/EdgeC/issues/441) —— 5.5 人日把「点位表 → 采集 → DataHub → 策略 → 下发 → 北向 → CLI 读回」打穿，通过后再灌 1500 点

**架构决策**：[`ADR-001 v3 点位模型归属与迁移策略`](https://github.com/cautonwong/EdgeC/issues/440) —— EdgeC 无 manifest／无契约编译器／**无生成器**，现状是产品 ACL 手写静态表 + 组合根注入（`cmd/iems/iems_driver_adapter.c` 436 行，`main.c:400-417` 装配）；MIG-01 交付物为 `iems_points.def` + X-macro 展开的六张表 + `iems_access_t`

## 1. 迁移分层

| iems_v3 层 | 现实现 | EdgeC 落点 | Issue |
|---|---|---|---|
| 启动/线程编排 | `ems/main.c` 手写 pthread | `iems_node_t` + libuv | 已由 EdgeC 承接 |
| 点位/设备模型 | `proto_forward.c` 自建 tag 空间 | DataHub slot + `iems_driver_adapter` | MIG-01 |
| 南向采集 | `port_transf.c` 每通道一线程 | `bus_orchestrator` + `driver_manager` | MIG-02 |
| 微网状态机 | `microgridtopology_ac.c` 7 状态 | `iems_microgrid_coordinator`（缺） | MIG-03 |
| 策略族 | `strategy/` 6 套 + 备电 | `iems_coordinator_evaluate_cycle`（缺） | MIG-04 |
| PCS 状态控制 | `bess/pcs_ctrl` 4 状态 | `iems_pcs_controller`（缺状态层） | MIG-05 |
| 防逆流/需量 | `micro_dev_model.c:1845-2057` | coordinator PID（部分已有） | MIG-06 |
| 能量核算/计量 | `energy_allocate` + `n_store_elecEnergy` | 无 | MIG-07 |
| 分时计划 | `calendar_config` | TOU planner（简版已有） | MIG-08 |
| 告警 + 自动控制 | `alarm_control/` + `automatic_control.json` | 无 | MIG-09 |
| 多柜主从 | `lc.c` + `slave_ems.c` + frpc | 无 | MIG-10 |
| 北向 6 条 | `iec104_server`/`modbus_tcp_ser`/`ua-server`/`mqtt_emms2`/`iot`/**`north_mqtt`** | 驱动已有，映射缺 | MIG-11 |
| OTA | `ota_upgrade/` 分包 | 无 | MIG-12 |
| 历史/快照 | sqlite + snapshoot + 共享内存 | `sqlite_service` + DataHub | MIG-13 |
| 自诊断 | `self_diagnosis.c` | 无 | MIG-14 |

## 2. 依赖顺序

```
MIG-01 (点位/适配) ──┬─> MIG-02 (采集) ──> MIG-11 (北向) ──> MIG-12 (OTA)
                     ├─> MIG-09 (告警)
                     └─> MIG-13 (存储)
MIG-01 + MIG-02 ──> MIG-03 (状态机) ──> MIG-04 (策略) ──┬─> MIG-05 (PCS 状态)
                                                        ├─> MIG-06 (逆流/需量)
                                                        ├─> MIG-07 (计量)
                                                        └─> MIG-08 (计划表)
MIG-03 ──> MIG-10 (主从)      MIG-03..08 ──> MIG-14 (自诊断)
```

建议里程碑：
- **M1 底座**（MIG-01/02/13）→ 能读能存
- **M2 可控**（MIG-03/04/05/06/08）→ 单柜闭环
- **M3 对外**（MIG-09/11/12）→ 可交付站点
- **M4 规模化**（MIG-07/10/14）→ 多柜与运维

## 3. 工作量（有 C 经验单人）

| Issue | 人日 | 主要成本 |
|---|---|---|
| MIG-01 | 12 | 点位模型 + 24 个适配文件归类 |
| MIG-02 | 6 | 通道映射，驱动已有 |
| MIG-03 | 10 | 7 状态机 + 分步 init |
| MIG-04 | 20 | 6 套策略 + 备电短路 |
| MIG-05 | 5 | 4 状态优先级 |
| MIG-06 | 8 | 窗口算法 + SOC 限幅公式 |
| MIG-07 | 8 | 流向 + 17 项累计 |
| MIG-08 | 6 | 时段表 + 延迟 + 按天刷新 |
| MIG-09 | 10 | 规则引擎 512×16 |
| MIG-10 | 15 | 主从发现 + 隧道 + 组同步 |
| MIG-11 | 10 | 4 条北向 + Excel 生成器 |
| MIG-12 | 8 | 分包升级 |
| MIG-13 | 5 | 复用 sqlite_service |
| MIG-14 | 5 | 诊断项清单 |
| **合计** | **~128** | 不含联调/现场验证 |

## 4. 开工前置汇总

| 前置 | 卡住哪些 issue | 状态 |
|---|---|---|
| `*_MODBUS.json` 设备点位模板（仓库与 git 历史中均无本体，只有引用） | MIG-01 | 未完成 |
| ~~`alarm_def.json`~~ 已在仓库（`alarminfo/zh_CN`，3.17MB/3821 条）；仅缺屏蔽清单样本 | MIG-09 | 部分完成 |
| 确认现场启用的防逆流变体（`antiReflux` / `_v1` / `xl_` / `xl_LV_`） | MIG-06 | 未完成 |
| 采一段现场录波（`antiReflux.log` / `micro.log`） | MIG-06 | 未完成 |
| 导出计划表文件 2 份（格式已由附录 C.4 反推，需真实样本核对边界） | MIG-08 | 未完成 |
| 核对 IEC104 点表 IOA 冲突（`Pmlmax` 与 `DemandThreshold12` 同为 16396） | MIG-11 | 未完成 |
| 确认 `en_lc` 部署规模与 frpc 维护方 | MIG-10 | 未完成 |
| 从 `adapter/*.c` 反查可写点位表 | MIG-01、MIG-12 | 未完成 |

## 5. 覆盖度自评（诚实说明）

已逐行读过并落到附录：
- `micro_dev_model.c`：SOC 限幅 / 归中 / 防逆流窗口 / 柜间比例 / 下发节流（B.1-B.3、D.3-D.4）
- `strategy_demand_ctrl.c`：需量目标公式、窗口分钟号、策略主流程（B.4）
- `microgridtopology_ac.c`：策略分发、三时段行为、PV 调整算法（B.5-B.6、D.5）
- `bess/pcs_ctrl`：4 状态优先级（B.7）
- `iot/mqtt.c` + `iot/msg.c`：35 条主题全表、上报载荷、200 点/包、pointposition 缩放（C.1-C.2）
- `iot/ems_upgrade.c` + `ems/jsonct.c`：计划表 LZ4 帧、JSON schema、需量窗口（C.3-C.5）
- 15 份配置/点表格式（A）

第二轮补齐（附录 E / F）：
- `automatic_north/` 三份配置的生成逻辑与逐字段格式（E.3-E.5）、15 个设备类、容量上限
- `strategy_period_ctrl.c` 的 P1/P2/P3、K1/K2/K3、P1 滤波器、BMS 限功率、光伏两层控制（F.1-F.7）
- `strategy_chargingpile.c` 的 9 个常量、目标值算法、三态机（F.8）

第三轮补齐（附录 G / H）：
- 电池态迟滞判定、5 条硬置零优先级、SOC 预警阈值（G.1-G.3）
- 混逆路径与 AC 路径的 7 项实质差异、混逆接口全表（G.4）
- 上行 LZ4 帧格式（网络序长度头）、实时 200 / 历史 300 点分片、QoS 0（H.1）
- AC/DC/Hybrid 的状态行为函数、策略可用性差异、DC 的 MPPT 三路拆分、切换复位序列（H.2）

第四轮补齐（附录 I / J）：
- 参数点位 → `microgrid_ctrl` 字段全表（100+ 项，含默认值与约束）
- 动态增容算法（双阈值 + flag + `xl_antiReflux` + 需量时间窗防呆）
- 虚拟 BAU 的 15 个点位、**7 种**聚合方式（早期估计的 5 种已更正）、10 组上限
- 虚拟 EMS 上报是"整包直发"（不重组、不分片），与普通上报路径不同
- DC 光伏消纳公式（MPPT = PCS − BMS 回中）与三重变压器保护（容量 / 最大需量 / 低压侧叠加）
- 多柜光伏均衡算法（盈缺识别 + 三层限制）

第十三轮：补齐 iot/OTA/LC/协议小件（附录 S）—— 覆盖核查表 §3 剩余 7 项全部关掉
- iot 6 线程（detached/1MB 栈，不继承）；断网补传走**历史压缩主题**、隧道 OK 才补传、20 分片环、每条 100ms
- OTA 分包：镜像头定粒度、逐包 CRC32、**断点在文件偏移**（不是包数）
- LC 主从配置同步是 **UA 方法调用**（`read_cfg`/`write_cfg`），不是文件拷贝
- 协议清单补 4 类：UPS / YDT1363（码表是业务资产）/ CUSTOM（脚本，EdgeC 用 QuickJS）/ CAN 厂商适配

第十二轮：**全量复核**（[覆盖核查表](https://github.com/cautonwong/EdgeC/issues/435)）+ 补齐平台层（附录 R）
- 复核发现 1：`mqtt_emms2/`(4649) `mqtt_dp/`(1899) `north_mqtt/`(1854) `frpc_proxy/`(1625) `cloud/`(246) **不在 Makefile/wscript 的 SOURCES 中**，且无被编译代码引用 → 迁移范围需现场确认（附录 L/M 降级为条件范围）
- 复核发现 2：5 个平台层缺口（通道互锁 ~1400、透传 574、发现 505、参数上下行 2200、硬件监控 742、mac_mul 666）
- 新增：两段式暂停握手（请求→帧结束确认）、透传文本读写与原始字节透传是两件事、多柜发现靠广播且**急停不可排队**、云端参数号 ↔ 点位是人工维护的 200+ 条双向表
- 仍待补：`iot/` 的 4 个文件（~3500）、`opcua/ua_client.c`、`ota_upgrade/modbus_grade.c`(2548)、4 类协议小件

第十一轮补齐（附录 Q）：
- 五个阈值：`COMMUNIT_RETRY_MAX=5`（DLT645 为 10）、离线窗口 **2 分钟**、串口超时 2 分钟、重开上限 10 次、设备级 `timeout`
- 错误分流：非超时 IO 错误**立即**重开通道；超时累计 5 次才重开
- 离线是"一直读不到"推出来的（非失败次数）；**一次成功读即恢复**；在线状态是个可被订阅的点位
- 通道自愈缺陷：`serial_reopen_count` 成功后不清零 → 长跑耗尽 10 次额度（迁移修正为清零 + 退避）
- 透传互斥必须以**帧**为粒度让出总线（对应 IEMS-01 的 `bus_hold`）

第十轮补齐（附录 P）：
- 点位生命周期五阶段（装载注册 → 分组 → 读回 → 变化判定 → 回调/历史/UA 发布）
- 三态值（工程值 / 上次值 / **原始值**）；首帧 `inited` 强制算变化；**变化判定严格相等，无死区**
- `changed` 与 `flushed` 两类回调的触发顺序（LC 同步 → changed → flushed）
- `history_type` 归一化：`both/period → period`、SWB→`off`、`DIDO`→`change`、`Online`→`change`+不落快照
- 写入节拍：`period` 每 `sample_rate` 秒、`change` 变化且有节流；批量上限 20000
- **存储反模式**：每点一张 sqlite 表（1500 点→1500 表）、`time` 无索引、数值存 `VARCHAR(64)`、`INTEDER` 拼写错误 → 改为单表多行 + 索引
- 缺陷记录：`TYPE_TAG_STRING` 的变化判定 `strcmp` 后 return false（反了），迁移按正确语义并在 PR 注明差异

第九轮补齐（附录 O + PRD 迁移边界）：
- 采集调度只保留三条行为契约：合并读、写优先、周期块优先；显式不迁 `chunks_interv[]`/`chunks_nonstop[]`/`write_sem`/`wirte_list`
- 四项新风险：`write_gap` 缺失导致厂商拒帧、合并读的地址邻近度策略、`base_addr` 相对地址摊平、512 块上限不可继承
- PRD 新增「只搬逻辑，不搬实现」矩阵 + **12 条禁止继承的反模式清单**（字符串查表、静默返回 0、函数内 static、64 回调槽、union 复用、多份点表、双解析器、硬编码 16、仓库外模块、死代码、声明无定义、绝对路径）

第八轮补齐（附录 N）：
- `tag_t` 完整字段表（39 项，含 `value_origin` 原始值、`state_code` 与 `write_cache` 复用 union 的历史设计）
- 14 个读 API / 7 个写 API 全表 + 失败表现（**多数静默返回 0**）
- 命名规则 `"%s.%s"` 拼字符串查 hash，打错不报错
- 回调机制：每点 `MAX_CB_NUM = 64` 上限，`flushed`（每帧）与 `changed`（变化）两类
- 到 `iems_access_t` 的逐函数映射 + 4 个最容易踩的坑

第七轮补齐（附录 M）：
- 第 6 条北向 `north_mqtt`（2066 行）：多通道、每通道一年计划、北向计划优先于本地文件、lz4 走 `topic/lz4`
- **计划表两套解析器**：`parse_livolt_all_plan`（文件/camelCase）与 `north_parse_all_plan`（云端/PascalCase）
- EMMS2 查询与写入报文：`SubTelemetry.messages[].no`、`tags:[{"点名":值}]`、`BmsSetConnect` 特例、`Schedule` 7 天应答
- **仓库外模块清单**：`src/accident/`、`src/rate/` 不存在但被 include；`parse_all_plan` 有声明无定义
- EMMS2 定义 33 个 funcId，实际处理 24 个（OTA 实际走 `iot/`）

第六轮补齐（附录 L）：
- 云平台主通道 **EMMS2**（3929 行）：6 个方向主题、27 个 funcId、`{funcId,lcSN,seq,time,...}` 信封、业务平铺 + `%.2f`、离线缓存与 `ContinueData` 续传、`ProxyFrpc` 云端下发隧道
- 修正："北向 4 条"实为 **5 条**（EMMS2 与 iot 是两套云协议，可同时在线）

第五轮补齐（附录 K）：
- 告警**内置规则表**全表：15 类型 / 66 条，含 alarmCode+reasonCode 分配、子条件、附加参数
- 文案库真实结构（16 vendor_model / 3821 条 / 11 字段）与 `%s` 模板渲染机制
- `$DEV_NO.` 前缀的从柜实例化
- 交叉验证结论：仓库 `tag_addr_map.json` 仅 189 点样例，32 个真实告警 tag 里只有 9 个能对上

仍在等现场资产，无法继续：
- `*_MODBUS.json` 设备点位模板（仓库与历史均无）→ MIG-01
- `emms2_alarm_disable_list.json` 屏蔽清单 → MIG-09
- 现场真实计划表 / 完整点表（样例只有 189 点）→ MIG-08 / MIG-11

仍可继续但价值递减：
- `micro_dev_model.c` 的 `Photovoltaic_power_adjust.k` 系数来源
- `iot/msg.c` 约 3000 行历史查询与断网缓存补传

## 6. 全局风险

1. **点位命名空间冻结**：`EMS.*` / `PCS.*` / `DIDO.*` 被现场主站引用，改名等于现场返工。
2. **时序语义**：iems_v3 靠线程 + 共享点位隐式同步；EdgeC 事件驱动，1 秒周期必须显式建模成定时 stage。
3. **全局单例**：`antiReflux()` 等函数内部 static 状态在多实例下行为会变。
4. **厂商差异**：24 个适配文件含私有写序列与保护逻辑，模板化会丢信息。
5. **现场资产不在仓库**：模板、告警定义、计划表、点表样本都必须从现网导出，否则验收无从对照。



---

<!-- file: COVERAGE-AUDIT.md -->

# 覆盖核查表（第二轮复核）

> 目的：把 `iems_v3` 全部 154 个 .c（129,813 行）逐个模块对到已产出的 17 份附录 + 14 个 issue，标出**已覆盖 / 部分 / 未覆盖 / 不参与编译**。
> 复核方式：按 `src/Makefile` 与 `wscript` 的 SOURCES 求编译范围，再按模块清点。

---

## 0. 先看一个改变范围的事实：**5 个目录不参与编译**

`src/Makefile:38-77` 与 `wscript:36-50` 的 SOURCES 一致地**只收**：

```
src/*.c  libmodbus  mac_mul  log_module  iec104_server  snapshoot  automatic_north
iot  ota_upgrade  alarm_control  opcua  cc_lc_com  ems/**  adapter/**  （database 仅 EN_TDENGINE）
```

**未收录**（但目录在仓库里）：

| 目录 | 行数 | 编译状态 | 被编译代码是否调用它 |
|---|---|---|---|
| `mqtt_emms2/` | 4,649 | ❌ 未编译 | 无（`ems/main.c:36` 只 include 头文件，无符号引用） |
| `mqtt_dp/` | 1,899 | ❌ 未编译 | 仅被 `mqtt_emms2` 调用（同为未编译） |
| `north_mqtt/` | 1,854 | ❌ 未编译 | 无（`ems/main.c:1181` 的 `north_mqtt_client_init` 来自 `ems/mqtt_north.c`，不是这个目录） |
| `frpc_proxy/` | 1,625 | ❌ 未编译 | 仅被 `mqtt_emms2` 调用 |
| `cloud/` | 246 | ❌ 未编译 | 无 |

**影响**：附录 L（EMMS2）与附录 M 中 north_mqtt 部分描述的是**存在但当前不参与 `ems_core` 二进制**的代码。迁移范围应把它们降级为"条件范围"，需现场确认实际固件是否由另一套构建产出（仓库内无 `ems_core` 二进制可验）。

`iot/` 里的 PSD1000 通道（`/v1/iems/did/...`）**在编译范围内**，是当前真正在跑的云通道。

---

## 1. 目录级核查

| 模块 | 行数 | 编译 | 覆盖位置 | 状态 |
|---|---|---|---|---|
| `ems/` | 52,761 | ✅ | F/G/I/D/P + MIG-03/04/05/06/07/08 | **主链路覆盖**；见 §2 的 8 个未读文件 |
| `iot/` | 14,023 | ✅ | C（主题/上报/计划 LZ4）、MIG-12 | **部分**：`msg.c`/`mqtt.c`/`ems_upgrade.c` 已读；`http.c`、`dataProcessThread.c`(2132)、`upgrade.c`、`packageSeqQueue.c`、`listlIb.c`、`common_prase.c` 未读 |
| `adapter/` | 5,117 | ✅ | MIG-01（概念 + 3 家样例） | **概念覆盖**，24 个厂商文件未逐个读 |
| `mqtt_emms2/` | 4,649 | ❌ | L | 描述完整，但**不在编译范围** |
| `libmodbus/` | 4,546 | ✅ | — | 第三方库，无需迁 |
| `cc_lc_com/` | 4,225 | ✅ | N（collector-api 全 API）、K（回调） | **部分**：`automatic.c`(491 行入口) 只读入口 |
| `ota_upgrade/` | 4,210 | ✅ | MIG-12 | **部分**：`modbus_grade.c`(2548) 只读头部 |
| `automatic_north/` | 3,601 | ✅ | E | ✅ 完整 |
| `opcua/` | 3,564 | ✅ | A.2 / MIG-11 / P（历史） | **部分**：`ua_client.c`（LC 从柜客户端）未读 |
| `alarm_control/` | 2,643 | ✅ | K | ✅ 完整 |
| `mqtt_dp/` | 1,899 | ❌ | — | **未覆盖 + 不编译** |
| `north_mqtt/` | 1,854 | ❌ | M | 描述完整，但**不在编译范围** |
| `frpc_proxy/` | 1,625 | ❌ | MIG-10（提及） | **未细读 + 不编译** |
| `iec104_server/` | 1,212 | ✅ | MIG-11 | ✅ 完整 |
| `snapshoot/` | 695 | ✅ | MIG-13 | ✅ |
| `mac_mul/` | 666 | ✅ | **无** | ❌ **未覆盖（但在编译）** |
| `log_module/` | 458 | ✅ | MIG-14（提及） | **部分** |
| `cloud/` | 246 | ❌ | — | 未覆盖 + 不编译 |
| `database/` | 83 | 条件 | MIG-13（TDengine 选项） | ✅ 概念 |

---

## 2. 顶层文件核查（20 个，21,741 行）

| 文件 | 行数 | 覆盖位置 | 状态 |
|---|---|---|---|
| `proto_forward.c` | 6,327 | P（生命周期）、O（调度）、N（callback） | ✅ 主干完整；`do_some_action_foreach_tag` 等遍历 API 未逐读 |
| `port_transf.c` | 6,125 | O（合并读/写优先）、Q（重试/离线） | ✅ 主干完整；DLT/CAN 分支细节部分 |
| `common.c` | 1,898 | A.1（类型/字节序表）、Q（帧间隔） | ✅ |
| `dlt645.c` | 1,272 | 附录 A.8（报文模板）、O | **部分**：广播抄表实现未细读 |
| `modbus_tcp_ser.c` | 1,067 | A.1（点表解析）、MIG-11 | ✅ |
| `hardware_monitor.c` | 742 | **无** | ❌ **未覆盖（编译中）**：CPU/内存/温度/磁盘监控 → MIG-14 |
| `protocol.c` | 691 | **无** | ❌ **未覆盖**：协议公共层（`protocol_Init_with_group`、`RAW_SOCK`） |
| `local_data_lasting.c` | 603 | MIG-13 | ✅ |
| `transparent.c` | 574 | **无** | ❌ **未覆盖（编译中）**：透传命令读写 → **直接关系 IEMS-01** |
| `virtual_bau.c` | 518 | J.1 | ✅ |
| `bms_map.c` | 282 | J.1.3（提过） | **部分**：厂商私有映射未细读 |
| `template_info.c` | 281 | **无** | ❌ 未覆盖：模板元信息 |
| `ups.c` | 257 | 仅协议枚举提到 | ❌ **未覆盖**：UPS 协议 |
| `cmdclient.c` | 232 | **无** | ❌ 未覆盖：内部命令行客户端（ubus 同构） |
| `ydt1363.c` | 221 | 仅协议枚举提到 | ❌ **未覆盖**：YDT1363 协议 |
| `custom.c` | 221 | 仅 `PROTOCOL_TYPE_CUSTOM` 提到 | ❌ **未覆盖**：自定义协议 |
| `multilanguage.c` | 169 | **无** | ❌ 未覆盖：i18n |
| `custom_fifo.c` | 161 | **无** | ❌ 未覆盖 |
| `proto_can_adp.c` | 91 | 仅协议枚举提到 | ❌ **未覆盖**：CAN 适配 |
| `config.c` | 9 | — | 空壳，无需覆盖 |

---

## 3. 结论：**没补齐**，还有 5 个真实缺口

按对迁移的影响排序：

| # | 缺口 | 行数 | 影响 | 处理 |
|---|---|---|---|---|
| 1 | `ems/channel_manage.c` + `channel_manage_ubus_service.c` | ~1,400 | **透传/调试与采集的互锁**（`channel_open_ex` / `request_pause` / `should_pause_by_port`），IEMS-01 必须与它对齐 | 附录 R |
| 2 | `transparent.c` + `protocol.c` 的 `RAW_SOCK` | 574 + 691 | 透传命令通道的真实实现，IEMS-01 的协议基础 | 附录 R |
| 3 | `ems/discover.c` | 505 | 多柜互相发现（广播 PCS 功率/K3/急停），MIG-10 的通信底座 | 附录 R |
| 4 | `ems/data_up.c` + `data_command.c` | ~2,200 | 云侧参数上下行（点号 ↔ 业务量），MIG-11 的参数表 | 附录 R（表结构）+ 待导出全表 |
| 5 | `mac_mul/`（`raw_sock.c`/`mac_protocol.c`） | 666 | 裸 socket 与 MAC 层收包，**所有通道的 I/O 底座** | 附录 R |
| 6 | `hardware_monitor.c` | 742 | 硬件健康 → MIG-14 诊断项 | 附录 R |
| 7 | `iot/dataProcessThread.c` / `http.c` / `upgrade.c` / `packageSeqQueue.c` | ~3,500 | PSD1000 通道的线程、HTTP 上传、分包队列 | ✅ 附录 S.1-S.5 |
| 8 | `opcua/ua_client.c` | ~800 | LC 从柜 UA 客户端 | ✅ 附录 S.7 |
| 9 | `ota_upgrade/modbus_grade.c` | 2,548 | 分包升级时序 | ✅ 附录 S.6（结构+契约；逐厂商帧格式仍需现场模板） |
| 10 | 协议小件：`ups.c`/`ydt1363.c`/`custom.c`/`proto_can_adp.c` | 790 | 4 类协议适配 | ✅ 附录 S.8 + MIG-01 协议清单 |

---

## 4. 与 issues 的对照（哪些 issue 因此要改）

| Issue | 需要补充 | 原因 |
|---|---|---|
| MIG-01 | 协议清单加 UPS / YDT1363 / CUSTOM / CAN 四类（当前只列了 MODBUS/DLT645/CAN） | §2 未覆盖项 |
| MIG-02 | 通道互锁以 `channel_manage` 的 port 状态为准（附录 R） | §3-1/2 |
| MIG-10 | 多柜发现用广播帧（附录 R），不是连接建立 | §3-3 |
| MIG-11 | **范围修正**：EMMS2/north_mqtt 是否在编译范围需现场确认；当前编译中只有 iec104 + modbus + opcua + ems/mqtt_north + iot | §0 |
| MIG-12 | 云端 OTA 走 `iot/`（已确认），分包细节在 `modbus_grade.c` 待补 | §3-9 |
| MIG-14 | 诊断项应含 `hardware_monitor` 的 CPU/内存/温度/磁盘 | §3-6 |
| 新 issue？ | 透传能力（`transparent.c` + `channel_manage`）已有 IEMS-01 承接，**不需要新开** | — |

---

## 5. 复核结论（一句话）

**全部已补齐**：业务主链路（附录 A-Q）+ 平台层（附录 R）+ iot/OTA/LC/协议小件（附录 S）。

仍有 3 类**无法从代码补齐、只能现场确认**的项：
1. `mqtt_emms2` / `north_mqtt` / `mqtt_dp` / `frpc_proxy` / `cloud` 是否在现场固件里（编译范围）
2. 现场资产：`*_MODBUS.json` 点表模板、`alarm_def.json` 的 10 条缺失文案、`emms2_alarm_disable_list.json`、完整点表（仓库样例仅 189 点）、云端参数号 200+ 条全表
3. 逐厂商实现细节：24 个 `adapter/*.c` 的私有写序列、`modbus_grade.c` 的逐厂商帧格式与延时



---


---

## #436 [REF-1] 证据附录 1/4：数据契约与协议（A/C/E/L）

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

## 证据附录 1/4：数据契约与协议

包含：`APPENDIX-A-DATA-CONTRACTS.md`、`APPENDIX-C-PROTOCOLS.md`、`APPENDIX-E-NORTH-GENERATOR.md`、`APPENDIX-L-EMMS2.md`

服务于 MIG-01 / MIG-08 / MIG-11 / MIG-12。

> 说明：内网 IP、云平台域名、样例 SN、MQTT 用户名已替换为占位符。


---

<!-- file: APPENDIX-A-DATA-CONTRACTS.md -->

# 附录 A：iems_v3 数据契约（迁移必读）

> 所有格式均来自仓库内真实文件 + 解析代码，非推测。标注 `待确认` 的是代码里没有明确语义的字段。

路径常量：配置根 `/app/config`，告警定义 `/app/alarminfo/alarm_def.json`，历史库 `/app/database/opc-history.db`。

---

## A.1 点表 `config/tag_addr_map.json`（Modbus 从站映射）

解析器：`src/modbus_tcp_ser.c:330-368`；结构体 `src/modbus_tcp_ser.h:23-47`。

```json
{
  "ver": 2,
  "server_port": 502,
  "pts": [{
    "addr": 1,
    "start_input_bits":      "10001",  "nb_input_bits": 19,
    "start_bits":            "20001",  "nb_bits": 14,
    "start_registers":       "40001",  "nb_registers": 64,
    "start_input_registers": "30001",  "nb_input_registers": 707,
    "pointInfo": [
      ["EMS.BMSLinkErr", 2, "10001", "bool", "A", 1],
      ["EMS.DemandThreshold1", 3, "40001", "int", "AB", 1]
    ]
  }]
}
```

| 字段 | 类型 | 语义 |
|---|---|---|
| `addr` | int | Modbus 从站地址 |
| `start_*` | string | 四个区起始地址，十进制或 `0x` 前缀（`common.c:362` `analysis_addr`） |
| `nb_*` | int | 四个区数量 |
| `pointInfo[i][0]` | string | 点位全名 `设备.点`（如 `EMS.SOCmax`） |
| `pointInfo[i][1]` | int | Modbus 功能码 1/2/3/4 |
| `pointInfo[i][2]` | string | 地址，十进制或 `0x` |
| `pointInfo[i][3]` | string | 数据类型 |
| `pointInfo[i][4]` | string | 字节序 |
| `pointInfo[i][5]` | float | 系数（工程值 = 原始值 × 系数） |

`data_type`（`src/common.c:193` `type_string[]`）：
`bool` `int` `uint` `float` `bits` `short` `ushort` `str`

`data_order`（`src/common.c:323` `order_string[]`）：
`A` `AB` `BA` `ABCD` `DCBA` `BADC` `CDAB` `ABCDEFGH` `GHEFCDAB` `BADCFEHG` `HGFEDCBA`

> 迁移注意：`pointInfo` 行最少校验 5 列（`POINT_INFO_DEAFIL_NUM`，`modbus_tcp_ser.h:14`），但解析器实际取到第 6 列（`p5` 系数）。移植实现必须按 6 列解析并在缺列时报错，否则系数静默变 0。

---

## A.2 IEC 104 点表 `config/iec104_config.json`

解析器：`src/iec104_server/iec104_server.c:960-1090`。

```json
{
  "ver": 2,
  "periodReportEnable": 0,
  "reportInterval": 1000,
  "pts": [{
    "commonAddr": 1,
    "pointInfo": [
      ["EMS.BmsLimited",       "1",     "bool", 1, 1.0],
      ["EMS.DemandThreshold1", "16385", "int",  1, 1.0]
    ]
  }]
}
```

| 字段 | 语义 |
|---|---|
| `commonAddr` | 公共地址（站地址） |
| `periodReportEnable` | 周期全量上报开关 |
| `reportInterval` | 周期上报间隔（毫秒） |
| `pointInfo[i][0]` | 点位名（与 A.1 同一命名空间） |
| `pointInfo[i][1]` | 信息体地址 IOA，字符串，可超 65535 |
| `pointInfo[i][2]` | 数据类型 |
| `pointInfo[i][3]` | **变化上报使能 `changeReport`（0/1）**，已由生成器源码确认（附录 E.3） |
| `pointInfo[i][4]` | 系数（样本恒为 1.0） |

> ⚠️ **两种格式并存**：仓库内 `config/iec104_config.json` 是扁平的 `pointInfo` 数组；运行时由 `automatic_north` 生成到 `/app/config/north/iec104_north_map.json` 的是**按类型分组**的嵌套结构（`pointInfo:[{type,points}]`），且 PCS/BMS/CELL/EMS 每设备独立 `commonAddr`。详见 [附录 E](https://github.com/cautonwong/EdgeC/issues/436) E.3。迁移前必须确认现场实际加载哪一个。

---

## A.3 设备清单 `config/device_config.json`

```json
{ "dev_class": [ { "type": "METER", "devs": [{
    "no": "GRID_METER", "name": "Grid_Meter", "type": "GRID",
    "channel": "RS485_1", "template": "METER_96j_MODBUS.json",
    "protocol": "modbus_rtu", "user_def": "frame_wgap=100;", "addr": "1"
}]}]}
```

| 字段 | 语义 |
|---|---|
| `dev_class[].type` | 设备大类：`METER` `PCS` `CELL` `BMS` `AC` `TMS` `OTHERS` `HYBRID` `SWB` |
| `devs[].no` | 设备唯一编号（点位名前缀来源） |
| `devs[].type` | 设备角色：`GRID` `PV` `DG` `PCS` …（策略取数依赖） |
| `devs[].channel` | 物理通道名，对应 A.4 |
| `devs[].template` | 点位模板文件名。**仓库内无模板本体**（含 git 历史），只有引用；命名规约形如 `METER_96j_MODBUS.json`、`BMS_协能_RACK_MODBUS.json`（见 `tools/auto_device_config.lua:2`） |
| `devs[].protocol` | `modbus_rtu` / `modbus_tcp` / `dlt645` / `can` … |
| `devs[].user_def` | 协议私有参数串，`key=value;` |
| `devs[].addr` | 从站地址（字符串） |

---

## A.4 通道配置 `config/port_config.json`

```json
{ "dev_cfg": {
    "uart": { "attr": [ { "name":"RS485_1","baud":9600,"data_bit":8,"stop_bit":1,"parity":"N" } ] },
    "lan":  { "attr": [ { "name":"lan","type":"static","ip":"10.0.0.1","mask":"255.255.255.0" } ] }
}}
```

---

## A.5 系统柜配置 `config/system_cfg.json`

| 字段 | 示例 | 语义 |
|---|---|---|
| `id` / `cnt_id` / `name` | `000000` / `def` / 默认柜名 | 柜标识 |
| `capacity` / `power` | 215 / 125 | 单柜容量 kWh / 功率 kW |
| `total_capacity` / `total_power` | 1000 / 125 | 多柜合计 |
| `en_lc` / `en_lc_ctrl` | 0 / 1 | 使能主从 / 使能主柜下发 |
| `mode` | 1 | 待确认（运行模式） |
| `mode_microgrid` | 2 | 微网拓扑，决定选 AC/DC/HYBRID 状态机（`micro_dev_model.c:6757-6762`） |
| `en_diesel_generator` | 1 | 柴发使能 |
| `en_photovoltaic` | 1 | 光伏使能 |
| `en_mains` | 1 | 市电使能 |
| `en_esc` / `en_swb` / `en_mcb` | 1 / 1 / 0 | 急停 / 开关板 / 主断路器使能 |
| `is_slave` | 0 | 从柜标记（从柜不参与策略） |

---

## A.6 EMS 参数 `config/ems_cfg.json`

| 字段 | 示例 | 语义 |
|---|---|---|
| `Pmlmax` | 1000 | 并网最大功率 kW（防逆流上限） |
| `K1` / `K2` | 100 / 100 | 待确认（DC 状态机分支条件） |
| `pv_mode` | 0 | 光伏控制模式 |
| `EnProtectDOD` | 1 | 使能 SOC 回差比例限幅（见附录 B.1） |
| `EnBmsAlarm` | 1 | BMS 告警参与控制 |
| `SOCmax` / `SOCmin` | 95 / 5 | SOC 上下限 % |
| `Pset` | 5 | 待确认（设定值） |
| `cab_power` | 100 | 单柜功率 kW |
| `Adjpreriod` | 5 | 功率调整周期（秒） |
| `EnPcsRpComp` | 0 | PCS 无功补偿 |
| `SleepMode` | 1 | 休眠模式 |
| `SetPcsPowerFactor` | 0.995 | PCS 目标功率因数 |
| `EnSocKeepMode` | 0 | 备电（SOC 保持）模式 |
| `SocKeepActiveSOC` | 50.0 | 备电触发 SOC % |
| `SocKeepMargin` | 5.0 | 备电回差 % |
| `SocKeepChargePower` | 0.0 | 备电补电功率 kW（0 = 默认） |

---

## A.7 电价 `config/price.json`

```json
{ "price": [ { "month":[1,2,3], "top":2.7, "peak":34.6, "flat":6.78, "valley":67.89 } ] }
```

按月分组，四段电价 `top` 尖 / `peak` 峰 / `flat` 平 / `valley` 谷，单位 元/kWh。
时段位图在同目录 `rate_fig.json`（见 A.8），二者共同决定分时策略。

---

## A.8 设备报文模板 `config/rate_fig.json`

字段槽位式编解码模板，按 `vendor + mode + agreement` 匹配：

```json
[ { "vendor":"COMMON", "mode":"COMMON", "agreement":"DLT645",
    "adapter":[0,1,2,3,4,5],
    "read_en":"true", "write_en":"true", "delay_time":500, "protocol":"A",
    "write": {
      "send_0": ["FEFEFEFE68000000000000681436333334373333333333333333",
                 "33","zone0_DAY","zone0_MON",
                 "645_CR","16"],
      "read_0": ["FEFEFEFE680000000000006894006416"]
    }}]
```

- `send_N` 数组中：十六进制常量串 = 固定字节；裸名字（`zone0_DAY`）= 待填字段槽位；`645_CR` = 校验位占位符。
- `adapter` = 适用设备适配类型列表；`delay_time` = 帧间延时（ms）。
- 这是 iems_v3 "厂商差异"的核心资产，24 个 `adapter/*.c` 的行为等效于这些模板的组合。迁移目标是转成 EdgeC driver injection 模板（MIG-01）。

---

## A.9 自动控制规则 `config/automatic_control.json`

```json
[ { "name": "EMS.IoProtect", "reset": 1, "resetValue": 0,
    "conditionInfo": [ { "actVal": 1,
      "conditionList": [
        { "mode": 0, "and_list": [
            {"name":"DIDO.DI3","condition":"=","value":1},
            {"name":"EMS.EnIoProtect","condition":"=","value":1} ] }
      ]}]}]
```

- 一条规则 = 一个被写点位（`name`）；
- `conditionInfo[]` = OR 分支，`actVal` = 满足时写入值；
- `conditionList[]` = 分支内的子条件组，`and_list[]` = 与条件；
- `condition` 支持 `=`（其它运算符待确认）；
- `reset=1` 时条件不成立回写 `resetValue`。

---

## A.10 北向 MQTT 配置

`config/stactrl_mqtt.json`：

| 字段 | 示例 | 语义 |
|---|---|---|
| `host` / `port` | 10.0.0.2 / 1883 | broker |
| `user` / `pass` | <mqtt-user> / **** | 认证 |
| `reportInterval` | 600 | 周期上报（秒） |
| `changeReportInterval` | 0 | 变化上报最小间隔（0 = 关闭节流） |
| `saveDisconnectData` | 1 | 断网缓存补传 |
| `enable_tls` | 0 | TLS |
| `disable_lz4` | 1 | 关闭 lz4 压缩 |

`config/north/mqtt_north_cfg.json`：

```json
{ "standard":[{"name":"iec104","index":0,"enable":0},{"name":"modbus","index":1,"enable":0}],
  "interval": {"EMS":60,"PCS":60,"BMS":60,"CELL":60,"DIDO":60,"AIRCOND":60} }
```

---

## A.11 系统运行参数 `config/proto_sys.json`

```json
{ "sample_rate":60, "data_persistence":1, "history_rolling":48,
  "snapshoot_interval":15, "db_update_interval":60 }
```

| 字段 | 语义 | 代码 |
|---|---|---|
| `sample_rate` | 采集周期（秒） | `ems/main.c:1288-1293` |
| `data_persistence` | 断电续传使能 | `:1301-1305` |
| `history_rolling` | 历史滚动保留（小时） | `:1319-1327` |
| `snapshoot_interval` | 快照间隔（秒），缺省按板型 15/30 | `:1306-1314` |
| `db_update_interval` | 持久化刷盘间隔（秒） | `:1333-1338` |

---

## A.12 计划表枚举（`calendar_config.h:18-40`）

| `CALENDAR_MODE` | 值 | 语义 |
|---|---|---|
| `MODE_IDLE` | 0 | 无控制 |
| `MODE_DEMAND_CTRL` | 1 | 需量控制时段 |
| `MODE_DEMAND_TOU` | 2 | 需量模式下非需量时段（按配置功率） |
| `MODE_TOU` | 3 | 分时（削峰填谷）时段 |

| `DELAY_TYPE_E` | 值 | 语义 |
|---|---|---|
| `DELAY_TYPE_NONE` | 0 | 无延迟 |
| `DELAY_TYPE_START` | 1 | 时段开始延迟 |
| `DELAY_TYPE_END` | 2 | 时段结束延迟 |
| `DELAY_TYPE_BOTH` | 3 | 两端延迟 |

---

## A.13 云侧参数号（`data_up.c:951-956`、`data_command.c:463-469`）

| 参数号 | 语义 |
|---|---|
| `20730` | 防逆流使能 |
| `20731` | 防逆流限制（余量） |

> 其余参数号成对出现在 `data_up.c` / `data_command.c`。迁移时用脚本从源码抽取成表，勿手抄。

---

## A.14 告警定义 `alarminfo/{zh_CN,en_US}/alarm_def.json`（**在仓库内**）

实测：`alarminfo/zh_CN/alarm_def.json` 3.17 MB / `en_US` 3.50 MB，**16 个 vendor_model、合计 3821 条告警**。

```json
{
  "lang": "zh_CN",
  "vendor_models": [
    {
      "type": "EMS", "vendor": "Livoltek", "model": "EMS",
      "tags": [
        {
          "tag": "Online",
          "alarmCode": 10000,
          "alarmInfo": "EMS控制器通讯故障",
          "categoryDisplay": "通讯",
          "severityDisplay": "严重",
          "entityTypeDisplay": "EMS控制器",
          "reasonCode": 0,
          "reason": "EMS控制器通讯故障",
          "additionalInfo": "",
          "additionalInfoParas": "",
          "solution": "排查现场网络,或者4G流量超上限"
        },
        {
          "tag": "NULL1", "alarmCode": 20000, "alarmInfo": "限功率运行告警",
          "categoryDisplay": "业务", "severityDisplay": "一般",
          "reason": "限功率运行告警",
          "additionalInfo": "设定功率%skw,当前电网功率%skw",
          "solution": "请确认工厂负载是否偏低,或者需量被限制,储能柜功率将被限制"
        }
      ]
    }
  ]
}
```

**告警条目 11 个字段**：`tag`、`alarmCode`、`alarmInfo`、`categoryDisplay`、`severityDisplay`、`entityTypeDisplay`、`reasonCode`、`reason`、`additionalInfo`、`additionalInfoParas`、`solution`。

| 字段 | 语义 |
|---|---|
| `tag` | 绑定的点位名（与点表同一命名空间，如 `Online`；占位 `NULL1/NULL2` 表示无绑定） |
| `alarmCode` | 告警码。**按段落编号**：`10000` 段=通讯、`20000` 段=业务 |
| `categoryDisplay` | 分类（通讯/业务/设备…） |
| `severityDisplay` | 等级（严重/一般/提示…） |
| `entityTypeDisplay` | 告警实体类型（EMS控制器/PCS/BMS…） |
| `reason` / `reasonCode` | 原因文案与码 |
| `additionalInfo` | 文案模板，`%s` 占位由运行值填充（例"设定功率%skw,当前电网功率%skw"） |
| `additionalInfoParas` | 附加参数 |
| `solution` | 处置建议 |

**16 个 vendor_model 的 type 分布**：`EMS`×1、`LC`×2、`PCS`×2、`BMS`×1、`METER`×1、`AC`×1、`DIDO`×1、`OTHERS`×1、`TMS`×1、`HUMITURE`×1、`PV`×2、`MPPT`×1、`HYBRID`×1。
EMS 条目 140 条，其余多为厂商占位（1 条）。

生成工具：`tools/alarm_excel_to_json.py`（Excel → 本 JSON）。

屏蔽清单：`/app/config/emms2_alarm_disable_list.json`（现场生成，仓库内无）。

> 运行时结构体 `alarm_info_t` 等（`alarm_define.h:83-190`）是**装载后**的内存模型；文件格式以上面这份为准。附录此前按结构体推断的描述已作废。

---

## A.16 从柜与云平台配置（三项）

### A.16.1 `config/lc/lc_cfg.json`（从柜/LC 柜配置）

```json
{"EnBmsAlarm":1,"EnProtectDOD":1,"BmsPowerLimit":0,"PcsAutoTurn":0,
 "PcsAutoTurnOffTime":0,"EnIoProtect":0,"SOCmax":95,"SOCmin":5,"PowerLimit":100,
 "TMSCtrlTempCold":0,"TMSCtrlTempHot":0,"TMSCtrlState":0,"AirCondStartStopCtrl":0,
 "singleMaxVoltage":4.2,"singleMinVoltage":2.5,"enSingleVoltage":0,
 "singleMaxVoltageErr":0.2,"singleMinVoltageErr":0.2,"SOCminErr":5, ...}
```

用途：从柜侧的 EMS 参数（与 `ems_cfg.json` 部分重叠但独立）。`singleMaxVoltage`/`singleMinVoltage` 是电芯电压边界（V），`*Err` 是回差。

### A.16.2 `config/lc_devs/LCn/lc_user_cfg.json`（从柜用户参数表）

```json
[{"type":1,"name":"PowerLimit","double_value":125},
 {"type":1,"name":"Installedcab_coeff","double_value":125}]
```

`type` = 1 表示 double；`name` 对应点位名。每个从柜一份。

### A.16.3 `config/HXD610.json`（第三方云 MQTT）

```json
{"devID":"SN-EXAMPLE","clientID":"SN-EXAMPLE","protocol":"MQTT_Send",
 "mainIP":"<cloud-host>","portnum":8096,"username":"","password":"",
 "certEnable":1,"cafilePath":"/root/cert/serverca.pem",
 "certfilePath":"/root/cert/client.pem","keyfilePath":"/root/cert/client.key",
 "httpsCa":"/root/cert/httpsca.pem","keepAlive":30}
```

> `devID`/`clientID` 在仓库里是样例值，现场按设备 SN 下发。

---

## A.15 点位读写标志

点表第二列是 Modbus 功能码（1/2/3/4），**不是**读写标志。点位是否可写由 `protocol_type` 与设备模板决定（`src/tag.h:86-102`）。

> 迁移前需补一份"点位可写性表"：从 `adapter/*.c` 的 set_* 接口反查哪些点位真的会被下发。这是 MIG-01 的开工前置。



---

<!-- file: APPENDIX-C-PROTOCOLS.md -->

# 附录 C：北向 / 云侧协议报文（逐字段）

> 来源：`src/iot/mqtt.c:270-420`（主题表）、`src/iot/msg.c:2487-2620`（组包）、`src/iot/ems_upgrade.c:1349-1500`（策略下发）、`src/ems/jsonct.c:714-860`（计划表落盘）。

---

## C.1 云侧主题全表（`/v1/iems/did/...`）

下行（云端 → 设备），`did` 会替换为设备 ID：

| 消息键 | 主题 | 载荷字段（原文） |
|---|---|---|
| `C_psd1000_device_init` | `/v1/iems/did/down/init` | `[{devicesn, devicetype, baud, deviceaddr, tasks:[{pointids:[10,20,30], upin}], points:[{pointid, funcode, cache, cachein, nup, size, offset, type, endian, mode, zero, death_percent, death_abs, limit_max, limit_min, mutan_abs, mutan_percent, k, b}]}]` |
| `C_psd1000_command_set` | `/v1/iems/did/down/command` | `{deviceaddr, devicesn, optype:"w/r", pointid, time, value}` |
| `C_psd1000_hisdata_query` | `/v1/iems/did/down/hisdata` | `{daddr, logtype, st, et, filurl}` |
| `C_psd1000_log_query` | `/v1/iems/did/down/log` | `{daddr, logtype, st, et, filurl}` |
| `C_psd1000_invert_log_query` | `/v1/iems/did/down/invertlog` | `{daddr, logtype, st, et}` |
| `C_psd1000_comm_config_query` | `/v1/iems/did/down/search_comm` | `{GPRS_parameters:[apn, dail_No, dail_username, dail_passwd, dail_type], value:[CMNET, *99#, CARD, CARD, none]}` |
| `C_psd1000_comm_config_update` | `/v1/iems/did/down/update_comm` | 同上 |
| `C_psd1000_business_config_query` | `/v1/iems/did/down/search_business` | `{power_ctrl:[output, threshold_value, unit]}` |
| `C_psd1000_business_config_update` | `/v1/iems/did/down/update_business` | `{power_ctrl:[...], value:[enable, "0", kW]}` |
| `C_psd1000_firmware_update` | `/v1/iems/did/down/firmware` | `{type, url, md5, daddr, firmtype, firmsize}` |
| `C_psd1000_device_all` | `/v1/iems/did/down/#` | 通配符订阅全部下行 |
| `C_psd1000_iemsStrategy_config` | `/v1/iems/did/down/strategy` | 策略配置（JSON，见 C.4） |
| `C_psd1000_iemsStrategy_newStTou` | `/v1/iems/did/down/newStTou` | **LZ4 压缩帧**（见 C.3） |
| `C_psd1000_iemsStrategy_newStDemand` | `/v1/iems/did/down/newStDemand` | **LZ4 压缩帧**（见 C.3） |
| `C_active_disconnect` | `/v1/iems/did/down/debug` | 调试断连 |

上行（设备 → 云端）：

| 消息键 | 主题 | 载荷 |
|---|---|---|
| `E_psd1000_realtime_data_report` | `/v1/iems/did/up/data` | 见 C.2 |
| `E_psd1000_history_data_report` | `/v1/iems/did/up/hisdata` | 同 C.2 结构 |
| `E_psd1000_realtime_compressData_report` | `/v1/iems/did/up/compressData` | LZ4 压缩后的 C.2 |
| `E_psd1000_history_compressData_report` | `/v1/iems/did/up/compressHisData` | 同上 |
| `E_psd1000_command_response` | `/v1/iems/did/up/command` | `{deviceaddr, devicesn, points:[]}` |
| `E_psd1000_init_info_report` | `/v1/iems/did/up/basedata` | `{dongletype, donglertype, dongversion, dongsytime, devicenum, devicenettype, devices:[], isorinit}` |
| `E_psd1000_device_init_response` | `/v1/iems/did/up/init` | `{daddr, time, addr, len, value, fc, Result}` |
| `E_psd1000_log_query_response` | `/v1/iems/did/up/log` | `{daddr, logtype, st, et, filurl}` |
| `E_psd1000_firmware_update_response` | `/v1/iems/did/up/firmware` | `{daddr, firmtype, time, result}` |
| `E_psd1000_iemsStrategy_config_response` | `/v1/iems/did/up/strategy` | `{"result":"<int>"}` |
| `E_psd1000_viriems_*` | `.../up/data`、`.../up/hisdata` | 虚拟 EMS 数据，结构同 C.2 |

另有通用 IOT 主题族：`/v1/did/info/get`、`/v1/did/ntp/{set,response}`、`/v1/did/properties/{set,get}`、`/v1/did/properties/history/get`、`/v1/did/functions/call`、`/v1/did/agent/*`（`mqtt.c:270-281`）。

---

## C.2 实时数据上报载荷（`msg.c:2487-2620`）

```json
{
  "devicesn": "<设备SN>",
  "devicetype": "<设备类型>",
  "deviceaddr": "<从站地址，字符串>",
  "time": "<设备截面时间，秒>",
  "uptime": "<发送时刻，毫秒时间戳>",
  "value": [
    {"pointid": "<点位序号，字符串>", "value": "<数值，字符串>", "offset": "<...>"}
  ]
}
```

规则：
- **每包最多 200 点**（`maxPointsPerPackage = 200`，`:2491`），超过则拆多包，每包之间 `usleep(10ms)`（`:3305`）。
- `value` 一律是**字符串**，不是数字。
- 缩放由 `pointposition` 决定（`:2585-2603`）：
  - `pointposition < 0` → 小数位 = `min(实际小数位数, |pointposition|)`，按 `%.*lf` 格式化，值 = `raw × 10^pointposition`
  - `pointposition == 0` → 整数
  - `pointposition > 0` → 整数，值 = `raw × 10^pointposition`
- `type == 2` 的点是字符串点，直接拷 `length` 字节。

> 迁移注意：`value` 用字符串是历史包袱，EdgeC 若改数值类型，云端解析会失败 —— 必须保持字符串，或在 MQTT 驱动里做序列化适配。

---

## C.3 计划表下发：`newStTou` / `newStDemand`（`ems_upgrade.c:1349-1500`）

**二进制帧格式**（不是纯 JSON！）：

```
+----------------+---------------------------+
| 4 字节大端长度  | LZ4 压缩的 JSON 字节流      |
| (解压后长度)    | (长度 = payloadlen - 4)    |
+----------------+---------------------------+
```

处理流程（`:1351-1425`）：
1. 读前 4 字节，按大端拼出 `lz4len`（解压后长度）
2. `LZ4_decompress_safe(payload+4, buf, payloadlen-4, lz4len+1)`
3. `cJSON_Parse` → `save_newStTou_to_file(root)` 写文件
4. 回包 `{"result":"0"}`（成功）到 `/v1/iems/did/up/strategy`

前置开关：`emms2_write_operation_enabled()` 为假时直接忽略并回 `result = -2`。

落盘路径（`jsonct.h:9-14`）：

| 内容 | 路径 |
|---|---|
| 全年计划 | `/app/config/strategy_plan.json` |
| 远端分时计划 | `/app/config/remote_tou_period_config.json` |
| 远端需量计划 | `/app/config/remote_demand_period_config.json` |

---

## C.4 计划表 JSON 结构（`jsonct.c:786-859` 解析器反推）

```json
[
  {
    "Date": "2025-06-01",
    "socUp": 95,
    "socLow": 10,
    "schedule": [
      {"startTime": "8:0",  "endTime": "11:30", "power": 50},
      {"startTime": "13:0", "endTime": "17:0",  "power": -40}
    ]
  }
]
```

| 字段 | 类型 | 约束 |
|---|---|---|
| 顶层 | 数组 | 最多 `MAX_DAY_YEAR = 366` 条（一天一条） |
| `Date` | string | `YYYY-MM-DD`，用 `sscanf("%d-%d-%d")` 解析，失败即整包返回 -1 |
| `socUp` / `socLow` | int | 复用给当天所有时段；缺省 -1（不限制） |
| `schedule` | 数组 | 最多 `NUM_TOU_SEG_MAX = 10` 段/天 |
| `schedule[].startTime` / `endTime` | string | `"H:M"`，`sscanf("%d:%d")` |
| `schedule[].power` | int | 正=放电，负=充电（与全局符号约定一致） |

代码里被**强制覆盖**的字段（源文件没有）：
- `RePower = 0`（`:851`）
- 每段的 `SocUp / SocLower = -1`（`:852-853`），只用顶层 `socUp/socLow`

> 迁移要保留的是**覆盖后的行为结果**（`RePower` 视为 0、段内 SOC 视为 -1），而不是这两行赋值代码本身。

---

## C.5 需量计划 `demand_param`（`jsonct.c:694-712`）

```c
typedef struct { int StHour; int StMin; ... } demand_seg_t;
usercfg_variant_t.demand_param.tou_seg[NUM_DEMAND_MAX]   // NUM_DEMAND_MAX = 1
```

- 当前只支持 **1 个**需量窗口（`NUM_DEMAND_MAX = 1`）
- 命中判定：`start < now ≤ end`（左开右闭，`:704`）
- 未命中返回 -1，调用方按"无配置时段，默认待机 0 功率"处理（`strategy_demand_ctrl.c:1994-1997`）

---

## C.6 移植检查表

| 项 | 必须与旧版一致 | 说明 |
|---|---|---|
| 主题字符串 | ✅ | 云端按主题路由，改一个字符即失联 |
| `value` 元素是字符串 | ✅ | 类型变则云端解析失败 |
| 200 点/包 | ✅ | 多包顺序与 10ms 间隔 |
| LZ4 帧头大端 | ✅ | 端序错则解压失败 |
| 计划表文件路径 | ⚠️ | EdgeC 可改路径，但需同步运维脚本 |
| `RePower=0` 覆盖 | ✅ | 否则限制逻辑不同 |
| `{"result":"N"}` 回包 | ✅ | 云端靠它判断下发成功 |



---

<!-- file: APPENDIX-E-NORTH-GENERATOR.md -->

# 附录 E：北向配置生成器（`automatic_north`）

> 来源：`src/automatic_north/{north_automatic,iec104_create,modbus_create,mqtt_create,base_tag_sort,xlsx_api}.c`

**重要纠正**：这个模块不是"读 Excel 生成配置"，而是**从内部点表生成三套北向配置 + 反向导出 Excel 说明书**。Excel 是产物，不是输入。

---

## E.1 设备类（`north_automatic.c:48-64`，共 15 类）

| 类名 | 含义 |
|---|---|
| `EMS` | 能量管理系统本体 |
| `PCS` | 变流器 |
| `BMS` | 电池主控 |
| `CELL` | 电芯 |
| `GRID_METER` | 电网表（关口） |
| `PCS_METER` | 储能表 |
| `TRAS_LV_METER` | 需量表（变压器低压侧） |
| `LOAD_METER` | 负载表 |
| `PV_METER` | 光伏表 |
| `OTHERS_METER` | 其他表 |
| `DIDO` | 干接点 |
| `AIRCOND` | 空调 |
| `TMS` | 液冷机 |
| `PV` | 光伏逆变器 |
| `OTHERS` | 其他 |

匹配用 `compatible[]` 别名数组（`match_by_class_type`），匹配成功会把 `class_type` 重写为规范名（`iec104_create.c:109`）。

---

## E.2 三类点位（IEC 104 语义）

| 类型键 | 含义 | 地址字段 |
|---|---|---|
| `RemotePoint` | 遥信 | `addr` |
| `RemoteMeas` | 遥测 | `addr_S`（短浮点地址，单独一套） |
| `RemoteCtrl` | 遥控 | `addr` |
| `RemoteRegu` | 遥调 | `addr` |

**遥测用独立的地址空间 `addr_S`**，不是 `addr` —— 迁移时若只留一套地址会撞车。

---

## E.3 生成的 IEC 104 配置 `/app/config/north/iec104_north_map.json`

```json
{
  "ver": 2,
  "server_port": 2404,
  "periodReportEnable": 0,
  "reportInterval": 1000,
  "pts": [
    {
      "commonAddr": 1,
      "pointInfo": [
        { "type": "RemotePoint", "points": [["EMS.BmsLimited", "1", "bool", 1, 1.0]] },
        { "type": "RemoteMeas",  "points": [["EMS.SOC",        "16385", "float", 1, 0.1]] },
        { "type": "RemoteCtrl",  "points": [["EMS.OnOff",      "24577", "bool", 0, 1.0]] },
        { "type": "RemoteRegu",  "points": [["EMS.Pmlmax",     "28673", "int", 0, 1.0]] }
      ]
    }
  ]
}
```

**points 元素 5 列**（`iec104_create.c:274-301`）：

| 序号 | 字段 | 类型 | 说明 |
|---|---|---|---|
| 0 | 点名 | string | `dev_tag_name` |
| 1 | IOA | **string** | `addr` 或 `addr_S`，十进制字符串，可 >65535 |
| 2 | 数据类型 | string | `type_string[]`，见附录 A.1 |
| 3 | `changeReport` | **number** | 变化上报使能（0/1）——**附录 A.2 中"第 4 列待确认"即此项** |
| 4 | `coefficient` | number | 系数 |

`commonAddr` 的分配规则（`iec104_create.c:330-392`）：
- `PCS` / `BMS` / `CELL` / `EMS`：**每个设备一个 commonAddr**，取设备的 `addr`
- 其它类（各类型电表、DIDO、空调等）：**每个类一个 commonAddr**，同类设备共享

> 注意：这与仓库里的静态样本 `config/iec104_config.json`（扁平 pointInfo、无 type 分组）**不是同一格式**。静态样本是旧格式/手工维护版，运行时生成的是上面这份。迁移要问清现场实际加载哪一个。

---

## E.4 生成的 Modbus 配置 `/app/config/north/modbus_north_map.json`

结构与附录 A.1 完全一致（`addr` + 四区 start/nb + `pointInfo` 6 列数组），差异：
- `addr` 同样按"PCS/BMS/CELL 每设备一个，其它按类"分配（`modbus_create.c:294-346`）
- 四区起始地址字符串由内部分配器算出（`start_bits`/`start_input_bits`/`start_registers`/`start_input_registers`）

---

## E.5 生成的 MQTT 配置 `/app/config/north/mqtt_north_map.json`

```json
{
  "dev_class": [
    {
      "class_type": "PCS",
      "name": "变流器",
      "devs": [
        {
          "no": "PCS1",
          "name": "PCS-1",
          "tag_info": [["PCS.Power", "realdata", "F32"]]
        }
      ]
    }
  ]
}
```

**tag_info 元素 3 列**（`mqtt_create.c:155,168-197`）：

| 序号 | 字段 | 取值 |
|---|---|---|
| 0 | 点名 | tag 名 |
| 1 | property | `realdata` / `system` / `alarm` |
| 2 | data_type | `I32` / `F32`（只有两种！） |

> 只有 I32/F32 两种类型，bool 点也必须折成 I32。迁移时若直接透传原类型，云端解析会错。

---

## E.6 容量常量（`north_automatic.h:38-64`）

| 常量 | 值 | 含义 |
|---|---|---|
| `IEC104_RP_RESERVE` | 500 | 遥信预留地址数 |
| `IEC104_RM_RESERVE` | 300 | 遥测预留 |
| `IEC104_RC_RESERVE` | 20 | 遥控预留 |
| `IEC104_RR_RESERVE` | 500 | 遥调预留 |
| `MODBUS_RESERVE` | 500 | Modbus 预留 |
| `SPECIAL_LIMIT` | 32 | 特殊点上限 |
| `SORT_LIMIT` | 128 | 固定点位上限 |
| `ITEM_NUM` / `TAG_NUM` | 1536 | 单设备点上限（1024+512） |
| `DEV_NUM` / `SHEET_DEV_NUM` | 64 | 单表设备数 |
| `CLASS_NUM` / `XLSX_SHEET_NUM` | 32 | 类数 / 工作表数 |
| `DEV_BETWEEN_ROW` | 10 | Excel 行间距 |

> 这些上限是**硬编码**的，现网设备超过 1536 点会静默截断 —— 迁移必须先确认现网最大点数。

---

## E.7 输出位置

| 产物 | 路径 |
|---|---|
| 配置文件 | `/app/config/north/{iec104,modbustcp,mqtt}_north_map.json` |
| 临时生成 | `/app/temp/{mqtt,modbustcp,iec104}_north`（`north_automatic.c:132`） |
| Excel 说明书 | `/opt/elect_resources/resources/app/web/dist/exdata/{iec104,modbustcp,mqtt}.xlsx` |
| 设备地址表 | `dev_addr_info.json` |

Excel 通过 `xlsx_api.c` 写出（`write_string_cell` / `merge_cells` / `set_column_width`），用于交付给业主做点表确认，**不参与运行时**。

---

## E.8 迁移任务拆解

| 子任务 | 落点 | 备注 |
|---|---|---|
| 类匹配 + 别名归一 | `iems_north_class_match()` | 15 类 + compatible 别名表要完整搬 |
| 地址分配器（三协议各自一套 + 遥测独立空间） | `iems_north_addr_alloc()` | 区段起始、预留、跨设备递增 |
| 三份配置序列化 | `cmd/iems/north_*.c` | 严格按 E.3/E.4/E.5 格式 |
| Excel 导出 | 可选，能省则省 | 若业主不再要 Excel，可砍 |
| 触发时机 | 点位表变更后 | 旧版在点表加载后生成 |

## E.9 验收

- [ ] 用同一份设备/点位清单，新旧生成器输出三份配置，JSON 结构逐键 diff 为空（顺序除外）。
- [ ] `PCS/BMS/CELL/EMS` 的 commonAddr 与设备地址一一对应；其它类同类共享，抽查 3 类。
- [ ] 遥测 IOA 落在 `addr_S` 空间，与遥信/遥控不重叠（用脚本断言无交集）。
- [ ] MQTT 的 `tag_info` 第三列只出现 `I32`/`F32`。
- [ ] 超过 1536 点时给出显式错误，不静默截断。



---

<!-- file: APPENDIX-L-EMMS2.md -->

# 附录 L：云平台北向 EMMS2（`mqtt_emms2`）

> 来源：`src/mqtt_emms2/mqtt_emms2.{c,h}`（**3929 + 400 行**）、`config/HXD610.json`、`config/stactrl_mqtt.json`、`config/mqtt_pub_dev_list.json`。
>
> 这是 iems_v3 里**最大的北向通道**，与 `ems/mqtt_north.c`（简化版）和 `iot/`（PSD1000 协议）是三套并行的云侧协议，之前被低估。

---

## L.1 三套云侧北向的分工

| 模块 | 行数 | 配置 | 协议风格 | 用途 |
|---|---|---|---|---|
| `ems/mqtt_north.c` | 1108 | `north/mqtt_north_cfg.json` | 简化周期上报 | 轻量对接 |
| `iot/`（mqtt.c + msg.c） | 6360+ | `stactrl_mqtt.json` | `/v1/iems/did/...` REST 风格 | PSD1000 标准平台 |
| **`mqtt_emms2/`** | **3929** | `HXD610.json` + `stactrl_mqtt.json` + `mqtt_pub_dev_list.json` | `emms2/...` 信封式 | **主用云平台（Livoltek/华信）** |

三者**可同时存在**（`MQTT_EMMS2_MAX_THREAD_NUM = 4`，多实例），按 `station_id` 区分（`mqtt_emms2` / `mqtt_stactrl`）。

---

## L.2 主题方案

```
emms2/{方向}/{SN}/{funcId}
```

| 方向常量 | 值 | 语义 |
|---|---|---|
| `TYPE_POST` | `LcPost` | 设备 → 平台：数据上报/告警/心跳/登录 |
| `TYPE_POST_RESP` | `LcPostResp` | 平台 → 设备：上报回应 |
| `TYPE_GET` | `Get` | 平台 → 设备：召测（配置表/参数/告警同步） |
| `TYPE_GET_RESP` | `GetResp` | 设备应答 |
| `TYPE_SET` | `Set` | 平台 → 设备：控制指令 |
| `TYPE_SET_RESP` | `SetResp` | 设备应答 |

示例：`emms2/LcPost/<SN>/Telemetry`、`emms2/SetResp/<SN>/Telecontrol`。

---

## L.3 报文信封（`package_based_field`，`:493-502`）

```c
sprintf(dist, "{\"funcId\":\"%s\",\"lcSN\":\"%s\",\"seq\": %d,\"time\":%ld,%s}",
        functionId, var->topic_sn, seq_t, time(NULL), ExData);
```

```json
{"funcId":"Telemetry","lcSN":"SN0001","seq":12,"time":1732356000,"EMS.SOC":87,"EMS.PCS_Power":-45.20, ...}
```

要点：
- `seq` **自动递增**（传 0 时用 `var->seq++`），用于平台侧去重与断点续传
- `time` 是 **秒**级 epoch
- 业务数据**平铺在顶层**（不是 `data` 子对象），以点名为 key
- 整型按 `%ld`、浮点按 **`%.2f`**（`TAG_INFO_TO_STRING`，`:78-85`）

应答格式（`write_response`，`:504-517`）：

```json
{"funcId":"Telecontrol","lcSN":"SN0001","seq":12,"time":1732356000,"result":0}
```

---

## L.4 funcId 全表（`mqtt_emms2.h:98-130`）

| funcId | 语义 |
|---|---|
| `Login` / `HeartBeat` | 登录 / 心跳（心跳 3 次无回应判离线） |
| `DeviceInfo` | 设备信息 |
| `Schedule` | 计划 |
| `Telemetry` | 遥测（EMS 全部只读点） |
| `Telecontrol` | 遥调（EMS 全部读写点） |
| `SubTelemetry` / `SubTelecontrol` | 子设备遥测 / 遥调（按 `messages` 里的设备清单查询） |
| `ContinueData` | 断点续传 |
| `Alarm` / `AllAlarm` / `AlarmDisable` | 告警 / 全量告警 / 告警屏蔽 |
| `History` | 历史数据 |
| `Log` | 日志 |
| `Template` / `Alarmfile` | 模板 / 告警文件下发 |
| `AccidentConfig` / `AccidentCreateUpload` / `AccidentUploadInfo` / `AccidentFinishUpload` / `AccidentClear` | 事故录波（`EN_ACCIDENT` 编译开关） |
| `SetRate` / `GetMultiRate` | 费率设置 / 多费率查询（`src/rate/rate.c`） |
| `ProxyFrpc` | 反向代理（frpc 隧道下发） |
| `OtaUpdate` / `Upgrade` / `Progress` | OTA / 升级 / 进度 |
| `Config` / `Monitor` / `LcInfo` / `CabinetInfo` | 配置 / 监视 / 柜信息 |

> `ProxyFrpc` 说明 **frpc 隧道地址是云端下发的**，不是本地静态配置 —— 这对 MIG-10（主从）的部署理解很关键。

---

## L.5 数据来源与发布清单

| 配置 | 作用 |
|---|---|
| `mqtt_pub_dev_list.json` | **发布白名单**：只上报清单里的设备/tag（见 `pub_dev_list_t{tag_pub_list}`，`mqtt_emms2.h:209-214`） |
| `HXD610.json` | 云平台连接（`protocol: MQTT_Send`、`mainIP`、`portnum`、证书三件套、`keepAlive`） |
| `stactrl_mqtt.json` | 站控连接 + 上报节拍 |

`mqtt_pub_dev_list.json` 的结构决定了现场实际上报哪些点，迁移时**必须整份搬**，否则云端看到的点集变化。

---

## L.6 离线缓存与断点续传

| 参数 | 行为 | 代码 |
|---|---|---|
| `saveDisconnectData = 1` | 发布失败或等待超时时**存本地** | `:2945` |
| `saveDisconnectData = 1` | `offlinecount > 3`（三次心跳无回应）判离线 | `:3519` |
| `saveDisconnectData = 0` | 按 `reportInterval` 周期上报，不缓存 | `:3512` |
| `changeReportInterval` | 变化上报最小间隔，**0 = 关闭变化上报** | `mqtt_emms2.h:196` |
| `disable_lz4` | 关闭 lz4 压缩 | `:199` |
| `tls` + `/app/cert/mqtt_{server_cacert,client_cert,client_key}.pem` | mTLS | `:26-28` |

历史数据本地库：`/app/database/emms2_history*`（`EMMS2_HISTORY_DB_PRE`，`:33`），CSV 落地路径 `%s/%s/%s.csv`（`get_history_dir()/date/no`，`:636`）。

---

## L.7 迁移映射

| iems_v3 | EdgeC |
|---|---|
| `emms2/{方向}/{SN}/{funcId}` 主题 | 北向驱动保留原样（云端按主题路由） |
| `{funcId, lcSN, seq, time, ...business}` 信封 | 序列化器，`seq` 需持久化以支持断点续传 |
| 业务数据平铺顶层 + `%.2f` | 浮点固定 2 位；整型 `%ld` |
| `mqtt_pub_dev_list.json` 白名单 | 上报清单配置（必须整份搬） |
| `ProxyFrpc` 下发隧道 | 隧道配置来源改为云端下发 |
| `saveDisconnectData` 缓存 + `ContinueData` | 本地缓存队列 + 续传协议 |
| 多实例（最多 4，按 station_id） | 每个 station 一个驱动实例 |

---

## L.8 验收

- [ ] 主题与信封格式与旧版**逐字节一致**（协议兼容要求，非实现照搬；`funcId`/`lcSN`/`seq`/`time` 顺序不可变）。
- [ ] 浮点 2 位小数、整型无小数点（对比抓包）。
- [ ] `seq` 重启后不回退、不重复（断点续传依赖）。
- [ ] 心跳 3 次无回应判离线，恢复后补传缓存数据。
- [ ] `mqtt_pub_dev_list.json` 整份导入后，上报点集与旧版一致（点集 diff 为空）。
- [ ] `ProxyFrpc` 下发的隧道地址能生效（不依赖本地静态配置）。
- [ ] 两个 station（`mqtt_emms2` / `mqtt_stactrl`）可同时在线，互不干扰。



---


---

## #437 [REF-2] 证据附录 2/4：算法与控制（B/D/F/G/H）

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

## 证据附录 2/4：算法与控制

包含：`APPENDIX-B-ALGORITHMS.md`、`APPENDIX-D-POWER-DISPATCH.md`、`APPENDIX-F-PERIOD-PID.md`、`APPENDIX-G-LIMITS-HYBRID.md`、`APPENDIX-H-UPLINK-TOPOLOGY.md`

服务于 MIG-04 / MIG-05 / MIG-06。


---

<!-- file: APPENDIX-B-ALGORITHMS.md -->

# 附录 B：iems_v3 控制算法（逐条可复现）

> 所有公式、常量、分支条件均抄自源码并附行号。迁移时**必须**先建单测把这些**行为**钉住，再看 EdgeC 里如何实现（实现手段不照搬，见 PRD「迁移边界」）。功率符号约定：**充电为负，放电为正**（`strategy_basic.h:42` `IS_CHARGE_NEW(p) (p < -0.5)`）。

---

## B.1 SOC 限幅（PCS 可用充放电功率）——`micro_dev_model.c:1762-1811`

```
BMS_protect_to_ctrl_PCS(SOC, SOC_min, SOC_max, &pcs_discharge, &pcs_charge,
                        out_power_discharge, out_power_charge, flag)

SOC_max  = clamp(SOC_max, 0, 100)
SOC_min  = max(SOC_min, 0)
return_soc_max = SOC_max + SOCmaxReturnDiff
return_soc_min = SOC_min + SOCminReturnDiff

if (!microgrid_ctrl.en_DOD) {                 # ems_cfg.json EnProtectDOD = 0
    pcs_discharge =  |out_power_discharge|
    pcs_charge    = -|out_power_charge|
    return
}

if      (SOC <= SOC_min)                    : pcs_discharge = 0;                                        pcs_charge = -|out_charge|      # 禁放
else if (SOC >= return_soc_max)             : pcs_discharge = |out_discharge|;                          pcs_charge = 0                 # 禁充
else if (SOC <= return_soc_min && SOC > SOC_min) : pcs_discharge = |out_discharge| * (SOC - SOC_min) / SOCminReturnDiff;  pcs_charge = -|out_charge|
else                                        : pcs_discharge = |out_discharge|;                          pcs_charge = -|out_charge|
```

要点：
- 只有**放电**侧按 SOC 比例衰减；充电侧在 `SOC > SOC_min` 时始终给满（因为充电会把 SOC 拉回安全区）。
- 衰减系数 `(SOC - SOC_min) / SOCminReturnDiff`，SOC 恰好等于 `SOC_min` 时为 0。
- `SOCmaxReturnDiff` / `SOCminReturnDiff` 来自 `microgrid_ctrl`，不在 `ems_cfg.json` 中（后者只有 `SOCmax/SOCmin/EnProtectDOD`）。

**数值示例**：`SOC=8, SOC_min=5, SOCmaxReturnDiff=5 → return_soc_max=100, return_soc_min=10`，则
`pcs_discharge = out_discharge × (8-5)/5 = 0.6 × out_discharge`。

---

## B.2 SOC 归中（把 SOC 拉回目标值）——`micro_dev_model.c:1665-1750`

```
homingAlgorithmSOC(soc, soc_min, soc_max, SOCReturnDiff, dis_max, cha_max, *RTM_EN)

if (SOCReturnDiff <= 0) SOCReturnDiff = 5
RTM_min_SOC = soc_max - SOCReturnDiff
RTM_max_SOC = soc_max + SOCReturnDiff        # 注意：两侧都锚在 soc_max，非对称于 SOCmin
if (en_DOD) 两者 clamp 到 [0,100]
if (RTM_min_SOC > RTM_max_SOC) { RTM_min_SOC = 10; RTM_max_SOC = 90 }   # 参数非法回默认

状态机:
  RTM_EN == 0 时:  soc <= RTM_min_SOC → RTM_EN = 1 ;  soc >= RTM_max_SOC → RTM_EN = 2
  RTM_EN == 1 且 soc >= soc_max → RTM_EN = 0，返回 0
  RTM_EN == 2 且 soc <= soc_max → RTM_EN = 0，返回 0
  RTM_EN 期间: soc > soc_max → 返回 dis_max（放电，正向）
               soc <= soc_max → 返回 cha_max（充电，负向，代码里再做 >0 归零）
```

> **迁移必须原样保留的怪点**：`RTM_min_SOC` 用的是 `soc_max - diff`，不是 `soc_min + diff`。改成"更合理"的写法会让现场行为与旧版不一致。

---

## B.3 防逆流窗口算法——`micro_dev_model.c:1845-2057`

参数：`WINDOW_SIZE = 10`（固定，注释明确说明不可配置，`:1823`）。
输入：`grid_power` 关口功率(kW)、`anti_reflux` 余量(kW)、`filter` 滤波带宽(kW)、`pcs_max_output`/`pcs_min_output`、`pcs_output` 实际输出、`flag`（1=复位窗口）。

内部静态状态：`arr[10]` 关口功率窗、`cnt` 写指针、`min` 当前底限、`pcs_power` 期望功率、`anti_reflux_EN`、`anti_reflux_cnt`、`time_new`、`delay_cnt`、`pcs_output_last`。

```
每次调用:
  pcs_power = clamp(pcs_power, pcs_min_output, pcs_max_output)

  if (grid_power != arr[cnt] || now - time_new > 10 || (grid_power < anti_reflux && grid_power >= 0 && anti_reflux_EN))
  {
      if (now - time_new > 10) { en_over_time = 1; arr[0..9] = grid_power }   # 超时全窗覆盖
      if (grid_power != arr[cnt]) { time_new = now; delay_cnt = 0 }
      cnt = (cnt + 1) % 10
      arr[cnt] = grid_power
      arr_min = min(arr)             # 且若 grid_power<0 或 anti_reflux_EN，先把全窗覆盖成 grid_power
      统计 cnt_min / cnt_max / cnt_range:
          arr[i] < min  或  (0 < arr[i] < anti_reflux)  → cnt_min++
          arr[i] > min                                  → cnt_max++
          否则                                           → cnt_range++

      if (anti_reflux_EN) { anti_reflux_EN = 0; anti_reflux_cnt = 1 }
      if (anti_reflux_cnt && (grid_power > 0 || pcs_output_last == pcs_output)) {
          anti_reflux_cnt++
          if (anti_reflux_cnt < 4) goto END      # 调整后先空转 3 次再算新平衡点
          anti_reflux_cnt = 0
      }

      if (arr[cnt] < 0) {                        # 已经逆流
          time_new = now
          pcs_power = arr_min - anti_reflux + pcs_output
          min = arr_min
          anti_reflux_EN = 1
      }
      else if (cnt_min >= 3 || cnt_max == 10 || en_over_time) {     # 功率上调/下调触发
          time_new = now
          if (|pcs_output - pcs_power| < filter && grid_power >= anti_reflux && pcs_power < anti_reflux)
              pcs_output = pcs_power             # 滤波：小偏差不动作
          pcs_power = arr_min - anti_reflux + pcs_output
          min = arr_min
          if (min < anti_reflux) anti_reflux_EN = 1
      }

      if (now - time_new > 10) delay_cnt++
      if (delay_cnt >= 10) { time_new = now; delay_cnt = 0 }   # 超时重置

      pcs_output_last = pcs_output
  }
END:
  pcs_power > 0 → clamp 到 pcs_max_output
  pcs_power < 0 → clamp 到 pcs_min_output
  return pcs_power
```

**核心公式**：`PCS期望功率 = 窗口内关口功率最小值 − 防逆流余量 + PCS当前实际输出`。

**数值示例**：窗口最小值 40 kW，余量 5 kW，PCS 当前输出 40 kW → 期望 75 kW；若某次采样关口 −2 kW（逆流），窗口最小值 −2 kW → 期望 33 kW，并把 `min` 记成 −2。

**同族变体**（迁移时确认现场用哪一个）：`antiReflux_v1`（`:2059`，带 `EMS_CFG_AF_ENUM` 配置选择）、`xl_antiReflux`（`:2305`）、`xl_LV_antiReflux`（`:2496`）。

---

## B.4 需量控制——`strategy_demand_ctrl.c`

### B.4.1 目标功率 `ems_demand_get_target_power()`（`:1731-1900`）

常量（`:18-25`）：`DEMAND_ADJUST_RATIO = 1.0`、`DEMAND_TARGET_MARGIN = 1.0`、`DEMAND_OVER_ADJUST_ENABLE = 1`。

```
avg_power   = demand_shared_data_get_actual_demand(DEMAND_TYPE_GRID)   # 电网侧窗口平均需量
window_time = demand_shared_data_get_window_time()                     # 分钟；<=0 时取 15 并告警
若 now - update_time > 30s → 告警"采集线程异常"

demand_target = demand_shared_data_get_target()
if (DEMAND_OVER_ADJUST_ENABLE) demand_target -= DEMAND_TARGET_MARGIN; clamp(demand_target, 0, demand_target)

demand_margin = DEMAND_MARGIN_POWER 点位值; clamp(demand_margin, 5, demand_target)
charging_threshold = demand_target - demand_margin
if (DEMAND_OVER_ADJUST_ENABLE) { charging_threshold += DEMAND_TARGET_MARGIN; clamp(charging_threshold, 0, demand_target) }

index = demand_minute_index(window_time)     # 本窗口第几分钟，见 B.4.2
```

非稳定模式（`CTRL_MODE_MANUAL / CTRL_MODE_AUTO`）：

```
if (index == window_time)  target_power = ems_demand_window_end_treatment(...)
else if (avg_power >= demand_target)
        target_power = (avg_power - demand_target) * (index - 1)
else if (avg_power < charging_threshold && demand_charge_enable)
        target_power = (avg_power - charging_threshold) * (index - 1)      # 负值 → 充电
else    target_power = 0
```

稳定模式（`CTRL_MODE_STABLE`，固定降需）：

```
temp_demand_target = clamp(demand_target - max_discharge_power, 0, demand_target)
index == 1            → last_demand >= temp ? max_discharge_power : 0     # 上一窗口电网需量 GRID_DEMAND_VALUE
index == window_time  → avg_power >= temp ? max_discharge_power : 0
otherwise             → avg_power > demand_target ? max_discharge_power : 0
```

输出收敛：

```
if (target_power > 0)          power_set = target_power * DEMAND_ADJUST_RATIO
else if (demand_charge_enable) power_set = target_power        # 负值，允许充电
else                           power_set = 0
```

### B.4.2 窗口内分钟序号 `demand_minute_index()`（`:1241-1290`）

```
now 向上取整到分钟（秒数 >= 0 就 current_min++，满 60 进位，满 24 天归零）
current_total_min = hour*60 + min
offset   = (DemandPeriodStartHour*60 + DemandPeriodStartMin) % window_time
adjusted = current_total_min - offset ; adjusted < 0 → adjusted += 1440
index    = adjusted % window_time + 1
```

> 迁移注意：窗口边界由"需量起始时刻"锚定，不是自然整点。参数来自 `microgrid_ctrl.DemandPeriodStartHour/Min`。

### B.4.3 策略主流程 `demand_control_handler()`（`:1984-2037`）

```
cfg_mode, cfg_power = ems_get_current_cfg_plan()
if      cfg_mode == MODE_DEMAND_CTRL                     : plan = ems_demand_get_target_power(DemandCtrlMode)
else if cfg_mode in {MODE_TOU, MODE_DEMAND_TOU, MODE_IDLE}: plan = cfg_power
else                                                     : 记错误日志

plan > 0.5  → ems_anti_backflow_with_pv_handler(&exp_pcs, &exp_pv, plan)   # 放电，走防逆流
plan < -0.5 → ems_anti_overload_with_pv_handler(&exp_pcs, &exp_pv, plan)   # 充电，走防过载
else        → ems_anti_overload_with_pv_handler(&exp_pcs, &exp_pv, 0)

adjust_to_target(exp_pv, exp_pcs)
en_hybrid ? hybrid_ac_set_power() : ac_set_power()
```

---

## B.5 削峰填谷三时段——`microgridtopology_ac.c:2277-2315`

按 `microgrid_ctrl.plan_statu` 三选一（`plan_statu` 来自计划表，见 MIG-08）：

| 时段 | 枚举 | 行为（源码注释 `:2279-2286` 原文） |
|---|---|---|
| 峰 | `DISCHARGE_DIRECTION` | 光伏优先供负载，不够储能补，储能放空则市电补；使能交流放转充时，光伏余电可给储能充。调用 `ac_start_PeakElec_process(en_anti_reflux>0, ...)` |
| 平 | `ENERGY_DEFAULT` | 光伏优先供负载，不够市电补；光伏余电给储能充（**不能用市电充**）；储能充满则限制光伏功率。调用 `ac_start_FaltElec_process()` |
| 谷 | `CHARGE_DIRECTION` | 储能按计划功率充电，光伏同时供负载与储能（无优先级）；不够则市电补；储能充满则限制光伏；开启交流充转放后，变压器超容时储能可放电（等价增容）。调用 `ac_start_VallElec_process(en_ac_c2d, ...)` |

同一文件另有 `ac_Photovol_Absorp()`（光伏消纳，**必须开启防逆流**，`:2317-2334`）与 `ac_Meet_Standby()`（应急备电，`:2334`）。

---

## B.6 策略分发总闸——`microgridtopology_ac.c:2412-2457`

```
start_ac_connect_grid_strategy():
  en_hybrid ? accord_hyb_soc_cal_supportpower(SOC_min, SOC_max)
            : accord_soc_cal_supportpower(SOC_min, SOC_max)      # 先算可充放能力
  if (get_sockeep_status() == true) { Strategy_SocKeep_Handler(); return }   # 备电优先级最高，短路

  switch (microgrid_ctrl.choose_func):
    STRATAGY_TYPE_PERIOD_CTRL      → ac_Cutpeak_Fillvalley()        # 削峰填谷
    STRATAGY_TYPE_DEMAND_FIXED     → ems_demand_ctrl(NULL)          # 变压器增容/固定需量
    STRATAGY_TYPE_PV_STORAGE       → ac_Photovol_Absorp()           # 光伏消纳
    STRATAGY_TYPE_STANDBY          → ac_Meet_Standby()              # 应急备电
    STRATAGY_TYPE_CHARGING_PILES   → ChargingPilesControl_Management(NULL)
    STRATAGY_TYPE_DYNAMIC_DEMAND   → demand_control_handler(NULL)   # 动态需量
```

---

## B.7 PCS 状态优先级——`bess/pcs_ctrl/pcs_state.h:9-33`

| 状态 | 优先级数值 | 抢占关系 |
|---|---|---|
| `PCS_STATE_PRIORITY_SYS_ERR` | 0 | 最高 |
| `PCS_STATE_PRIORITY_FAULT` | 20 | |
| `PCS_STATE_PRIORITY_LOW_SOC` | 50 | |
| `PCS_STATE_PRIORITY_NORMAL` | 99 | 最低 |

事件：`PCS_EVENT_NORMAL / LOW_SOC / FAULT / SYS_ERR`。低 SOC 态使用独立 `low_soc_power` 与 `low_soc_enable`（`pcs_ctrl.h:18-19`）。

---

## B.8 电量积分口径——`n_store_elecEnergy.h:12-33`

17 个累计量，单位 kWh，`float`：

`grid_opEnergy`（电网侧正向/受电）、`grid_fpEnergy`（反向/倒送）、`pv_opEnergy`、`load_Energy`、`dg_opEnergy`（柴发）、`bess_opEnergy`（放电）、`bess_fpEnergy`（充电）、`charge_Energy`、`other_loadEnergy`，以及混合逆变器五项 `hybrid_ACInEnergy` / `hybrid_ACOutEnergy` / `hybrid_PVGenEnergy` / `hybrid_BessChEnergy` / `hybrid_BessDischEnergy` / `hybrid_LoadEnergy`。

能量流向守恒（`energy_allocate.h:4-40`）：

```
源: PV / Grid / BESS / DG
目的: Load / BESS / Grid
PvEnergy:   toLoadEnergy + toBessFpEnergy + toGridOpEnergy
GridEnergy: toLoadEnergy + toBessEnergy
BessEnergy: toLoadEnergy + toGridOpEnergy
dgEnergy:   toLoadEnergy + toBessEnergy
```

---

## B.9 迁移用法

1. 先在 EdgeC 侧写"公式 fixture"：把上表每组输入/输出做成表格驱动单测。
2. 旧实现跑一遍录波（`UD_log` 有 `antiReflux.log`、`micro.log` 可打开调试日志）。
3. 新旧逐点比对，允许误差：SOC 限幅 0、防逆流 ≤5%、需量 ≤1%。
4. 全部通过后再切换现场。



---

<!-- file: APPENDIX-D-POWER-DISPATCH.md -->

# 附录 D：功率下发链路（限幅 → 分配 → 节流 → 落地）

> 一个目标功率从策略层产生到写进设备寄存器，要穿 5 道关。任何一道漏了，现场表现就是过载、逆流或功率抖动。
> 来源：`micro_dev_model.c`、`microgridtopology_ac.c`、`pe_adapter.c`。

```
策略输出 P_strategy
   │
   ├─① SOC 限幅        BMS_protect_to_ctrl_PCS()      → P_soc      (附录 B.1)
   ├─② SOC 归中        homingAlgorithmSOC()           → 可能整体接管   (附录 B.2)
   ├─③ 防逆流/防过载    antiReflux() / 过载阀          → P_flux     (附录 B.3)
   ├─④ 柜间比例分配     scale_i = capacity_i / Σcap    → P_cab_i
   └─⑤ 下发节流        set_power_all_dev()            → 写入寄存器
```

---

## D.1 ① + ② SOC 制约（详见附录 B.1 / B.2）

输出的是一对 **限值**，不是单个功率：`pcs_discharge_max`、`pcs_charge_max`（充电为负）。
策略功率先按限值裁剪：

```
P = clamp(P_strategy, pcs_charge_max, pcs_discharge_max)
```

`en_DOD = 0` 时第 ① 道不生效（直接透传），但第 ② 道归中仍可能接管。

---

## D.2 ③ 防逆流 / 防过载

- 放电方向（`P > 0.5`）走防逆流：`ems_anti_backflow_with_pv_handler()`（`strategy_demand_ctrl.c:2016`）
- 充电方向（`P < -0.5`）走防过载：`ems_anti_overload_with_pv_handler()`（`:2021`）
- 判据常量：`IS_CHARGE_NEW(p) (p < -0.5)`、`DEF_OVERLOAD_VALUE = -6e6`、`DEF_ANTIFLUX_VALUE = 6e6`（`strategy_basic.h:39-42`）

防逆流算法本身见附录 B.3；此处强调的是 **光伏与 PCS 的协同**：防逆流时优先降光伏（`adjust_to_target`），再降 PCS。

---

## D.3 ④ 柜间比例分配（`micro_dev_model.c:2830-2852`）

```
仅当 cab->ctrl_mode == 1（主从模式）时启用比例分配：

scale_i = capacity_i / Σ capacity_j          # 按容量，不按功率
cab->cab_cfg.scale = scale_i

单柜目标功率 = 总目标 × scale_i              # test_pcs_set_power(): cab_cfg.scale 乘
```

对等模式（`ctrl_mode = 0`）不做比例，各柜独立按自身策略/限幅运行。

**数值示例**：三柜 215 / 215 / 500 kWh，总目标 400 kW
→ scale = 0.23 / 0.23 / 0.54 → 目标 92 / 92 / 216 kW。

> 迁移注意：比例只在容量变化时重算（`ac_cab_scale_calculate` 在拓扑初始化时调用一次），运行中增删柜必须重算，否则功率恒偏。

---

## D.4 ⑤ 下发节流（`micro_dev_model.c:428-458`）

```c
int set_power_all_dev(const char *dev, double power_exp,
                      double last_power, time_t last_time,
                      int adjust_time, int overtime)
{
    if ((now - last_time) < adjust_time ||
        (last_power == power_exp && (now - last_time) < overtime))
        return (last_power == power_exp) ? 2 : 1;      // 2=值未变跳过, 1=未到周期跳过

    pe_set_power(dev, power_exp);                      // 走适配器，不经过点位映射
    return 0;
}
```

| 参数 | 来源 | 默认 |
|---|---|---|
| `adjust_time` | `ems_cfg.json` 的 `Adjpreriod` | 5 秒 |
| `overtime` | 周期兜底刷新（防止长时间不下发） | 见现场配置 |
| 写入通道 | `pe_set_power()` → `pe->opt->set_power()`（`pe_adapter.c:264-284`） | 适配器直写，**不经过点表** |

语义三态（返回值）：`0` 已下发 / `1` 未到调整周期 / `2` 值未变且未超时。

> 这是现场"功率不抖"的关键。EdgeC 若改成"有值就写"，秒级反复写 PCS 会触发厂商保护。

---

## D.5 光伏侧调整（`microgridtopology_ac.c:1399-1444`）

`adjust_to_target(target, pcs_power)`，`pv_mode` 决定语义：

| `pv_mode` | 语义 | 算法 |
|---|---|---|
| `PV_VALUE_TYPE_POWER` (1) | 功率值 | `|poor| > 15` 或 `|poor| < 2` → 直接写 `target`；否则 `current + poor × km`（`|poor|>10` 时 `km × 1.5`）；clamp `[0, pvMax]` |
| 其它 | 百分比 | `tmp = target / pvMax × 100`，clamp `[0, 100]` |

常量：`DOWN_PV_KM = 0.5`（`microgridtopology_ac.c:23`）、`PV_UPDATE_PERIOD = 2`（`:25`）、`microgrid_ctrl.pv_km` 可按柜覆盖（0 表示用默认）。

`poor = target − microgrid_data.pv_power_ave`（用**平均功率**，不是瞬时值）。

---

## D.6 混合逆变器分支

`en_hybrid == 1` 或 `cabinet_info->en_hyrid == 1` 时：

- 策略分发走 `variant_hyb_cb_register`（`ems/main.c:1165-1172`）
- 功率下发走 `hyb_pcs_set_power(power, 1)`，且**直接写 `EXPECT_ACT_POWER`**（`emsctrlProc.c:1579-1584`）
- 第 ③ 道前多一步 `check_hyb_power_protection(&power)`：触发保护时功率置零
- 光伏调整走 `adjust_to_target_peak_only_for_pv_storage()`（`:1482`，注释说明"与削峰填谷一致的执行口径，避免专用快流程引入抖动"）

---

## D.7 迁移落地清单

| 关 | EdgeC 落点 | 必须保留的行为 |
|---|---|---|
| ① SOC 限幅 | `iems_bms_cluster_engine` | 放电比例衰减、充电满额 |
| ② 归中 | coordinator 内独立状态 | `RTM_min_SOC = soc_max − diff` 的原始算法 |
| ③ 逆流/过载 | coordinator 或独立 stage | 窗口 10 点、余量、滤波、3 拍空转 |
| ④ 柜比例 | `iems_multi_pcs_dispatcher` | 按容量、容量变化重算 |
| ⑤ 节流 | dispatcher 的输出闸门 | 三态返回 + `Adjpreriod` + overtime 兜底 |
| PV 调整 | 独立 stage | 平均功率取数、15/2/10 kW 三档、`km` 系数 |

---

## D.8 验收（端到端）

1. 给定一段关口功率录波 + SOC 曲线，跑新实现，逐点比对目标功率（偏差 ≤5%）。
2. 检查下发帧数：同样工况下，新实现的下发次数不得显著多于旧实现（旧版靠节流，通常 5 秒一次）。
3. 三柜容量不等时，各柜目标之和 = 总目标（误差 ≤0.1 kW）。
4. 拔掉一个柜（容量重算）后，剩余柜功率重新分配且不超总目标。



---

<!-- file: APPENDIX-F-PERIOD-PID.md -->

# 附录 F：削峰填谷 P1/P2/P3 与充电桩增容

> 来源：`src/ems/strategy/strategy_period_ctrl.c`（1305 行）、`strategy_chargingpile.c`（992 行）。
> 这是 iems_v3 里唯一**带完整功率平衡公式**的策略，迁移时最容易"看起来一样、跑起来不一样"。

---

## F.1 三个功率量的定义（`strategy_period_ctrl.c:147-161`）

| 量 | 计算 | 含义 |
|---|---|---|
| `cur_power` | `get_cur_power()` | 本柜 PCS 当前输出 |
| `P1` | `p1_filter_get_min(...)` 或 `p1_filter_get_max(...)` | 关口表功率的**窗口极值** |
| `P2` | `cur_power + get_total_pcs_val()` | 本柜 + 其它柜当前总输出 |
| `P3` | `P1 + P2` | 估算负载功率 |

全部投影到点位：`GRID_ACT_POWER = P1`、`LOAD_ACT_POWER = P3`（`:159-160`）。

**关键点**：`P1` 不是瞬时值，是滤波窗口的极值；放电时段取**最小值**（防逆流），充电时段取**最大值**（防需量超限）。

---

## F.2 P1 滤波器（`strategy_period_ctrl.c:542-770`）

```
p1_filter_init(20 * 60)      # 环形缓冲 1200 点（1 秒 1 个 = 20 分钟）
p1_filter_update()           # 每秒写一个关口表 METER_POWER；电表离线则阻塞等待上线
p1_filter_get_min(last_s)    # 最近 last_s 秒的最小值
p1_filter_get_max(last_s)    # 最大值
p1_filter_get_ave(last_s)    # 平均值
```

| 用途 | 窗口来源 | 代码 |
|---|---|---|
| 放电时 `P1` | `ProtectReverseWin`（<1 时取 1） | `:179` |
| 充电时 `P1` | `DemandWin`（<1 时取 1） | `:183` |
| 月度需量统计 | `p1_filter_get_ave(15*60)`，每 60 秒一次 | `:737-751` |
| 月度需量重置 | 每月 1 日 00:00:00~00:00:10 清窗 + `max_demand=0` | `:723-731` |

`MAX_DEMAND` 点位维护历史最大需量（只增不减，月初清零）。

---

## F.3 多柜系数 K3（`:185-194`）

```
ex_total_pcs, ex_total_k3 = get_extern_agv_pcs_val()          # 其它柜汇总
k_val = K3 / (ex_total_k3 + K3)            # K3 = 本柜配置值；K3 == 0 → k_val = 0
```

单柜时 `k_val = 1`（ex 全 0）。多柜时按配置权重分摊。

---

## F.4 放电（峰段）三条路径（`:198-276`）

### 路径 A：负荷跟踪（`EnTraceLoad = 1`）

```
grid  = 关口表 METER_POWER
k2    = K2 / 100                       # 必须落在 [0,1]，否则只记错误日志不执行
if (EnProtectReverse) grid -= EMS_PSET # 扣防逆流余量
grid  = grid - (grid + P2) * (1 - k2)

if (ems_num > 1)
    grid = (grid + (grid + grid) * k_val + (P2*k_val - cur_power) + grid) / ems_num * (1 - k_val)

cur_power = antiReflux(grid, 1, 1, k_val==0 ? 0 : plan_power, 0, cur_power, 0)
if (PvMaxPower > 0) pv_set_val_discharge_pv_power(P1, cur_power)
```

源码注释给出了各项含义（`:249-253` 原文）：
- `(grid - EMS_PSET)`：单柜/多柜失效下的防逆流余量偏差补偿
- `(grid + (grid - EMS_PSET)) * k`：单柜/多柜失效下的关口功率补偿
- `(PCS_tmp * k - cur_power) + (grid - EMS_PSET)`：多柜功率配比校准
- `/ ems_num * (1 - k)`：多柜功率分散

### 路径 B：仅防逆流（`EnProtectReverse = 1`，不跟踪负荷）

```
grid = 关口表 METER_POWER
if (ems_num > 1)
    grid = (grid + (grid + (grid - EMS_PSET)) * k_val + (P2*k_val - get_cur_power()) + (grid - EMS_PSET)) / ems_num * (1 - k_val)

cur_power = antiReflux(grid, EMS_PSET / ems_num, 1, k_val==0 ? 0 : plan_power, 0, cur_power, 0)
```

注意防逆流余量入参是 `EMS_PSET / ems_num` —— 多柜时余量按柜数摊薄。

### 路径 C：两个都没开

```
cur_power = plan_power
set_total_pv_power(PV_PERCENT_MAX)     # 光伏全开
```

---

## F.5 充电（谷段）——需量用**视在功率**（`:281-300`）

```
grid = 关口表 APPARENT_POWER          # ← 视在功率 kVA，不是有功！
PCS_P_var = get_cur_power()
cur_power = plan_power

if (EnProtectTransf == 1)             # 变压器需量保护
    k1 = K1 / 100                     # 必须落在 [0,1]
    ... （按视在功率削减充电功率）
```

> 迁移最容易错的点：**放电用有功，充电用视在功率**。只接有功表会导致需量保护失效。

---

## F.6 BMS 功率上限（`strategy_period_ctrl.c:103-122`）

```
bms_power_limit(target):
  if (en_bms_power_limit != 0)
     放电时: LIMIT_RANGE(target, 0, BMS.DisPowerLimit)
     充电时: LIMIT_RANGE(target, -BMS.ChaPowerLimit, 0)
```

点位名固定为 `DisPowerLimit` / `ChaPowerLimit`（`DEV_NO_BMS`）。

---

## F.7 光伏两层控制

### F.7.1 充电时段（`pv_set_val_charge_pv_power`，`:50-75`）

```
pv_max = PvMaxPower
if (expend_power > pv_max)      pv_cur = pv_max
else if (expend_power == 0)     pv_cur = 0
else                            pv_cur = P1 - Pset

if (pv_cur > pv_max*0.995)  pv_cur = pv_max      # 上死区 0.5%
else if (pv_cur < pv_max*0.005) pv_cur = 0       # 下死区 0.5%
set_total_pv_power(pv_cur / pv_max * 100)        # 下发百分比
```

### F.7.2 放电时段（`pv_set_val_discharge_pv_power`，`:83-101`）

```
if (P1 < 0)             pv_cur_percent = 0            # 已逆流 → 关光伏
else if (pcs_val < 0.1) pv_cur_percent -= 5           # 储能不放电了 → 降光伏
else                    pv_cur_percent += 5           # 需要增光伏减储能 → 升光伏
clamp(0, 100)
```

步进固定 **5%**（`DISCHARGE_STEP_UP/DOWN = 5`）。

---

## F.8 充电桩增容（`strategy_chargingpile.c`）

### 常量（`:3-12`）

| 常量 | 值 | 含义 |
|---|---|---|
| `CHARGING_PILE_POWER_LIMIT` | 180.0 | 充电桩功率上限 kW |
| `PROTECT_RATIO` | 0.8 | 电量放空时保护系数 |
| `ADJUST_POWER_TARGET` | 20 | 调节目标 |
| `MIN_TARGET_POWER` | 3.0 | 最小有效目标 kW |
| `INITIAL_PERCENT` | 0.5 | 未稳定时输出目标值的 50% |
| `STEP_PERCENT` | 0.05 | 稳定后每次步进 5% |
| `MIN_STEP_SIZE` | 0.5 | 最小步进 kW |
| `WINDOW_SIZE` | 10 | 窗口点数（同防逆流） |
| `PCU_RATED_POWER` | 240 | 桩额定（头文件） |

### 目标值算法（`ChargingPilesControl_GetControlTargetValue`，`:85-145`）

```
cfg_target   = pcu_target_power
max_load     = max_load_limit
ratio = (max_load > cfg_target) ? (max_load - cfg_target)/max_load : 1.0   # 后者记 ERROR
change_en = (ratio < INITIAL_PERCENT)        # 余量不足 50% 时不允许动态调整

if (!change_en) return min(cfg_target, max_load)

if (|effective_target - base_target| > 0.1) base_target = effective_target
if (!pile_power_stable) current_output = base_target * 0.5
else {
    step = max(base_target * 0.05, 0.5)
    if (current_output < base_target - 0.1) current_output += step, 上限 base_target
}
```

### 三态运行（`RUN_STEP_INACTIVE / ACTIVE / STABLE`）与 BESS 三态

`BESS_WORK_STATUS_IDLE(0) / CHARGING(1) / DISCHARGING(2)`（`:20-24`）。
增容锁定条件：`Manager.bess_manager.active == RUN_STEP_ACTIVE` 时 `plan_power = 0`（不再执行计划模式，`:854-857`）。

### 主流程（`:819-900`）

```
cur_power = get_cur_power()
ChargingPilesControl_PowerStable_Check(&Manager)      # 每拍更新三态标志
plan_power = plan_set_power
if (piles.active) plan_power = 0
expansion_power = ChargingPilesControl_BessHandler(&bess_manager)   # ≥0，只放电
expected_power = bess.active ? expansion_power : plan_power

max_grid_power = p1_filter_get_max(DemandWin)
min_grid_power = p1_filter_get_min(DemandWin)
antiReflux_allow_power = antiReflux(grid, ...)  或 ±3e6 兜底常量
```

兜底常量：`antiReflux_allow_power = 3e6`、`antiLoad_allow_power = -3e6`（`:888-889`）——实际用不到，但别删。

---

## F.9 迁移落地清单

| 项 | 必须复刻 |
|---|---|
| P1 滤波（1200 点/20 分钟，1 秒 1 采样） | ✅ |
| 放电取 min / 充电取 max | ✅ |
| `P2 = cur + 其它柜`，`P3 = P1 + P2` | ✅ |
| K3 分摊公式 | ✅ |
| 负荷跟踪的 4 段补偿公式 | ✅ 含注释含义 |
| 充电用视在功率 | ✅ |
| `EMS_PSET / ems_num` 余量摊薄 | ✅ |
| 光伏 0.5% 死区、5% 步进 | ✅ |
| 充电桩 9 个常量 + 三态 | ✅ |

## F.10 验收

- [ ] 给定 20 分钟关口功率序列，`p1_filter` 的 min/max/ave 与旧版逐点一致（1e-6）。
- [ ] 单柜放电（无负荷跟踪）：新旧 PCS 目标功率偏差 ≤1%。
- [ ] 双柜（K3 不等）：两柜目标之和 = 总目标，且比例符合 K3。
- [ ] 充电时把有功表换成视在功率表，需量保护行为与旧版一致。
- [ ] 光伏百分比输出在 0.5% 死区内不抖动。
- [ ] 充电桩增容：目标从 50kW 逐步升到 100kW，步进序列与旧版一致（每次 max(5%×base, 0.5)）。



---

<!-- file: APPENDIX-G-LIMITS-HYBRID.md -->

# 附录 G：限幅组合、电池态迟滞与混合逆变器

> 来源：`micro_dev_model.c`（`cabinet_fush_battery_status` 在 `microgridtopology_ac.c:1216-1241`）、`microgridtopology_hybrid.c:15-67`、`micro_dev_model.c:106-111`。

---

## G.1 电池宏观态的迟滞判定（`microgridtopology_ac.c:1216-1241`）

```c
soc_max_back = SOC_max - SOCmaxReturnDiff      // 例：95 - 5 = 90
soc_min_back = SOC_min + SOCminReturnDiff      // 例：5 + 5 = 10
SOC = cabinet_inside->cab_data.SOC_average

// 满充判定（先执行，命中即 return，不再判断放空）
if (SOC < soc_max_back)            { chargefull = 0;  battery_sta = STATE_OR; }
else if (SOC >= SOC_max || chargefull == 1) { chargefull = 1; battery_sta = STATE_FULL; return; }

// 放空判定
if (SOC > soc_min_back)            { dischargefull = 0; battery_sta = STATE_OR; }
else if (SOC <= SOC_min || dischargefull == 1) { dischargefull = 1; battery_sta = STATE_EMPTY; }
```

要点：
- 两个持久标志 `chargefull` / `dischargefull` 构成**单侧迟滞**：进入 FULL 后必须跌到 `SOC_max − diff` 才恢复；进入 EMPTY 后必须升到 `SOC_min + diff` 才恢复。
- 满充判定**先执行且 return**，所以 `STATE_FULL` 不会被后面的放空分支覆盖。
- 定时调用点：`accord_soc_cal_supportpower()`（`:1361-1397`）每控制周期刷新所有柜，随后 `ac_fush_battery_status_edge()` 供离网使用。

**数值示例**（SOCmin=5, SOCmax=95, 回差=5）：
| SOC | 过程 | 状态 |
|---|---|---|
| 88 | 首次 | OR |
| 92 | ≥SOC_max? 否；< soc_max_back(90)? 否 | 仍 OR |
| 95 | ≥95 | FULL（chargefull=1） |
| 91 | ≥90 → 不满足 `<90`，且 chargefull=1 | 仍 FULL |
| 89 | <90 | OR（chargefull 清 0） |
| 6 | >10? 否；≤5? 否 | OR |
| 5 | ≤5 | EMPTY |
| 11 | >10 | OR |

---

## G.2 限幅组合的完整优先级（必须按此顺序判定）

| 序 | 判据 | 结果 | 出处 |
|---|---|---|---|
| 1 | `SYSTEM_STATUS != NORM`（自检失败） | 功率置 0 | `microgridtopology_hybrid.c:22,27` |
| 2 | `PROHIBITE_CHARGE` 且期望充电 | 功率置 0 | `:37-41` |
| 3 | `PROHIBITE_DISCHARGE` 且期望放电 | 功率置 0 | `:30-34` |
| 4 | `battery_sta == EMPTY` 且期望放电（仅微网模式） | 功率置 0 | `:47-50` |
| 5 | `battery_sta == FULL` 且期望充电（仅微网模式） | 功率置 0 | `:53-56` |
| 6 | `en_DOD` 开启时的 SOC 比例限幅 | 放电按比例衰减 | 附录 B.1 |
| 7 | `en_bms_power_limit` 开启时的 BMS 硬限 | `DisPowerLimit` / `ChaPowerLimit` | 附录 F.6 |
| 8 | 防逆流 / 防过载窗口算法 | 最终目标功率 | 附录 B.3 |

1-5 是**硬置零**（`exp_power = 0` 且 `pcs_exp_power = 0`），不是限幅。迁移时若做成本周期限幅，会漏掉"禁止充放电"的强制语义。

---

## G.3 SOC 预警（`micro_dev_model.c:106-111`）

```
SocrearlyWarning():
    SOC_ALARM_CTRL = (SOC_average < SocAlarmThreshold) ? 1 : 0
```

`SocAlarmThreshold` 是独立参数，与 `SOCmin` 不是同一个值（预警阈值通常高于下限）。

---

## G.4 混合逆变器分支（`microgridtopology_hybrid.c`）

### G.4.1 判定

`en_hybrid == 1`（`microgrid_cfg`）或 `cabinet_info->en_hyrid == 1`（`system_cfg.json`）时走混逆路径（`ems/main.c:1165-1172`、`emsctrlProc.c:1579-1585`）。

### G.4.2 与 AC 路径的实质差异

| 维度 | AC 路径（PCS + 独立 PV 逆变器） | 混逆路径（Hybrid Inverter） |
|---|---|---|
| 设备对象 | `pcs_t` + PV 逆变器，各自独立功率 | 单一 `_hybrid_inverter_t`，内部含 PV/电池/负载/AC 进出 |
| 功率下发 | `pe_set_power(dev, power)` 逐设备 | `set_all_hybrid_exp_power()` 统一设 |
| 期望功率点位 | 策略算出的 `EXPECT_ACT_POWER` 再经点表映射 | **直接写** `EXPECT_ACT_POWER`（`emsctrlProc.c:1582`） |
| 保护 | SOC 限幅 + 防逆流 | 先 `check_hyb_power_protection()`（5 条件，见 G.2） |
| 光伏调整 | `adjust_to_target()`（附录 D.5） | `adjust_to_target_peak_only_for_pv_storage()`（`:1482`） |
| 状态判定 | `pcs` 状态机 | `hybrid_online_status` / `hybrid_grid_status` / `hybrid_onoff_status`（`:70-124`） |
| 容量/比例 | `ac_cab_scale_calculate()` | `traverse_hyb_scale_flush_callback()`（`:225`） |

### G.4.3 混逆相关接口（`microgridtopology_hybrid.c`）

```
check_hyb_power_protection(double *exp_power)      // 5 条硬置零
hybrid_online_status(var) / hybrid_grid_status(var) / hybrid_onoff_status(var)
get_all_hybrid_soc_average(hyb) / get_all_hyb_soc_sum(hyb, out)
hybrid_flush_data(dev)                              // 采集→内部结构
set_all_hybrid_exp_power(hyb, flag)
hybrid_inv_power_reset(hyb)
offgrid_condition_with_hybrid(var, value, pos)      // 离网判定（按位）
cfgrid_condition_with_hybrid(var, value, pos)       // 柴发并网判定（按位）
```

---

## G.5 迁移落地清单

| 项 | 必须复刻 |
|---|---|
| 电池态迟滞（单侧、满充优先 return） | ✅ |
| 5 条硬置零条件与顺序 | ✅ |
| 预警阈值独立于 SOCmin | ✅ |
| 混逆"直接写 EXPECT_ACT_POWER"绕过映射 | ✅ |
| 混逆的保护前置（在任何限幅之前） | ✅ |
| 离网/柴发判定按位（`pos` 参数） | ✅ |

## G.6 验收

- [ ] 电池态迟滞用表驱动单测：覆盖 G.1 表中全部 8 个 SOC 点，状态序列一致。
- [ ] 5 条硬置零逐条注入，期望功率必须为 0（不是被限幅）。
- [ ] 混逆模式下从策略到 `EXPECT_ACT_POWER` 的路径不经过点表映射（打点验证）。
- [ ] 混逆保护触发时日志与旧版同义（"触发系统放电保护"/"触发保护,混逆功率置零"）。



---

<!-- file: APPENDIX-H-UPLINK-TOPOLOGY.md -->

# 附录 H：上行压缩帧与三拓扑行为对照

> 来源：`iot/msg.c:2982-3010`（压缩帧）、`iot/msg.c:3031-3040`（历史包大小）、`microgridtopology_dc.c`、`microgridtopology_hybrid.c`。

---

## H.1 上行 LZ4 压缩帧（`msg.c:2982-3010`）

```
+---------------------------+--------------------------------+
| 4 字节 网络序(htonl)       | LZ4_compress_default 压缩体      |
| 未压缩 JSON 的长度 src_size | 长度 = compressed_data_size      |
+---------------------------+--------------------------------+
```

构造代码：
```c
char *jsonString = cJSON_PrintUnformatted(packageRoot);   // 无格式 JSON
src_size = strlen(jsonString);
max_dst_size = LZ4_compressBound(src_size);
char *compressed_data = malloc(max_dst_size + 4);
compressed_data_size = LZ4_compress_default(jsonString, compressed_data + 4, src_size, max_dst_size);
uint32_t net_len = htonl((uint32_t)src_size);
memcpy(compressed_data, &net_len, 4);
mosquitto_publish(g_mosq, NULL, topic, compressed_data_size + 4, compressed_data, 0, false);
```

| 项 | 值 |
|---|---|
| 帧头端序 | **网络序**（`htonl`），与下行 `newStTou` 手写的大端等价 |
| 压缩算法 | `LZ4_compress_default`（块格式，非 LZ4 frame） |
| JSON 格式 | `cJSON_PrintUnformatted`（无缩进无空格）——迁移若带空格，压缩率与长度都变 |
| 解压侧要求 | 先读 4 字节得 `src_size`，再 `LZ4_decompress_safe(buf+4, out, len-4, src_size)` |

### 包大小

| 上报类型 | 每包点数 | 出处 |
|---|---|---|
| 实时数据 `.../up/data` | **200** | `msg.c:2491` |
| 历史数据 `.../up/hisdata` | **300** | `msg.c:3038` |
| 实时/历史压缩 `.../up/compressData`、`.../up/compressHisData` | 同上（压缩后不影响分片规则） | — |

包之间 `sys_safe_sleepus(10000)` = 10 ms。

### MQTT 附加选项

`mosquitto_publish(..., qos=0, retain=false)`（`:3003`）—— **QoS 0**，不重发。断网期间的数据依赖 `saveDisconnectData` 的本地缓存，不是 MQTT 层保证。

---

## H.2 三拓扑行为对照

`system_cfg.json.mode_microgrid` 决定走哪套状态机（`micro_dev_model.c:6757-6762`）：

| 值 | 拓扑 | 状态机实现 | 文件 |
|---|---|---|---|
| `MODE_MICROGRID_DC` | 直流母线 | `start_dc_microgrid()` | `microgridtopology_dc.c`（1742 行） |
| `MODE_MICROGRID_AC` | 交流母线 | `start_ac_microgrid()` | `microgridtopology_ac.c`（3949 行） |
| `MODE_MICROGRID_HYBRID` | 混合 | `hybrid_*` 一组函数 | `microgridtopology_hybrid.c`（756 行） |

### H.2.1 状态行为函数对照

| 状态 | AC | DC |
|---|---|---|
| INIT | `init_behaviour_func` | `init_init`（`dc.c:1227`，进状态先 `sleep(5)` 等数据） |
| AWAIT | `await_behaviour_func` | `await_behaviour_func`（`dc.c:1332`） |
| CONNECT_GRID | `start_ac_connect_grid_strategy`（`ac.c:2412`） | `connect_grid_behaviour_func`（`dc.c:1408`）→ `Grid_connected_mode`（`:1197`） |
| OFF_GRID | `ac` 离网行为 | `off_grid_behaviour_func`（`dc.c:1489`）→ `off_grid_mode`（`:807`）/ `off_grid_set_pcs_power`（`:796`） |
| CF_CONNECT_GRID | 柴发并网行为 | `dg_mode_behaviour_func`（`dc.c:1575`） |
| ABNORMAL | `abnormal` | `ABNORMAL_behaviour_func`（`dc.c:1664`） |
| 统一退出 | `states_exit` | `states_exit`（`dc.c:1671`） |

### H.2.2 策略对照

| 策略枚举 | AC 实现 | DC 实现 |
|---|---|---|
| `STRATAGY_TYPE_PERIOD_CTRL` | `ac_Cutpeak_Fillvalley()` | `peakLoadShifting()`（`dc.c:233`） |
| `STRATAGY_TYPE_DEMAND_FIXED` | `ems_demand_ctrl()` | `Dynamic_capacity_expansion()`（`dc.c:823`） |
| `STRATAGY_TYPE_PV_STORAGE` | `ac_Photovol_Absorp()` | `PhotovoltaicAbsorption()`（`dc.c:581`） |
| `STRATAGY_TYPE_STANDBY` | `ac_Meet_Standby()` | `Emergency_backup_power()`（`dc.c:665`） |
| `CHARGING_PILES` / `DYNAMIC_DEMAND` | 有 | **无**（DC 只支持 4 套） |

> 迁移注意：DC 拓扑不支持充电桩与动态需量策略，`choose_func` 落到这两项时 DC 状态机无分支（走 default，即不动）。这不是 bug，是能力边界。

### H.2.3 DC 独有的 MPPT 功率拆分（`dc.c:35-125`）

DC 母线下面挂 PCS + MPPT + BMS，目标功率要在三者间拆：

```
mppt_exp_power_set:           mppt = pcs_exp - bms_exp
DCE_charge（充电）:            mppt = -bms_exp
                              pcs  = bms_exp + max(mppt_out_power, 0)
DCE_discharge（放电）:         mppt = -bms_exp + pcs_exp
DCE_stewing（静置）:           三种情况 + 弃光均衡
                              - 弃光时 mppt = -bms_exp
                              - 均衡时 mppt = 0（PCS 按原期望输出）
                              - 否则 mppt_exp = pcs_exp，pcs_exp = mppt_out_power（实际值回填）
```

AC 拓扑没有这一层：光伏是独立逆变器，直接 `set_total_pv_power(percent)`。

### H.2.4 状态切换的复位序列（`dc.c:241-257`）

`plan_statu` 变化时（峰↔谷↔平）必须执行：

```
traverse_cab_dev_func(pcs_limit_reset);   // 重置 PCS 充放电门限
antiReflux(0, 0, 0, 0, 0, 0, 1);          // flag=1 → 清空防逆流窗口与静态状态
pcs_stop();                               // 停 PCS
mppt_stop();                              // 停 MPPT
```

> **迁移最容易漏的一条**：不清防逆流窗口，切换后的前几拍会用上一个时段的旧窗口值，表现为反向冲一下。EdgeC 里必须显式 reset 窗口状态。

---

## H.3 迁移落地清单

| 项 | 落点 | 必须一致 |
|---|---|---|
| LZ4 帧头网络序 + 未压缩长度 | MQTT 北向驱动 | ✅ |
| `PrintUnformatted`（无空格 JSON） | 序列化 | ✅ |
| 实时 200 / 历史 300 点分片 | 分片器 | ✅ |
| 包间 10 ms | 发送节拍 | ✅ |
| QoS 0 + 本地缓存补传 | 重发策略 | ✅ |
| 三拓扑策略可用性差异 | 策略注册表 | ✅ |
| DC 的 MPPT 三路拆分 | 新 stage | ✅ |
| 策略切换复位序列（含防逆流窗口清空） | 状态机切换钩子 | ✅ |

## H.4 验收

- [ ] 抓包对比：同一数据集，新实现发的帧长度与旧版一致（±压缩实现差异），帧头 4 字节解出的长度 = 解压后 JSON 长度。
- [ ] 压缩后 JSON 无空格（`diff` 与旧版字节一致）。
- [ ] 1200 点设备：实时上报分 6 包（200/包），历史分 4 包（300/包）。
- [ ] 峰→谷切换后首拍，防逆流输出与旧版一致（验证窗口已清空）。
- [ ] DC 拓扑下 `choose_func = CHARGING_PILES` 时输出与旧版一致（不动，不报错）。



---


---

## #438 [REF-3] 证据附录 3/4：运行时与点位 API（I/J/K/N）

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

## 证据附录 3/4：运行时与点位 API

包含：`APPENDIX-I-PARAMS-DYNAMIC.md`、`APPENDIX-J-VIRTUAL-DC.md`、`APPENDIX-K-ALARM-RUNTIME.md`、`APPENDIX-N-POINT-API.md`

服务于 MIG-01 / MIG-03 / MIG-07 / MIG-09。


---

<!-- file: APPENDIX-I-PARAMS-DYNAMIC.md -->

# 附录 I：参数点位全表、动态增容、虚拟 BAU 聚合

> 来源：`micro_dev_model.c:5040-5160`（参数装载）、`microgridtopology_dc.c:823-1197`（动态增容）、`virtual_bau.c`、`bms_map.c`。

---

## I.1 参数点位 → `microgrid_ctrl` 字段全表（`micro_dev_model.c:5040-5160`）

**这张表是 sysm 参数下发的唯一权威映射**。北向/云端改参数就是改这些点，迁移时字段名可改、点位名不可改。

### SOC / DOD

| 点位 | 字段 | 含义 | 默认/约束 |
|---|---|---|---|
| `EMS_SOCMAXERR` | `SOCmaxReturnDiff` | SOC 上限回差 | ≤0 时归 0 |
| `EMS_SOCMINERR` | `SOCminReturnDiff` | SOC 下限回差 | ≤0 时归 0 |
| `EN_PROTECT_DOD` | `en_DOD` | DOD 保护使能 | 0 时 SOC 上下限强制 100/0 且回差清 0 |
| `EMS_SOCMAX` | `SOC_max` | DOD 最大 SOC | `en_DOD=1` 才生效 |
| `EMS_SOCMIN` | `SOC_min` | DOD 最小 SOC | `en_DOD=1` 才生效 |
| `SOC_ALARM` | `SocAlarmThreshold` | SOC 预警阈值 | 独立于 SOCmin |
| `MPPT_EQ_TL` / `MPPT_EQ_RT` | `mppt_eq_tl` / `mppt_eq_rt` | MPPT 均衡时间/实时 | — |

> ⚠️ `en_DOD=0` 时 `SOC_max=100, SOC_min=0, 两个回差=0`，等价于**关闭所有 SOC 限幅**（附录 B.1 的第一分支）。

### 需量 / 变压器

| 点位 | 字段 | 含义 |
|---|---|---|
| `EMS_PMLMAX` | `Pmlmax` | 最大需量功率 kW |
| `DEMAND_MARGIN` | `PmlmaxDiff` | 需量裕度，**0 时取 30** |
| `EMS_DG_DIFF` | `DgDiff` | 柴发差量 |
| `ENPROTECTRASLV` | `EnProtectTrasLV` | 变压器低压保护使能 |
| `PLVMLMAX` | `PLVmlmax` | 低压侧最大需量 |
| `EMS_K4` | `k4` | 控制参数 K4 |
| `DYNAMIC_AUGMENT` | `DemandDiff` | 动态增容差值 |
| `EMS_DISCHARGE_THRESHOLD` | `upper_limit` | **放电阈值上限**（动态增容触发） |
| `EMS_CHARGE_STARTPOWER` | `lower_limit` | **充电启动功率下限** |

### 需量时间窗（含防呆）

| 点位 | 字段 |
|---|---|
| `EMS_DEMAND_START_HOUR` / `_MIN` | `DemandStartHour` / `DemandStartMin` |
| `EMS_DEMAND_END_HOUT` / `_MIN` | `DemandEndHour` / `DemandEndMin` |
| `DEMAND_PERIOD_START_HOUR` / `_MIN` | `DemandPeriodStartHour` / `Min` |
| `DEMAND_PERIOD_END_HOUR` / `_MIN` | `DemandPeriodEndHour` / `Min` |
| `DEMAND_WINDOWS_TIME` | `DemandWindowsTime` | 窗口时长（min） |
| `DEMAND_ALGORITHM_TARGET` | `DemandAlgorithmTarget` | 算法目标值（kW） |
| `DEMAND_CHARGE_ENABLE` | `EnDemandCharge` | 需量充电使能（默认开） |
| `DEMAND_MARGIN_POWER` | `DemandMarginPower` | 需量余量（kW） |
| `DEMAND_PV_CTRL_ENABLE` | `EnDemandPvCtrl` | 光伏参与控制 |
| `DEMAND_MIN_DOD_PCT` | `DemandMinDodPct` | 放电最低百分比 % |
| `DEMAND_CTRL_MODE` | `DemandCtrlMode` | 0 手动 / 1 自动 / 2 固定降需 |
| `DEMAND_CHARGE_POWER` | `DemandChargePower` | 充电功率 |
| `DEMAND_DYNAMIC_ADJUST_EN` | `EnDemandDynamicAdjust` | 动态调整使能 |
| `DEMAND_MAX_VALUE_CLEAR_EN` | `DemandMaxValueClearEn` | 最大值清零使能 |

需量测量值（运行时写回，不配置）：`LOAD_DEMAND_VALUE` / `LOAD_DEMAND_MAX_VALUE` / `LOAD_DEMAND_REAL_VALUE` / `GRID_DEMAND_VALUE` / `GRID_DEMAND_MAX_VALUE` / `GRID_DEMAND_REAL_VALUE`。

**防呆规则**（`:5124-5136`）：若 `EndHour ≤ StartHour && EndMin ≤ StartMin` 且两者不全等，则把结束时间**自动改写**为开始时间并回写点位。迁移必须保留这个静默修正，否则时间窗可能整段失效。

### 交流 / 光伏 / 其他

| 点位 | 字段 | 含义 |
|---|---|---|
| `EN_AC_C2D` | `en_ac_c2d` | 交流充转放（谷时储能可放） |
| `EN_AC_D2C` | `en_ac_d2c` | 交流放转充（峰时光伏充储能） |
| `ACTION_TIMEOUT` | `action_timeout` | 动作超时 |
| `DG_CAP_PRO` | `DG_cap_pro` | 柴发容量比例 |
| `BMS_POWER_LIMIT` | `en_bms_power_limit` | BMS 功率限制使能（附录 F.6） |
| `PV_KM` | `pv_km` | 光伏系数（%），0 时用 `DOWN_PV_KM=0.5` |
| `PV_MODE` | `pv_mode` | 光伏模式（1=功率） |
| `PV_ISCTRL` | `pv_isctrl` | 光伏是否可控 |
| `DEAD_NIGHT` | `dead_night` | 夜间停机 |
| `EMS_ADJPRERIOD` | `sleep_pcs` | PCS 休眠/调整周期 |
| `EMS_CFG_SOURCES` | `EmsCfgSources` | 配置来源 |
| `CALENDAR_UPDATE` | `CalendarUpdate` | 计划表更新状态（A.12） |

### 充电桩（仅 `choose_func == CHARGING_PILES` 时装载）

`PCU_TOTAL_POWER`→`pcu_total_power`、`PCU_POWER_LIMIT`→`pcu_power_limit`、`MAX_LOAD_LIMIT`→`max_load_limit`、`EN_EXPANSION`→`pcu_en_threshold`、`EXPANSION_TARGET`→`pcu_target_power`、`EXPANSION_START`→`pcu_start_threshold`、`EXPANSION_END`→`pcu_end_threshold`、`PILE_MAX_POWER`→`pcu_max_power`、`PILE_MIN_POWER`→`pcu_min_power`、`PILE_ADD_THRESHOLD`→`pcu_add_threshold`、`PILE_REDUCE_THRESHOLD`→`pcu_reduce_threshold`。

---

## I.2 动态增容（DC 拓扑，`dc.c:823-1000`）

### I.2.1 双阈值触发

```
upper_limit = EMS_DISCHARGE_THRESHOLD      # 放电阈值（超过即需要放电）
lower_limit = EMS_CHARGE_STARTPOWER        # 充电启动下限
DemandDiff  = DYNAMIC_AUGMENT              # 增容差值

if (grid_power > upper_limit && (int)pcs_power == 0)  → flag = 1（放电态）
   进入时若 flag 变化：xl_antiReflux(0,0,0,0,0,0,0, flag=1) 清窗口
else if (grid_power < lower_limit && (int)pcs_power == 0) → flag = 2（充电态）
   同样清窗口
```

**只在 PCS 实际功率为 0 时才切换** —— 防止边调边切导致振荡。

### I.2.2 flag = 1（放电）

```
if (grid_power >= upper_limit)
    PCS_power = xl_antiReflux(grid_power,
                              upper_limit + DemandDiff,      # 目标 + 差值
                              1,                             # filter
                              dischargeMaxPower,             # PCS 上限
                              0,
                              pcs_power,
                              upper_limit,                   # _Pmlmax
                              0);
    pcs_exp_power = PCS_power
    分发: cabinet_pcs_exp_power_set → DCE_discharge_mppt_exp_power
    dis_power_en = 0
else
    dis_power_en = 1        # 门限以下不再放电
```

### I.2.3 flag = 2（充电）

```
BMS_power = cabinet_bms_centering()      # SOC 回中功率（附录 B.2 的多柜版）
if (time_charge_en && BMS_power < 0)     # 在需量时间窗内 且 需要充电
    若 EnProtectTransf == 1: 按 K1 做变压器需量限幅（同 F.5）
```

`time_charge_en = is_time_in_range(DemandStartHour, DemandStartMin, 0, DemandEndHour, DemandEndMin, 0)`。

### I.2.4 与其他策略的关键差异

| 项 | 削峰填谷 | 动态增容 |
|---|---|---|
| 触发 | 计划表时段 | 关口功率突破上下阈值 |
| 防逆流函数 | `antiReflux()` | **`xl_antiReflux()`**（变体，目标值不同） |
| 目标功率 | 计划功率 | `upper_limit + DemandDiff` |
| 充电 | 按计划功率 | 按 SOC 回中 + 需量时间窗 |
| 窗口复位 | 时段切换 | flag 变化时 |

> 迁移时**不能**把动态增容套到 `antiReflux()` 上——两者参数语义不同（`xl_` 版用 `_Pmlmax` 作为目标锚点）。

---

## I.3 虚拟 BAU 聚合（`virtual_bau.c`）

多 BCU（电池簇）聚合成一个虚拟 BAU（电池阵列单元），对外表现为单设备。

| 聚合方式 | 回调 | 语义 |
|---|---|---|
| 平均 | `bau_node_avg_sync_tab_cb`（`:217`） | SOC/温度类取平均 |
| 求和 | `bau_node_sum_sync_tab_cb`（`:252`） | 电流/功率类求和 |
| 或 | `bau_node_or_sync_tab_cb`（`:285`） | 告警位按位或 |
| 与 | `bau_node_and_sync_tab_cb`（`:325`） | 状态位按位与（全在线才算在线） |
| 电压/充电功率 | `bau_node_vol_charg_power_tab_cb`（`:365`） | 特例：电压×充电能力的合成 |

接口：`register_vir_bau_info(chan, dev, curdev_no, bau_no, displayName)`（`:130`）、`get_bcu_dev_info(no, group)`（`:206`）。

`bms_map.c` 是同一套机制的 BMS 侧实现（`register_ext_tag` / `register_ext_info` / `get_ext_tag`），用于把厂商私有 BMS 点位映射成标准点。

**迁移注意**：这套"聚合回调"是 iems_v3 表达"多簇合一"的手段。EdgeC 的 DataHub 是槽位模型，需要显式的"聚合 stage"，不能靠同名点自动覆盖。

---

## I.4 迁移落地清单

| 项 | 必须一致 |
|---|---|
| 100+ 个参数点位名 | ✅ 点位名冻结（云端按名下发） |
| `en_DOD=0` 时 SOC 上下限/回差强制 100/0/0/0 | ✅ |
| `PmlmaxDiff=0 → 30` 默认裕度 | ✅ |
| 需量时间窗防呆静默改写 | ✅ |
| 动态增容用 `xl_antiReflux` + `upper_limit+DemandDiff` | ✅ |
| 动态增容只在 PCS 功率为 0 时切换 flag | ✅ |
| flag 切换清窗口 | ✅ |
| 虚拟 BAU 的 5 种聚合方式 | ✅ |

## I.5 验收

- [ ] 参数点位全表导入后，`microgrid_ctrl` 每个字段取值与旧版一致（表驱动测试，逐字段断言）。
- [ ] `en_DOD` 0/1 切换时 SOC 限幅行为按 I.1 表变化。
- [ ] 动态增容：构造 grid 越过 upper_limit 的场景，PCS 目标功率等于 `xl_antiReflux` 旧实现输出（偏差 ≤1%）。
- [ ] PCS 不为 0 时不切换 flag（注入场景验证）。
- [ ] 需量时间窗配置成 `end < start` 时被自动改写且点位回写。
- [ ] 虚拟 BAU：3 个 BCU 的 SOC 平均值、功率和、告警或、在线与、充电能力合成结果与旧版一致。



---

<!-- file: APPENDIX-J-VIRTUAL-DC.md -->

# 附录 J：虚拟 BAU、虚拟 EMS 上报、DC 备电与光伏均衡

> 来源：`virtual_bau.c`、`bms_map.c`、`iot/msg.c:2649-2673`、`microgridtopology_dc.c:581-796`、`micro_dev_model.c:4044-4160,4570-4650`。收尾附录。

---

## J.1 虚拟 BAU（多电池簇聚合成单设备）

### J.1.1 暴露的 15 个点位（`virtual_bau.c:26-42` 原文）

| no | description | displayName | type |
|---|---|---|---|
| `SOC` | SOC(%) | RackSOC(%) | **1** |
| `RackMaxVoltage` | RackMaxVoltage | Rack单体电压最高值(mV) | 0 |
| `RackMinVoltage` | RackMinVoltage | Rack单体电压最低值(mV) | 0 |
| `CellVolLowWarn2` | 同名 | 单体欠压二级报警 | 0 |
| `CellVolLowWarn3` | 同名 | 单体欠压三级报警 | 0 |
| `RackVolLowWarn2` | 同名 | 总电压欠压二级报警 | 0 |
| `RackVolLowWarn3` | 同名 | 总电压欠压三级报警 | 0 |
| `CellVolHighWarn2` | 同名 | 单体过压二级报警 | 0 |
| `CellVolHighWarn3` | 同名 | 单体过压三级报警 | 0 |
| `RackVolHighWarn2` | 同名 | 总电压过压二级报警 | 0 |
| `RackVolHighWarn3` | 同名 | 总电压过压三级报警 | 0 |
| `RackMaxChargeCur` | RackMaxChargeCur(A) | BMS最大充电电流(A) | 0 |
| `RackMaxDisChaCur` | RackMaxDisChaCur(A) | BMS最大放电电流(A) | 0 |
| `RackVoltage` | RackVoltage(V) | Rack电池总电压(V) | 0 |
| `Online` | Online | 在线（0离线/1在线） | 0 |

`type=1` 表示特殊类型（SOC 需要按容量加权而非简单平均，见 J.1.3）。

### J.1.2 七种聚合方式（`virtual_bau.c:166-204`）

| 聚合 | 点位清单 |
|---|---|
| **avg** | `CURRENT_SOC` |
| **sum** | `RACK_MAX_CHARGE_CUR`、`RACK_MAX_DISCHA_CUR` |
| **or** | `CELL_UNDER_VOL2`、`CELL_UNDER_VOL3`、`RACK_UNDER_VOL2`、`RACK_UNDER_VOL3`、`CELL_OVER_VOL2`、`CELL_OVER_VOL3`、`RACK_OVER_VOL2`、`RACK_OVER_VOL3` |
| **and** | `STATE_ONLINE` |
| **vol_charg_power** | `RACK_VOLTAGE`（电压 × 充电能力合成） |
| **max** | `RACK_MAX_VOLT` |
| **min** | `RACK_MIN_VOLT` |

回调：`bau_node_{avg,sum,or,and,vol_charg_power,max,min}_sync_tab_cb`（`:217/252/285/325/365/…`）。

> 附录 I.3 写的"5 种"是早期估计，以此处 **7 种** 为准。

### J.1.3 注册与上限

```c
register_vir_bau_info(chan_ptr, dev, curdev_no, bau_no, displayName)
  1. ua_server_add_single_dev_node(... bau_no ...)    // 在 UA 地址空间建虚拟设备节点
  2. 按 bau_desc[] 建 15 个 tag 并挂到 UA
  3. dev->ext_par = bau_map_ext_info{tag_arr, tag_sum}
  4. dev->ext_fun = bau_ex_fun
```

- 聚合组上限 **10**（`g_bcu_dev_arr[10]`，`:163`）
- 组信息查询：`get_bcu_dev_info(no, group)`（`:206`）
- `bau_map_ext_info = { tag_t **tag_arr; int tag_sum; }`

`bms_map.c` 是同一机制的 BMS 侧实现：`register_ext_tag` / `register_ext_info` / `get_ext_tag`（`bms_map.c:151/241/278`），把厂商私有 BMS 点位映射成标准点。

### J.1.4 迁移注意

"虚拟设备"在 iems_v3 里是**运行时注册到 UA 地址空间的真实节点**，北向能像读真实设备一样读它。EdgeC 的槽位模型没有"运行时新增设备节点"的概念，需要在注册阶段静态声明这些聚合设备，或用动态槽位 API 注册。这是 MIG-01 的一个遗漏点。

---

## J.2 虚拟 EMS 上报（`msg.c:2649-2673`）

```c
int mqtt_msg_report_realtime_viriems_data(struct COMM_GUIYUE_T *msg)
{
    topic = replaceSubstring(topic, "did", deviceID);
    mosquitto_publish(g_mosq, NULL, topic, msg->payloadLength, msg->payload, 0, false);
    return 0;
}
```

与普通上报的差异：

| 项 | 普通上报 | 虚拟 EMS 上报 |
|---|---|---|
| 数据来源 | 逐点组包（`MODEL_DATA_POINT_PACKAGE_T`） | **上游已组好的 `msg->payload` 整包直发** |
| 分片 | 200 点/包 | 不分片，原样发 |
| 类型转换 | `pointposition` 决定小数位 | 不做任何转换 |
| 压缩版本 | `mqtt_report_realtime_send_lz4_data` | `mqtt_msg_report_realtime_viriems_lz4_data`（`:3211`），对整包再压缩 |
| QoS | 0 | 0 |

> 迁移含义：虚拟 EMS 的 JSON 由 `ems_upgrade.c`（策略下发侧）生成，格式与普通上报**不必相同**。EdgeC 若统一走一条序列化路径，需要为虚拟 EMS 保留"整包透传"通道。

---

## J.3 DC 拓扑：光伏消纳与应急备电

### J.3.1 光伏消纳（`dc.c:581-659`）

```
plan_statu = DISCHARGE_DIRECTION            // 强制按放电态处理
if (!en_photovoltaic) return                // 无光伏直接退出

cabinet_bms_protect()                       // BMS 限幅（含 SOC 比例衰减）
PCS_power = 
    EnTraceLoad ?  antiReflux(grid - (grid + pcs_power)*TraceLoad, 1, 1, dischargeMaxPower, 0, pcs_power, 0)
  : en_anti_reflux ? antiReflux(grid, anti_reflux, 1, dischargeMaxPower, 0, pcs_power, 0)
  : dischargeMaxPower
pcs_exp_power = PCS_power
BMS_power = cabinet_bms_centering()         // SOC 回中

if (en_photovoltaic) Multi_cabinet_power_distribution(PCS_power)
else                 traverse_cab_dev_func(cabinet_pcs_exp_power_set)

MPPT_power = PCS_power - BMS_power          // 光伏补差
PCS_set_power(PCS_power, 0)
MPPT_set_power(MPPT_power, 0)
```

**MPPT 目标 = PCS 目标 − BMS 回中功率**：BMS 要充电（负）时光伏目标被抬高，从而吸收余电。

### J.3.2 应急备电（`dc.c:665-796`）——三重变压器保护

```
BMS_power = cabinet_bms_centering()
tmp_charge_power_max = chargeMaxPower

if (EnProtectTransf == 1)        // 变压器容量保护
    _Pmlmax = Pmlmax * K1/100
    PCS_power = xl_antiReflux(grid_appower, _Pmlmax + PmlmaxDiff, 1, 0,
                              tmp_charge_power_max, pcs_power, _Pmlmax, 0)
else if (EnProtectTransf == 2)   // 最大需量保护
    max_demand = min(Pmlmax, MaxDemand)
    max_demand_limit = max(max_demand - PmlmaxDiff, 0)
    PCS_power = xl_antiReflux(grid_power, max_demand, 1, 0,
                              tmp_charge_power_max, pcs_power, max_demand_limit, 0)
else                             // 无保护
    PCS_power = tmp_charge_power_max

if (EnProtectTrasLV == 1)        // 低压侧变压器保护（叠加）
    _Pmlmax = Pmlmax * k4/100
    power_tmp = xl_LV_antiReflux(grid_appower, _Pmlmax + PmlmaxDiff, 1, 0,
                                 tmp_charge_power_max, pcs_power, _Pmlmax, 0)
    PCS_power = min(PCS_power, power_tmp)      // 负充正放 → 取最小充电功率
```

三个保护可**同时生效**，低压侧是叠加上去的（取更严的那个）。

### J.3.3 参数依赖

`K1`（变压器系数 %）、`k4`（低压侧系数 %）、`Pmlmax`、`PmlmaxDiff`、`MaxDemand`、`chargeMaxPower`。注意 `EnProtectTransf` 是 `usercfg_variant` 字段，与 `EnProtectTrasLV`（`microgrid_ctrl`）来源不同。

---

## J.4 多柜光伏均衡算法（`micro_dev_model.c:4044-4160`）

### J.4.1 初始化

```c
Photovoltaic_adjust_init(&inf, exp_power, step_value, pulse_peak, Balanced_step, num)
// step_value = microgrid_ctrl.mppt_eq      (均衡参数)
// pulse_peak = microgrid_ctrl.mppt_eq_tl   (均衡时间)
// Balanced_step = microgrid_ctrl.mppt_eq_rt (均衡实时参数)
```

### J.4.2 算法（`:4063-4160`）

```
第一遍：识别盈缺
  power_all += output_power
  if (output_power < exp_power * k_i)  Sle=0 (欠缺), sle_0++
  else                                 Sle=1 (富余), sle_1++, power_sle_1 += output_power

if (power_all < exp_power)   // 总体不足 → 均匀抬升
    def = (exp_power - power_all) / num
    tmp = min(def, Step_value)
    tmp = min(tmp, Pulse_peak / num)
    tmp = min(tmp, Step_value)
    // 三层限制：① 缺省均分 ② 总跃进不超脉冲峰值 ③ 单设备跃进不超 Step_value
    ∀i: power_set_i = output_power_i + tmp
else                         // 总体富余 → 按欠缺柜均衡
    ∀i 且 Sle==0:
        tmp_Balanced_step = min(Balanced_step, Pulse_peak / sle_0)
        tmp_Balanced_step = min(tmp_Balanced_step, Step_value)
        power_set_i = output_power_i + tmp_Balanced_step
```

`k_i` 是各设备容量占比（`Photovoltaic_power_adjust.info[i].k`）。

### J.4.3 调用点

| 场景 | 调用 |
|---|---|
| 光伏消纳（有光伏） | `Multi_cabinet_power_distribution(PCS_power)` → 内部 `Photovoltaic_regulation_algorithm` |
| 充电分配 | `Multi_cabinet_power_distribution_charge(exp_power, charge_max)`（`:4608`），只用期望充电的柜参与 |
| 单柜 | `micro_dev_model.c:3460`，num = 该柜 MPPT 数 |

---

## J.5 迁移落地清单

| 项 | 必须复刻 |
|---|---|
| 虚拟 BAU 15 点位 + 7 种聚合 | ✅ |
| 聚合组上限 10 | ✅ |
| 虚拟设备是 UA 真实节点（北向可读） | ✅ EdgeC 需静态声明或动态注册 |
| 虚拟 EMS 整包直发（不重组、不分片） | ✅ |
| MPPT 目标 = PCS 目标 − BMS 回中 | ✅ |
| 三重变压器保护（1=容量 / 2=最大需量 / 低压侧叠加） | ✅ |
| 光伏均衡的盈缺识别 + 三层限制 | ✅ |

## J.6 验收

- [ ] 3 个 BCU 合成 BAU：SOC 平均、电流和、告警或、在线与、电压与充电能力合成，五类结果与旧版一致。
- [ ] 第 11 个聚合组注册时被拒绝（上限 10）。
- [ ] 虚拟 EMS 上报：抓包内容与旧版**逐字节一致**（不重组、不分片）。
- [ ] DC 光伏消纳：给定 grid/BMS 回中功率，MPPT 目标 = PCS 目标 − BMS 功率。
- [ ] `EnProtectTransf=1/2` 分别注入，充电功率限值与旧版一致；两者 + 低压侧同时开启时取最严。
- [ ] 4 柜光伏均衡：总不足时各柜抬升量相等且不超三层限制；总富余时只抬欠缺柜。



---

<!-- file: APPENDIX-K-ALARM-RUNTIME.md -->

# 附录 K：告警运行时完整模型（规则表 + 文案库 + 关联键）

> 来源：`src/alarm_control/alarm_define.c:9-117`（**内置规则表**）、`alarm_define.h:36-190`、`alarminfo/zh_CN/alarm_def.json`（**文案库**，3.17MB）。
>
> 关键结论：**告警判定规则写在 C 代码里，文案写在 JSON 里，两者用 `alarmCode` 关联**。JSON 不是规则文件。

---

## K.1 三层模型

```
① 内置规则表  alarm_config_list[]        (alarm_define.c，编译期固定，15 个设备类型)
      每个规则 = { tag名, alarmCode, reasonCode, 附加参数[], 条件, 阈值, 子条件[] }
                    │
                    │  运行时按设备实例展开（LC 用 $DEV_NO. 前缀）
                    ▼
② 运行时实例  alarm_tag_t (按 tag 绑定多规则，上限 512)
              alarm_real_t (活动告警实例：状态/触发时刻/恢复时刻/附加串)
                    │
                    │  按 alarmCode 查文案
                    ▼
③ 文案库  alarminfo/{zh_CN,en_US}/alarm_def.json
      16 个 vendor_model，3821 条，每条 11 字段（分类/等级/实体类型/原因/处置建议/模板）
```

---

## K.2 内置规则表全表（15 类型 / 66 条规则）

`alarm_define.c:9-115`，每类型最多 `DEV_DEFINE_ALARM_NUM = 32` 条。

### EMS（`DEV_TYPE_EMS`，27 条）

| 点位 | alarmCode | reasonCode | 条件 | 值 | 子条件 | 附加参数 |
|---|---|---|---|---|---|---|
| `EMS.EMS_SOCMIN` | 20003 | 0 | `>=` | 1 | `EMS.EnProtectDOD >= 1` | `EMS.EMS_SOCMIN; EMS.EMS_SOCMAX; BMS.SOC` |
| `EMS.IO_PROTECT` | 20004 | 5 | `>=` | 1 | — | — |
| `EMS.METER_ERROR` | 20004 | 8 | `>=` | 1 | — | — |
| `EMS.TEMP_CTRL_ERR` | 20004 | 10 | `>=` | 1 | — | — |
| `EMS.ALL_FIRE` | 20004 | 11 | `>=` | 1 | — | — |
| `EMS.USER_STOP1/2/3` | 20004 | 12/13/14 | `>=` | 1 | — | — |
| `EMS.USER_STOP_CHA1/2/3` | 20004 | 15/16/17 | `>=` | 1 | — | — |
| `EMS.USER_STOP_DISCHA1/2/3` | 20004 | 18/19/20 | `>=` | 1 | — | — |
| `EMS.METER_ERROR` | 20006 | 0 | `>=` | 1 | — | — |
| `EMS.FIRE` | 20007 | 2 | `>=` | 1 | — | — |
| `EMS.EXTERN_FIRE` | 20007 | 1 | `>=` | 1 | — | — |
| `EMS.ALL_FIRE` | 20010 | 1 | `>=` | 1 | — | — |
| `EMS.EMS_POWER` | 20020 | 0 | `>=` | 1 | — | — |
| `EMS.SINGLE_MIN_VOLTAGE` | 20021 | 0 | `>=` | 1 | — | `SINGLE_MIN_VOLTAGE; SINGLE_MAX_VOLTAGE; BMS.RACK_MIN_VOLT; BMS.RACK_MAX_VOLT` |
| `EMS.PROHIBITE_CHARGE` | 20013 | 0 | `>=` | 1 | — | `DOD_LIMITED; BMS.CELL_OVER_VOL2/3; BMS.RACK_OVER_VOL2/3` |
| `EMS.PROHIBITE_DISCHARGE` | 20014 | 0 | `>=` | 1 | — | `DOD_LIMITED; BMS.CELL_UNDER_VOL2/3; BMS.RACK_UNDER_VOL2/3` |
| `EMS.EMS_CPU_HIGH` | 20023 | 0 | `>=` | 1 | — | — |
| `EMS.EMS_MEM_HIGH` | 20024 | 0 | `>=` | 1 | — | — |
| `EMS.EMMC_DISK_HIGH` | 20025 | 0 | `>=` | 1 | — | — |
| `EMS.SSD_DISK_HIGH` | 20025 | 1 | `>=` | 1 | — | — |

> 注意 `20004` 是高复用的"业务告警码"，靠 `reasonCode` 区分具体原因（5/8/10/11/12…20）。迁移时 `alarmCode+reasonCode` 才能唯一确定一条告警。

### LC（`DEV_TYPE_LC`，6 条，`$DEV_NO.` 前缀）

| 点位 | alarmCode | reasonCode | 条件 | 值 |
|---|---|---|---|---|
| `Online` | 10001 | 0 | `<=` | 0 |
| `SYSTEM_STATUS` | 20004 | 0 | `>=` | 1 |
| `$DEV_NO.EMS_SOCMIN` | 20003 | 0 | `>=` | 1（子条件 `$DEV_NO.EnProtectDOD >= 1`） |
| `$DEV_NO.DOD_LIMITED` | 20013 | 0 | `>=` | 1 |
| `$DEV_NO.DOD_LIMITED` | 20014 | 0 | `>=` | 1 |
| `$DEV_NO.SINGLE_MIN_VOLTAGE` | 20021 | 0 | `>=` | 1 |

`$DEV_NO.` 在装载时替换为具体从柜编号（`LC1..LCn`），使同一套规则实例化到每个从柜。

### 其余类型（各 2 条：离线 + 通道锁）

| 类型 | 离线点 | 离线码 | 通道锁码 | 通道锁 reasonCode |
|---|---|---|---|---|
| `METER` | `Online` | 10004 | 10020 | 4 |
| `AC` / `AIRECOND` | `Online` | 10005 | 10020 | 5 |
| `OTHERS` / `DIDO` | `Online` | 10012 | 10020 | 6 / 10 |
| `TMS` / `LIQUID_COOL` | `Online` | 10010 | 10020 | 8 |
| `HUMITURE` | `Online` | 10011 | 10020 | 9 |
| `BMS` | `Online` | 10003 | 10020 | 3 |
| `PCS` | `Online` | 10002 | 10020 | 2 |
| `PV` | `Online` | 10013 | 10020 | 11 |
| `MPPT` | `Online` | 10014 | 10020 | 12 |
| `UPS` | `Online` | 10009 | 10020 | 7 |

### BMS 独有条目（7 条）

| 点位 | alarmCode | reasonCode | 条件 | 值 | 子条件 |
|---|---|---|---|---|---|
| `CELL_OVER_VOL3` | 20004 | 1 | `>=` | 1 | `EMS.EnBmsAlarm >= 1` |
| `CELL_UNDER_VOL3` | 20004 | 2 | `>=` | 1 | `EMS.EnBmsAlarm >= 1` |
| `RACK_OVER_VOL3` | 20004 | 3 | `>=` | 1 | `EMS.EnBmsAlarm >= 1` |
| `RACK_UNDER_VOL3` | 20004 | 4 | `>=` | 1 | `EMS.EnBmsAlarm >= 1` |
| `Online` | 20004 | 7 | `<=` | 0 | — |
| `RACL_VOLTAGE` | 20012 | 1 | `<=` | `DC_TOTAL_VOL_LIMIT` | 附加 `EMS.RackVoltage` |

### PCS 独有条目

| 点位 | alarmCode | reasonCode | 条件 |
|---|---|---|---|
| `Online` | 20004 | 6 | `<=` 0 |
| `PCS_FAULT` | 20004 | 9 | `>=` 1 |

---

## K.3 枚举（`alarm_define.h:47-81`）

| 枚举 | 值 | 含义 |
|---|---|---|
| `CONDITION_GT` | 0 | `>` |
| `CONDITION_GE` | 1 | `>=` |
| `CONDITION_EQ` | 2 | `==` |
| `CONDITION_LT` | 3 | `<` |
| `CONDITION_LE` | 4 | `<=` |
| `EMMS2_SEVERITY_CLEAR` | -1 | 清除 |
| `EMMS2_SEVERITY_WARNING/MINOR/MAJOR/CRITICAL` | 0/1/2/3 | 提示/一般/重要/严重 |
| `EMMS2_CATEGORY_COMMUNICATION` | 0 | 通讯 |
| `EMMS2_CATEGORY_CUTOMIZED` | 1 | 定制 |
| `EMMS2_CATEGORY_EQUIPMENTS` | 2 | 设备 |
| `EMMS2_CATEGORY_RESOURCES` | 3 | 资源 |
| `EMMS2_CATEGORY_SERVICES` | 4 | 服务 |

---

## K.4 附加参数（`%s` 渲染）机制

`alarm_info_t.para_list` = JSON 里的 `additionalInfoParas`，格式 `"tag1;tag2;"`；
`additional_para` 运行期把每个 tag 的当前值取出来，按顺序填进 `additionalInfo` 的 `%s`。

```c
typedef struct alarm_val_t {
    void*   tags[16];     // 参与填充的 tag
    uint8_t addtype[16];  // 0=tag 的值, 1=displayname
    uint8_t spilit[16];   // 1=此条结束需分割上报
    int     num;
} alarm_val_t;
```

> 迁移注意：`%s` 个数必须与 `additionalInfoParas` 中 tag 个数一致，否则渲染越界或漏值。文案侧（JSON）与规则侧（C 表）是两个文件，天然会漂。

---

## K.5 与点表的交叉验证（实测，重要）

用仓库 `config/tag_addr_map.json` 对 `alarm_def.json` 做交叉比对：

| 项 | 数值 |
|---|---|
| 仓库点表点位数 | **189** |
| 告警条目 | 3821 |
| 不同 tag 名 | 163 |
| 其中 `NULL*` 占位 | 131 个 tag 名 |
| 非占位 tag 名 | 32 |
| 能匹配到点表（按点名后缀） | **9 / 32** |
| 匹配不上的例子 | `Online`、`RackVolLowWarn3`、`CellVolHighWarn3`、`DevFault`、`TempCtrlErr`、`AllFire`、`ExFire`、`Fire`、`EMSPower`、`CellThresholdAlarm`、`NeedRecharge`、`FaultCode1/2` |

结论：
1. 仓库里的 `tag_addr_map.json` **只是 189 点的样例**，不是现场完整点表（现场是 500~1500 点量级）。
2. 告警文案库里有大量 tag 在样例点表中不存在，属正常（对应 PCS/BMS 厂商私有故障码 `FaultCode1/2`、`NULL*` 占位）。
3. **`alarm_def.json` 只是文案字典**，真正的"哪个点的值触发哪条告警"在 `alarm_config_list`（K.2）。这点与之前的假设相反。

---

## K.6 队列与容量

| 常量 | 值 | 位置 |
|---|---|---|
| `ALARM_CHILD_NUM_MAX` | 512 | `alarm_define.h:38`（单 tag 最多绑定告警数） |
| `ALARM_CHILD_CONDS_NUM_MAX` | 16 | `:39`（单条告警最多附加参数/子条件） |
| `ALARM_CONDS_CB_NUM` | 100 | `:191` |
| `DEV_DEFINE_ALARM_NUM` | 32 | `:36`（单设备类型内置规则上限） |
| `MAX_ALARM_QUEUE_SIZE` | 1000 | `:41` |
| `MAX_ALARM_REPORT_QUEUE_SIZE` | 1000 | `:42` |

---

## K.7 迁移映射

| iems_v3 | EdgeC |
|---|---|
| `alarm_config_list[]`（C 表） | `iems_alarm_rule_t[]`——**建议直接搬成 C 表**，别做成配置文件（编译期固定是原设计意图） |
| `alarm_def.json`（文案） | `iems_alarm_text_t`，启动装载，按 `alarmCode + reasonCode + lang` 索引 |
| `$DEV_NO.` 前缀 | 实例化时替换为设备编号 |
| `alarm_tag_t`（按 tag 索引规则） | `map<slot_id, rule_list>` |
| `alarm_real_t`（活动告警） | `iems_alarm_active_t` + sqlite `alarm_real` 表 |
| `alarm_val_t`（附加参数） | 保留 `addtype` / `spilit` 语义 |
| 告警码段 `10000` 通讯 / `20000` 业务 | 保持不变（北向/云端按码解析） |

---

## K.8 验收

- [ ] 66 条内置规则逐条表驱动测试：构造点位值 → 断言 `(alarmCode, reasonCode)` 与状态（raise/recovery）。
- [ ] `$DEV_NO.` 实例化：LC1/LC2 各自独立产生告警，互不串号。
- [ ] `20004` 复用码按 `reasonCode` 区分（至少覆盖 5/8/10/11/12..20）。
- [ ] 文案库按 `(alarmCode, reasonCode, lang)` 能查到全部 3821 条。
- [ ] `additionalInfo` 的 `%s` 全部能渲染（EMS 140 条全覆盖）。
- [ ] 队列满 1000 条时不丢最新、不崩溃（注入压测）。

---

## K.9 运行时行为（`alarm_control.c:189-398`）——**没有防抖**

### 巡检节拍

```c
alarm_control_thread:
    sleep(20);                    // 启动后先等 20 秒（等采集就绪）
    while (true) {
        sleep(1);                 // ← 1 秒巡检一次，这就是全部的"节流"
        hash_intptr_iter(&alarm_tag_hash, traverse_alarm_tag_hash, NULL);
        if (time(NULL) % 86400 == 0) delete_staledated_alarm(10000);   // 每天清一次，保留 10000 条
    }
```

> **旧版没有防抖窗口、没有延时确认、没有次数阈值**。条件成立的那一拍立刻 raise，下一拍不成立立刻 recovery。迁移时若自行加防抖，必须作为显式增强并注明差异，否则现场告警时序会与旧版不一致。

### 判定顺序（`is_alarm`，`:270-291`）

```
1. alarmCode 在屏蔽表 → 直接 false（不触发，也不恢复）
2. 遍历 condition[0..condition_num-1]（主条件 + 子条件），全部 AND：
   checkout_condition() 按 data_type 分别比较 int / float
3. 全部成立 → 触发
```

`checkout_condition`（`:189-267`）：`GT/GE/EQ/LT/LE = 0..4`；`tag == NULL` 视为 false；`CONDITION_ERROR/MAX` 一律 false。

### 触发流程（`deal_alarm_event`，`:307-358`）

```
if (is_alarm) {
    if (find_alarm_real_from_queue(alarmCode, reasonCode, tag) != NULL) continue;   // 去重三键
    real = create_alarm_real_node(tag, info)
    push_alarm_real_to_queue(real)
    flush_alarm_db_to_database(real)        // 立即落库
} else {
    real = find_and_del_alarm_real_from_queue(alarmCode, reasonCode, tag)
    if (real) { real->recovery = now_ms; real->status = ALARM_RECOVERY;
                recovery_alarm_to_db(real); destory_alarm_real(real); }
}
```

**去重键 = `alarmCode + reasonCode + tag`**（`find_alarm_real_from_queue`，`:601`）。同一 tag 绑多条规则时各自独立。

---

## K.10 屏蔽清单格式

文件 `/app/config/emms2_alarm_disable_list.json`（`ALARM_DISABLE_LIST_FILE`，`alarm_define.h:16`）：

```json
{ "forbidden": [10000, 20004, 10020] }
```

- 顶层键 **`forbidden`**，值是整数数组
- **只按 `alarmCode` 屏蔽，不能按 `reasonCode` 屏蔽**（`get_forbidden_alarm_code_from_file`，`:478-514`）→ 屏蔽 `20004` 会把 20+ 条业务告警一起屏蔽
- 文件缺失/解析失败时静默跳过（`goto ERR0`，不报错）
- 支持云端全量刷新（`add_forbidden_alarm_code`，`:528`）

> 迁移必须保留"只能按 code 屏蔽"这个粒度限制，否则现场已下发的屏蔽清单语义会变。

---

## K.11 附加参数串构造（`get_additional_param_string`，`:622-683`）

```
for (i = 0; i < additional_para->num; i++) {
    sep   = (spilit[i] == 1) ? ';' : ','
    addtype == 1 → "<设备显示名>.<点位显示名><sep>"
    addtype == 2 → "<字符串本身><sep>"
    否则         → int: "%ld<sep>" / float: "%.2f<sep>"
    tags[i] == NULL → "(null),"
}
末尾去掉最后一个分隔符
```

要点：
- float 固定 **2 位小数**
- `spilit` 是**拼接分隔符**（`;` 而不是任务单元），与"分割上报"无关
- tag 缺失时输出字面量 `(null)`

---

## K.12 活动告警串输出（`get_alarm_string`，`:426-462`）

北向/云平台读的实时告警串：

```json
"messages":[
  {"alarmCode":20004,"reasonCode":5,"severity":3,
   "entityInstance":"LC1","additionalParam":"12.34,56.78","raiseTime":1732356000}
]
```

| 字段 | 来源 |
|---|---|
| `alarmCode` / `reasonCode` | 规则表 |
| `severity` | `alarm_info_t.severity`（`EMMS2_SEVERITY_*`，-1~3） |
| `entityInstance` | 告警实体的设备实例名（LC 场景是柜号） |
| `additionalParam` | K.11 拼出的字符串 |
| `raiseTime` | **秒**（`real->raise / 1000`） |

---

## K.13 码集合一致性实测（**发现 10 条缺文案**）

用脚本把 `alarm_config_list[]`（C 表）与 `alarm_def.json`（文案库）做集合比对：

| 项 | 结果 |
|---|---|
| C 表规则条数 | 66 |
| 唯一 `(alarmCode, reasonCode)` 对 | **57** |
| C 表用到的唯一 alarmCode | 25 |
| 文案库唯一 alarmCode | 51 |

**① C 表有、文案库整码缺失（4 个码 / 4 条规则）**

| alarmCode | 规则 |
|---|---|
| `10020` | 各设备 `STATE_CHANNELLOCK`（通道锁，12 个类型都发这个码） |
| `20023` | `EMS_CPU_HIGH` |
| `20024` | `EMS_MEM_HIGH` |
| `20025` | `EMMC_DISK_HIGH` / `SSD_DISK_HIGH`（reasonCode 0/1） |

**② 码存在但 reasonCode 缺失（6 条）**

`20004` 在文案库里只有 reasonCode `1..14`（EMS vendor_model）；C 表用了 `15/16/17/18/19/20`：

| reasonCode | 规则 |
|---|---|
| 15/16/17 | `USER_STOP_CHA1/2/3` |
| 18/19/20 | `USER_STOP_DISCHA1/2/3` |

→ 这 6 条告警触发后**查不到文案**，现场会显示空文案/未知告警。同理 `20004/0`（LC 的 `SYSTEM_STATUS`）在 EMS vendor_model 里也缺（LC vendor_model 有 0）。

**③ 文案库有、C 表未用（30 个码）**：`10000`、`10006`、`10101..` 等，属厂商预留/占位，正常。

> 结论：迁移**不能假定"码表与文案一一对应"**。第一步就要做这个集合比对，缺的 10 条要么补文案、要么在 EdgeC 侧映射到兜底文案。这条必须写进 MIG-09 的开工前置。



---

<!-- file: APPENDIX-N-POINT-API.md -->

# 附录 N：iems_v3 点位访问 API 全表（迁移对照基准）

> 来源：`src/tag.h:221-302`（`tag_t`）、`src/cc_lc_com/collector-api.c:380-611`（读写 API）、`src/proto_forward.c:479-533, 1353-1375`（名字解析与回调）。
>
> 这份表是 **MIG-01 的对照基准**：迁移后每一行都要有对等实现或明确的替代方案。

---

## N.1 `tag_t` 完整字段（`tag.h:221-302`）

| 分组 | 字段 | 类型 | 语义 |
|---|---|---|---|
| 标识 | `name` | `char[64]` | 点名（不含设备） |
| | `dev_tag_name` | `char[96]` | **`设备名.点名`，全局唯一键** |
| | `disp_name` | `char[64]` | 显示名（多语言） |
| | `desc` | `char*` | 描述 |
| 类型 | `data_type` | int | 0=int / 1=double（**运行时只有两种**） |
| | `point_type` | int | 只读/读写/告警（`PROPERTY_*`） |
| 缓存 | `read_cache` | union{long,double,char*} | 最新值 |
| | `last_read_cache` | 同上 | 上一次值 |
| | `read_cache_origin` | union{long,double} | **原始值**（未乘系数） |
| | `write_cache` | union{long,double,int} | 待写值；`state_code` 复用该 union 传状态码 |
| | `force_set_cache` | {value, valid} | 强制置数 |
| | `data_used` | u8 | 0=已用 1=未用 |
| 时间 | `last_read_time` / `read_cache_time` / `write_cache_time` | long long | 读/刷新/写时间 |
| | `last_history_save_time` | time_t | 历史最近写入 |
| | `sample_counts` | int | 采样计数（周期存储用） |
| 同步 | `rwlock` | `pthread_rwlock_t*` | 读写锁 |
| 归属 | `chan_ptr` / `dev_ptr` | void* | 所属通道/设备 |
| 回调 | `tag_value_flushed_cb[64]` | void* | **每帧刷新后**回调（无论是否变化） |
| | `tag_value_changed_cb[64]` | void* | **值变化后**回调 |
| | 两个 `_num` | int | 已注册数量（上限 `MAX_CB_NUM=64`） |
| 协议 | `proto_ptr` | void* | 寄存器映射结构（各协议不同） |
| | `funptr` | `tag_handle_fun` | 特殊点位处理函数 |
| | `no_fetch` | int | 写后是否等回复 |
| | `poll_list_type` / `poll_list_num` | char / int | 轮询策略：0=chunks_interv 1=chunks_nonstop |
| 北向 | `property` | int | 上报属性 |
| | `offset` / `scale` | double | 偏移/系数（**工程值 = 原始 × scale + offset**） |
| | `history_type` | `DATA_HISTORY_TYPE` | off/change/period/both |
| | `no_snapshoot` | int | 不进快照 |
| | `primary` | int | 主点位标记 |
| 状态 | `state_code` / `last_state_code` | int | 0 正常 |
| | `inited` / `active` | int | 初始化/激活 |
| 平台 | `node_id`（EN_OPCUA） / `node_rid`（EN_LC） | `UA_NodeId` | UA 地址空间镜像 |
| | `shm_tag_p` / `shm_adress_version` | | 共享内存发布 |
| 扩展 | `some_pr[PR_MAX]` | void* | 扩展指针槽（各模块自用，下标不可冲突） |

**容量常量**：`TAG_NAME_LEN=64`、`DEV_NAME_LEN=32`、`MAX_CB_NUM=64`、`MAX_EXTRA_NUM=5`。

---

## N.2 命名规则（迁移必须等价）

```c
snprintf(nod, NODE_SIZE, "%s.%s", dev_id, var_id);   // NODE_SIZE = TAG_NAME_LEN + DEV_NAME_LEN
```

- 键 = `设备编号.点名`，**字符串拼出来查 hash**
- 解析：`find_tag_by_name(var, nod)` → `hash_intptr_findptr(var->tag_map_hash, name, strlen(name), &tag)`
- 无命中返回 NULL；调用方多数**不检查返回值**（`dev_get_dev_tag_float` 直接返回 0.0）

> 迁移风险：名字打错不报错，只返回 0/未更新。EdgeC 用 `tag_id` 常量后这类错误变成编译错误或静态断言，**这是收益不是损失**。

---

## N.3 读写 API 全表（`collector-api.c`）

| API | 语义 | 底层 | 失败表现 |
|---|---|---|---|
| `dev_get_dev_tag_int(dev,var)` | 读 int | `collector_read_one_int_data` | 返回 0 |
| `dev_get_dev_tag_float(dev,var)` | 读 double | `collector_read_one_float_data` | 返回 0.0 |
| `dev_get_dev_tag_float_origin(dev,var)` | 读 **原始值**（未乘系数） | `dev_get_nodeid_float_origin` | 返回 0.0 |
| `dev_get_dev_tag_float_with_result(dev,var,&out)` | 读 double + 返回码 | `collector_read_one_float_data` | 返回 <0 |
| `dev_get_dev_tag_int_with_result(dev,var,&out)` | 读 int + 返回码 | 同上 | 返回 <0 |
| `dev_get_dev_tag_status(dev,var)` | 读 `state_code` | `find_tag_by_name` | 返回 -1 |
| `dev_get_dev_tag_type(dev,var)` | 读 `DATA_TAG_TYPE` | `read_data_form_tag_by_name(TYPE_TAG_NONE)` | — |
| `dev_set_dev_tag_int(dev,var,v)` | 写 int（进 write_cache，由采集线程下发） | `collector_write_one_int_data` | 无返回 |
| `dev_set_dev_tag_long` | 写 long | 同上 | 无返回 |
| `dev_set_dev_tag_float(dev,var,v)` | 写 double | 同上 | 无返回 |
| `dev_set_dev_tag_refresh(dev,var)` | 触发刷新（写任意值） | `collector_write_one_refresh_data` | 无返回 |
| `dev_set_dev_tag_status(dev,var,code)` | 写状态码 | `collector_write_status_one` | 返回 0 |
| `dev_get_nodeid_str/int/long` | 按**完整节点名**读 | 直接查 hash | — |
| `set_sample_period(name, period)` | 改单设备采集周期 | `set_sample_period_by_dev_no` | — |

派生出的一层（业务更常用）：

| API | 语义 |
|---|---|
| `read_data_form_tag_by_name(var, nod, TYPE_TAG_NONE/INT/FLOAT, &tag_val)` | 按名读，返回 `tag_value_t` |
| `collector_read_one_{int,float,str,long,data}_data(nod, &out)` | 按名读标量 |
| `collector_write_one_{int,float,long,refresh}_data(nod, v)` | 按名写标量 |
| `find_tag_by_dev_and_node(var, dev_no, node)` | 内部拼 `dev.node` 后查 |
| `pe_set_power(dev, v)` / `pe_get_power(dev, &v)` | **绕过点位表**直接走设备适配器 |

`tag_value_t`（`tag.h:110-130`）：

```c
struct { int type;              // 0=int 1=double
         union {long to_int; double to_float; char* to_string;} value;        // 当前值
         union {...} value_last;                                             // 上次值
         union {long to_int; double to_float;} value_origin; } tag_value_t;  // 原始值
```

---

## N.4 回调机制（告警/北向订阅的唯一入口）

```c
int register_data_collect_cb_by_name(var, name, cb, context);   // 按名注册
int register_data_collect_cb_by_tag (var, tag,  cb, context);   // 按 tag 注册
```

- 挂在 `tag->tag_value_changed_cb[]`（变化时）或 `tag->tag_value_flushed_cb[]`（每帧刷新后）
- 上限 **`MAX_CB_NUM = 64` 个/点**，超出返回 -1
- 触发点：`proto_forward.c:706-720`（值变化 / 刷新后各遍历一次）
- 实际消费者：`iec104_server.c:585`（变化上报）、`cc_lc_com/automatic.c:654`（自动控制规则）

> EdgeC 对应物是 DataHub 订阅 + 领域事件广播。**注意 64 个/点上限**：现场若一个点被多个北向 + 告警 + 自动控制同时订阅，容易触顶。

---

## N.5 迁移映射表（逐函数 → `iems_access_t`）

| iems_v3 | EdgeC 落点 | 备注 |
|---|---|---|
| `dev_get_dev_tag_int(dev,var)` | `iems_get_i(acc, IEMS_TAG_<dev>_<var>, cabinet_id)` | 编译期常量替代字符串 |
| `dev_get_dev_tag_float(dev,var)` | `iems_get_f(acc, tag_id, cabinet_id)` | |
| `dev_get_dev_tag_float_origin` | `iems_get_origin_f(acc, tag_id, cabinet_id)` | 原始值需并入 DataHub（当前无） |
| `dev_get_dev_tag_float_with_result` | `iems_get_f_checked(...)` 返回 0/负 | 迁移时**必须**用它替代 unchecked 版本 |
| `dev_set_dev_tag_{int,float,long}` | `iems_set_{i,f}(acc, tag_id, cabinet_id, v)` | 写入进 DataHub，由执行层下发 |
| `dev_set_dev_tag_refresh` | `iems_refresh(acc, tag_id, cabinet_id)` | EdgeC 由写事件自然触发，可省 |
| `dev_set_dev_tag_status` | `iems_set_status(...)` → DataHub 质量位 | EdgeC 用 quality code 而非 `state_code` |
| `set_sample_period` | `iems_set_poll_interval(tag_id, ms)` | 已有 `iems_get_tag_poll_interval_ms` 的写侧 |
| `register_data_collect_cb_by_name` | DataHub 订阅（按 slot）+ 领域事件 | 打破 64/点上限 |
| `pe_set_power(dev, v)`（绕过点表） | `iems_dispatch_power(node, kw, &actual)` | EdgeC **已有**，见 `iems_node.h:81` |
| `find_tag_by_name` | 不需要（编译期常量） | — |
| `tag_value_t.value_origin` | DataHub 增加 origin 字段或按 scaler 反算 | **需新增**，否则电量/计量对不上 |

---

## N.6 迁移时最容易踩的四点

1. **`dev_get_dev_tag_*` 失败静默返回 0**。迁移后若用 `iems_get_f` 也静默返回 0，等于把同一个坑搬过去。**新接口应返回状态码**，调用方按需忽略。
2. **`value_origin`（原始值）在 EdgeC 无对等物**。计量与 `coefficient≠1` 的点位依赖它，DataHub 需保留原始值或提供反算。
3. **`state_code` 与 `write_cache` 复用同一 union**（`tag.h:236-240`），是历史设计；EdgeC 用独立 quality 字段后，读取 `state_code` 的地方要逐个改。
4. **`MAX_CB_NUM=64/点`**：现场一个关键点可能被 IEC104 + Modbus 从站 + MQTT + 告警 + 自动控制同时订阅，EdgeC 若沿用"每点回调数组"会重复这个上限。

---

## N.7 验收

- [ ] N.3 表中每个读 API 都有 EdgeC 对等物，且**带返回码版本**存在。
- [ ] `value_origin` 语义在 DataHub 可表达（原始值或 scaler 反算），计量字段逐点比对一致。
- [ ] `pe_set_power` 路径（绕过点表）映射到 `iems_dispatch_power`，功率下发帧数与旧版一致。
- [ ] 订阅机制无"每点 64 个"上限（压测：单点挂 100 个订阅者）。
- [ ] 名字打错的点位在编译期报错（迁移收益验证：故意写错一个 `tag_id`，构建必须失败）。



---


---

## #439 [REF-4] 证据附录 4/4：采集·存储·北向（M/O/P/Q/R/S）

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

## 证据附录 4/4：采集·存储·北向

包含：`APPENDIX-M-NORTH-FULL.md`、`APPENDIX-O-POLL-SCHEDULING.md`、`APPENDIX-P-POINT-LIFECYCLE.md`、`APPENDIX-Q-RELIABILITY.md`、`APPENDIX-R-CHANNEL-DISCOVER.md`、`APPENDIX-S-IOT-OTA-LC.md`

服务于 MIG-02 / MIG-10 / MIG-11 / MIG-12 / MIG-13 / MIG-14。


---

<!-- file: APPENDIX-M-NORTH-FULL.md -->

# 附录 M：北向全景、north_mqtt 多通道、计划表双解析器

> 来源：`src/north_mqtt/north_{mqtt,jsonct}.c`（2066 行）、`src/mqtt_emms2/mqtt_emms2.c:1400-1700, 2251-2330`、`src/ems/jsonct.c:786-859`。

---

## M.1 北向全景：**6 条**，不是 4 条

| # | 通道 | 模块 | 行数 | 协议 | 配置 |
|---|---|---|---|---|---|
| 1 | IEC 104 从站 | `iec104_server/` | ~1200 | 电力标准 | `iec104_config.json` / `north/iec104_north_map.json` |
| 2 | Modbus TCP 从站 | `modbus_tcp_ser.c` | ~1100 | 工业标准 | `tag_addr_map.json` |
| 3 | OPC UA 服务 | `opcua/` | 3307 | OPC UA | 证书 + 4840/4841 |
| 4 | 云平台 EMMS2 | `mqtt_emms2/` | 3929 | 私有信封 | `HXD610.json` + `mqtt_pub_dev_list.json` |
| 5 | 云平台 PSD1000 | `iot/` | 6360+ | REST 风格 | `stactrl_mqtt.json` |
| 6 | **north_mqtt 多通道** | **`north_mqtt/`** | **2066** | MQTT 多通道 + 计划下发 | `north/mqtt_north_cfg.json` |

前 5 条在附录 A/C/E/L 已覆盖；本文补第 6 条。

---

## M.2 north_mqtt：多通道 + 独立计划 + lz4 主题后缀

### M.2.1 多通道

```c
all_plan north_g_all_plan[NORTH_CHANNEL_CONRTOL_CNT][MAX_DAY_YEAR+1];
```

- 每个北向通道**独立保存一整年计划**（`NORTH_CHANNEL_CONRTOL_CNT` 个通道）
- 通道选择由 `north_control` 全局量决定（`north_parse_all_plan(messages, north_control)`，`north_mqtt.c:424`）

### M.2.2 计划来源优先级（源码注释原文）

```c
// mqtt北向可最多存储一年计划，如果北向存在当天策略则执行北向策略，否则到emms2_plan.json里找
```

**优先级：北向通道下发的计划 > `emms2_plan.json`（本地文件）**。迁移必须保留这个覆盖顺序，否则云端改计划不生效。

### M.2.3 lz4 压缩走独立主题

```c
if (channel->lz4) {
    sprintf(topic_lz4, "%s/lz4", pub_topic);      // ← 话题加 /lz4 后缀
    mqtt_session_publish(session, topic_lz4, compressed, len);
} else {
    mqtt_session_publish(session, pub_topic, data, len);
}
```

> 与其他模块不同：north_mqtt 的压缩**不是 4 字节长度头 + 裸 LZ4**，而是"原主题 + `/lz4`" 的另一个主题，订阅端要分别订阅。

---

## M.3 计划表的**两套解析器与两种键名**（迁移最大坑）

| 解析器 | 位置 | 输入 | 键名风格 | 字段 |
|---|---|---|---|---|
| `parse_livolt_all_plan` | `jsonct.c:786-859` | **本地文件** `strategy_plan.json` | **camelCase** | `Date`、`socUp`、`socLow`、`schedule[].startTime/endTime/power` |
| `north_parse_all_plan` | `north_jsonct.c:14-130` | **云端下发** | **PascalCase** | `Date`、`schedule`→`Schedule[]`、`StartTime/EndTime/Power/RePower/SOCUpperLimit/SOCLowerLimit` |

具体差异：

| 内容 | 本地文件（camelCase） | 云端下发（PascalCase） |
|---|---|---|
| 段数组键 | `schedule` | **`Schedule`** |
| 开始/结束 | `startTime` / `endTime` | **`StartTime` / `EndTime`** |
| 功率 | `power` | **`Power`** |
| 回充功率 | 文件无（强制 0） | **`RePower`** |
| SOC 上下限 | 顶层 `socUp`/`socLow` | **每段 `SOCUpperLimit`/`SOCLowerLimit`** |
| 段 SOC 默认 | 强制 -1 | 默认 -1，但可从下发读取 |

> **迁移必须两套都实现**：本地文件解析给本地计划用，云端下发解析给北向覆盖用。用一套键名兼容两种来源会静默丢字段。

### M.3.1 EMMS2 `Schedule` 应答报文（`mqtt_emms2.c:2251-2330`）

```json
{"funcId":"Schedule","lcSN":"<SN>","seq":0,"time":1732356000,"messages":[
  {"Date":"2025-06-01","Schedule":[
     {"StartTime":"08:00","EndTime":"11:30","Power":50,"RePower":0,
      "SOCUpperLimit":95,"SOCLowerLimit":10}
  ]}
]}
```

- 返回**当天起连续 7 天**（`POLIC_DATA_GET_NUM = 7`）
- 段终止条件：`StHour/StMin/EnHour/EnMin` **全为 0** 时停止
- 与云端下发用**同一套 PascalCase 键**（对称设计）

---

## M.4 EMMS2 查询/写入报文格式

### M.4.1 遥测/遥调查询（Get）

```json
{"funcId":"Telemetry","lcSN":"<SN>","seq":1,"time":1732356000}
```
→ 应答 `GetResp`，业务点平铺：`{"funcId":"Telemetry",...,"EMS.SOC":87,"PCS.Power":-45.20}`

`Telemetry` = EMS 全部**只读**点（`EMMS2_TAG_TYPE_R`）；`Telecontrol` = EMS 全部**读写**点（`EMMS2_TAG_TYPE_RW`，`mqtt_emms2.c:1595-1609`）。

### M.4.2 子设备查询（SubTelemetry / SubTelecontrol）

```json
{"funcId":"SubTelemetry","lcSN":"<SN>","seq":2,"time":1732356000,
 "messages":[{"no":"PCS1"},{"no":"BMS1"}]}
```

- `messages[].no` = 设备编号（`mqtt_emms2.c:1616-1642`）
- 上限 `MAX_MQTT_EMMS2_DEV_NUM`
- 应答按设备逐个上报

### M.4.3 写入（Set / SubTelecontrol）

```json
{"funcId":"SubTelecontrol","lcSN":"<SN>","seq":3,"time":1732356000,
 "messages":[{"no":"PCS1","tags":[{"Power":50.0},{"BmsSetConnect":1}]}]}
```

- `tags` 是**单键对象数组**：`{"<点名>": 值}`
- 写点位名拼接成 `"<no>.<点名>"` 后 `set_telecontrol(name, value)`（`:1420-1425`）
- `BmsSetConnect` 是**特例**：不走点位，走 `pe_set_value(no, FUNCTION_SET_CONNECT, v)`（BMS 上下高压）
- 应答 `SetResp`：`{"funcId":"SubTelecontrol",...,"result":0}`

### M.4.4 计划下发（Set / Schedule）

```json
{"funcId":"Schedule","lcSN":"<SN>","seq":4,"time":1732356000,"messages":[
  {"Date":"2025-06-02","Schedule":[{"StartTime":"08:00","EndTime":"11:30","Power":50,
   "RePower":0,"SOCUpperLimit":95,"SOCLowerLimit":10}]}]}
```

处理链（`:1432-1448`）：`parse_all_plan(messages)` → `g_reflush_all_plan = 1` → `save_all_plan_to_file(messages)`。

> ⚠️ **`parse_all_plan` 在仓库中没有定义**（只有 `jsonct.h:450` 的声明，定义的只有 `north_parse_all_plan` 和 `parse_livolt_all_plan`）。这条 Set-Schedule 路径要么在现场版本里有实现、要么从未跑通。迁移前必须确认（见 M.6）。

### M.4.5 多费率（GetMultiRate / SetRate）

应答主题 `emms2/GetResp/{SN}/GetMultiRate`（`:1211-1217`），数据来自 `tmp_tags_matrix` 行集（费率为矩阵表结构，`:1230-1250`）。`SetRate` 走同构写入。

### M.4.6 frpc 隧道（PorxyFrpc，注意拼写）

```json
{"funcId":"PorxyFrpc","lcSN":"<SN>","seq":5,"time":...,"messages":[...]}
```
处理：`frpc_proxy_cmd(var, root, seq)`（`:1516-1524`）。**云端下发隧道配置 → 本地 frpc 生效**，不是静态文件。

---

## M.5 funcId：定义 33 个，实际处理 24 个

未实现（定义了但没有 `strcmp(function_id, ...)` 分支）：

`ACCIDENT_CREATE`、`ACCIDENT_FINISH_UPLOAD`、`ALARM`、`DEVINFO`、`LC_INFO`、`LOG`、`MONITOR`、`OTAUPDATE`、`PROGRESS`、`SUB_DATA`、`UPGRADE`

> 其中 `OTAUPDATE`/`UPGRADE`/`PROGRESS` 未实现说明**云端 OTA 实际走的是 `iot/`（PSD1000）那条通道**，不是 EMMS2。MIG-12 的落点要对准 `iot/ems_upgrade.c`。
> `ALARM` 未实现说明 EMMS2 的告警靠 `AllAlarm`（全量）+ 变化上报，没有单条 `Alarm` 推送分支。

---

## M.6 仓库缺失的模块与符号（迁移前必须确认）

| 引用 | 状态 | 影响 |
|---|---|---|
| `src/accident/accident.h` | **不存在**（`#ifdef EN_ACCIDENT` 保护） | 事故录波子系统未随仓库发布 |
| `src/rate/rate.h` | **不存在**（但 `mqtt_emms2.c` 直接 `#include`） | 多费率模块缺失，EMMS2 的 `SetRate/GetMultiRate` 无法完整实现 |
| `parse_all_plan` | **声明有、定义无** | EMMS2 Set-Schedule 路径符号缺失 |
| `EN_ACCIDENT` | Makefile/wscript 中**未定义** | accident 相关编译分支默认关闭 |

> 结论：**iems_v3 的完整可编译形态包含仓库外的模块**。迁移评估前必须向对方要 `accident/`、`rate/` 两个目录，否则 MIG-11 的费率与事故录波无法闭环。

---

## M.7 迁移落地清单

| 项 | 必须复刻 |
|---|---|
| north_mqtt 多通道 + 每通道一年计划 | ✅ |
| 计划优先级：北向计划 > 本地文件 | ✅ |
| north_mqtt 的 lz4 走 `topic/lz4` 独立主题 | ✅ |
| 计划表**两套解析器**（camelCase 文件 / PascalCase 云端） | ✅ |
| `Schedule` 应答 = 当天起 7 天、段全 0 终止 | ✅ |
| `SubTelemetry.messages[].no` 查询结构 | ✅ |
| 写入 `tags:[{"点名":值}]` 单键对象数组 + `BmsSetConnect` 特例 | ✅ |
| `PorxyFrpc`（拼写保留）云端下发隧道 | ✅ |
| EMMS2 未实现的 11 个 funcId 不要凭空补 | ✅ |

## M.8 验收

- [ ] 本地文件解析与云端解析各跑一遍：camelCase 文件能加载、PascalCase 下发能覆盖，互不串字段。
- [ ] 下发 7 天计划后，`Schedule` 应答返回相同的 7 天（逐字段 diff 为空，含 PascalCase 键名）。
- [ ] 北向计划与本地文件冲突时，**北向优先**（可观测）。
- [ ] `SubTelemetry` 查 3 台设备，应答含 3 组数据且 `no` 正确。
- [ ] 写 `{"Power":50.0}` 后底层点位变为 50；写 `{"BmsSetConnect":1}` 走 `pe_set_value` 而非点位。
- [ ] north_mqtt 开 lz4 时，抓包只见 `/{topic}/lz4`，无裸 LZ4 帧。
- [ ] 向对方索取 `accident/`、`rate/` 与 `parse_all_plan` 实现，并补齐后再验收费率与事故录波。



---

<!-- file: APPENDIX-O-POLL-SCHEDULING.md -->

# 附录 O：采集调度逻辑（行为语义，**不照搬实现**）

> 来源：`src/tag.h:392-404`（chunk 模型）、`src/protocol.h:29-60`（poll_info）、`src/proto_forward.c:2944-3350`、`src/port_transf.c`。
> **本文只抽行为契约**。iems_v3 的 `chunks_interv[]` / `chunks_nonstop[]` 数组、线程 + 信号量、`hash_intptr` 查表等**实现手段一律不迁入**，由 EdgeC `bus_orchestrator` + `io_executor` 重新实现。

---

## O.1 只保留这三条行为契约

| # | 契约 | 为什么必须保留 |
|---|---|---|
| ① | **合并读**：同一设备、同一功能码、地址连续/邻近的多个点位合并成**一次总线事务** | 现场 485 总线 9600bps，逐点读会让 60s 周期抄不完（iems_v3 靠这个把 707 个输入寄存器压到几十帧） |
| ② | **写优先**：待写队列优先于下一轮读 | 控制指令延迟直接决定防逆流/需量响应速度 |
| ③ | **周期块优先于连续块** | 周期块承载业务点位，连续块承载高频监测量；颠倒会让高频块饿死周期块 |

其余（数组、线程、信号量、块上限 512、`last_poll` 时间戳字段）都是实现细节。

---

## O.2 iems_v3 的行为细节（作为规格，不作为实现）

### O.2.1 两级轮询块

```
channel_t
 ├─ chunks_interv[NUM_POLL_CHUNkS_MAX=512]   // 有间隔，优先级高
 │     { last_poll, poll_interv, device_t*, proto 私有 poll_info }
 └─ chunks_nonstop[512]                       // 无间隔，持续轮询
```

调度顺序（源码注释原文）：**"优先查 interv，再查 nonstop"**。

### O.2.2 一次事务覆盖多点（合并读）

```c
typedef struct {
    uint8_t  func_code;    // 功能码 1/2/3/4
    uint8_t  size;         // 读取数据量
    uint16_t reg_addr;     // 起始寄存器
    uint32_t tag_sum;      // 本事务关联的点位数
    tag_t  **p_tag;        // 点位数组（一次读回后按 bit/字节序拆分）
    int      index;
} modbus_poll_info_t;
```

**一个 `poll_info` = 一次总线事务 = N 个点位**。读回后由 `modbus_frame_raw_decode`（`port_transf.c:1032`）按每点的 `data_type` + `data_order` + 位偏移拆值。

### O.2.3 设备级节拍参数（`device_t`）

| 字段 | 语义 |
|---|---|
| `interval` | 设备轮询间隔 |
| `timeout` | 单次事务超时 |
| `write_gap` | **写间隔（千分之一秒）**，默认 -1 禁用；同一设备的连续写之间强制间隔 |
| `base_addr` | 设备基础地址（模板内地址相对偏移） |
| `sample_period` | 采样周期（可被 `set_sample_period` 动态改） |
| `is_meter` | 标记为电表 → 需要**广播抄表**路径 |

### O.2.4 写路径

```
写请求 → list_head wirte_list（链表） + sem_t write_sem（信号量）
采集线程：先看 write_sem，有信号则优先处理写
```

> 这是"写优先"的实现方式。EdgeC 侧用 `io_executor` 的请求优先级队列达成同一行为，不需要信号量 + 链表。

### O.2.5 广播抄表

`is_meter` 标记的电表走广播通道（DL/T 645 广播帧），由独立任务 `net_get_dlt_task`（`port_transf.c:6068`）处理，与点对点抄表并行。

---

## O.3 EdgeC 侧怎么实现（不同实现，同等行为）

| 契约 | EdgeC 落点 | 实现差异 |
|---|---|---|
| 合并读 | `bus_orchestrator` 的请求构造：按 `(device, func_code, 地址邻近度)` 聚合成一次 `io_request` | 不建 chunk 数组；请求在提交时按窗口聚合 |
| 写优先 | `io_executor` 的优先队列（`arbiter` 排序） | 不用信号量 |
| 周期块优先 | `edge_periodic_clock` 分两级 timer（业务周期 / 高频） | 不用双数组 |
| 设备节拍 | 驱动 profile 的 `interval / timeout / write_gap` | `write_gap` 需显式支持（见风险） |
| 广播抄表 | 独立 driver 实例（广播模式） | 与主轮询隔离 |
| 动态改周期 | `iems_set_poll_interval(tag_id, ms)` | 已有读侧，需补写侧 |

---

## O.4 四条迁移风险

1. **`write_gap` 缺失会导致厂商设备拒帧**。现场很多 PCS/BMS 要求两次写之间 ≥100ms；EdgeC 若无此节流，会表现为"偶发写失败"。
2. **合并读的"地址邻近度"阈值没有标准答案**。iems_v3 是模板生成时就算好的（模板里每个 `poll_info` 已定）；EdgeC 若运行时聚合，必须定一个策略（如 gap ≤ 8 个寄存器为一组），否则要么帧太多要么读到无关寄存器。
3. **`base_addr`（模板内地址相对偏移）在 EdgeC 的注入表里没有对应字段**。迁移时要把相对地址在转换阶段就摊平成绝对地址，不能留到运行时算。
4. **512 块上限是 iems_v3 的实现约束，EdgeC 不要继承**。但现场通道数 × 设备数 × 事务数要算清楚容量，别用 512 当默认值。

---

## O.5 验收（验行为，不验实现）

- [ ] 同一设备 707 个输入寄存器（iems_v3 现场样例）在 60s 周期内抄完，**帧数 ≤ 旧版 +10%**。
- [ ] 写命令从入队到出现在总线上的延迟 ≤1 个事务时长（写优先生效）。
- [ ] 连续写同一设备时，帧间隔 ≥ `write_gap`（抓包验证）。
- [ ] 高频块（10ms ADC）满载运行 1 小时，业务周期块的实际周期漂移 ≤5%。
- [ ] 广播抄表与点对点抄表并行，两者帧不交叉、不互相阻塞。
- [ ] 动态改某点位周期后 1 个周期内生效。

---

## O.6 文献边界

- 本文**不要求**实现 `chunks_interv` / `chunks_nonstop` / `modbus_poll_info_t` / `write_sem` / `wirte_list`。
- 本文**要求**的是 O.5 六条可观测行为。
- 若 EdgeC 未来需要与 iems_v3 现场工具链兼容（如导出点表给旧上位机），那是 MIG-11 的映射职责，不是采集调度的事。



---

<!-- file: APPENDIX-P-POINT-LIFECYCLE.md -->

# 附录 P：点位生命周期与历史落库（行为规格，**存储模型不照搬**）

> 来源：`src/proto_forward.c:596-628, 698-718, 899-940, 3668-3730`、`src/opcua/ua-server.c:443-475, 905-990, 1425-1478`。
> 只取行为。iems_v3 的"每点一张 sqlite 表"是**反模式**，见 P.6，禁止照搬。

---

## P.1 生命周期五阶段

```
① 装载注册   模板 JSON → tag_t（name/dev_tag_name/data_type/property/scale/offset/history_type/proto_ptr）
              → 挂到 device_t、channel_t，插 hash_intptr（键 = "dev.tag"）
              → 注册进 UA 地址空间（UA_Server_addVariableNode，节点 id = dev_tag_name）
② 分组轮询   同一 (device, func_code, 地址邻近) 的点合并进一个 poll_info（附录 O 契约①）
③ 读回赋值   总线帧 → modbus_frame_raw_decode → 按 data_type/data_order 拆值
              → read_cache（工程值）、read_cache_origin（原始值）、read_cache_time
④ 变化判定   check_proto_change：与 last_read_cache 严格比较（无死区）
⑤ 分发       先 tag_sync_to_ua_client（EN_LC），再 changed 回调，最后 flushed 回调
              → 同期决定是否落历史（save_history_data）
```

---

## P.2 值的三种形态（迁移必须都能表达）

| 形态 | 字段 | 用途 |
|---|---|---|
| 工程值 | `read_cache` | 业务读取（已乘 `scale` 加 `offset`） |
| 上次工程值 | `last_read_cache` | 变化判定基准 |
| 原始值 | `read_cache_origin` | 计量、系数反算、原始报文核对 |

`tag_value_t`（按名读取的返回体）也带三份：`value`（当前）/ `value_last`（上次）/ `value_origin`（原始）。

> **EdgeC 缺口**：DataHub 只存工程值。`value_origin` 需要额外通道（或按 `scale/offset` 反算，但浮点反算有误差，计量不可接受）。

---

## P.3 变化判定（`check_proto_change`，`:596-628`）

```
if (tag->inited != 1) { tag->inited = 1; return true; }        // 首帧强制算"变化"
int 型: read_cache.to_int   == last_read_cache.to_int   → 无变化
float 型: read_cache.to_float == last_read_cache.to_float → 无变化
string 型: strcmp(...)                                   （注意此处逻辑与直觉相反，见下）
```

要点：
- **严格相等，没有死区/阈值**。1.0 → 1.0000001 也算变化 → 触发 changed 回调、可能触发变化上报与变化历史。
- 首帧 `inited=1` 强制视为变化（保证初始状态一定发一次）。
- `TYPE_TAG_STRING` 分支用 `strcmp(...)` 后直接 `return false` —— **不相等时反而判定"无变化"**，与 int/float 分支相反。这是既有实现的缺陷，迁移不要复刻（见 P.7）。

> 迁移建议：EdgeC 用"变化死区（deadband）+ 类型无关比较"实现同一目的；死区取 0 即为严格相等，与旧版行为兼容。

---

## P.4 回调触发顺序（`reflush_data_up`，`:698-718`）

```
1. tag_sync_to_ua_client(tag)        // EN_LC：同步到从柜
2. if (check_proto_change(tag))      // 仅本帧发生变化时
       for each tag_value_changed_cb[] → cb(context, tag)
3. for each tag_value_flushed_cb[]   → cb(context, tag)   // 无论是否变化
```

- changed 回调**只在变化时**执行；flushed 回调**每帧**执行
- 每点上限 `MAX_CB_NUM = 64`（附录 N）→ 不照搬
- 消费者：IEC104 变化上报（changed）、自动控制规则（changed）、UA 客户端同步（LC）

---

## P.5 历史落库判定（行为）

### P.5.1 history_type 归一化（`proto_forward.c:3668-3706`）

| 原始配置 | 最终生效 | 原因 |
|---|---|---|
| `off` | `off` | 不落历史 |
| `change` | `change` | 变化落库 |
| `period` | `period` | 周期落库 |
| `both` | **`period`** | 统一收敛，避免库膨胀 |
| SWB 设备的任意值 | **`off`** | 开关板不落历史 |
| `DIDO` 设备 | **`change`** | 干接点按变化 |
| `Online` 点 | **`change`** + `no_snapshoot=1` | 在线状态高频，不等周期 |

### P.5.2 写库触发（`ua-server.c:946-990`）

```
switch (history_type):
  OFF     → 不写
  CHANGE  → tag_value_chang(tag) 为真才写
  PERIOD  → break（本 switch 内不写，交给下方 rate limit 统一节流）
  default → 记错误日志

rate limit（CHANGE / PERIOD 都走）:
  last_time   = tag->last_history_save_time
  interval    = get_history_save_sample_rate()   // = proto_sys.json 的 sample_rate（秒）
  若 last_time == 0 或 now - last_time >= interval:
      last_time = now
      → 写入
```

**实际语义**：
- `period`：每 `sample_rate` 秒写一条（**与采集周期同频**，不是独立周期）
- `change`：值变化 **且** 距上次写入 ≥ `sample_rate` 秒才写（变化被节流到采样率）
- 单次批量上限 **20000** 条

### P.5.3 采样率来源

`get_history_save_sample_rate()` = `pcs_ctrl_var.sample_rate`，即 `proto_sys.json` 的 `sample_rate`（默认 60 秒，附录 A.11）。

---

## P.6 存储模型（**反模式，禁止照搬**）

现状（`ua-server.c:443-475`）：

```sql
CREATE TABLE <dev_tag_name 处理后> (     -- 注意：每个点位一张表
    ID INTEDER PRIMARY KEY,              -- 拼写错误的 INTEDER
    datatype INTEGER,
    result VARCHAR(64),                  -- 数值也存字符串
    time INTEGER
);
-- CREATE INDEX ... ON <table> (time);   ← 被注释掉，没有索引
```

| 问题 | 后果 |
|---|---|
| 每点一表（现场 1500 点 → 1500 张表） | 查询需遍历表名；备份/迁移极慢；sqlite 元数据膨胀 |
| `time` 无索引 | 按区间查询全表扫 |
| `INTEDER` 拼写错误 | 该列**实际没有主键约束**（sqlite 宽容接受未知类型） |
| 数值以 `VARCHAR(64)` 存 | 无法做聚合函数，压缩率差 |
| 表名由点名派生（`str_replace_chr`） | 点名含特殊字符时表名冲突/非法 |

> 迁移**必须重设计**为单表多行：
> ```sql
> history(slot_id INTEGER, cabinet_id INTEGER, ts INTEGER, val REAL, quality INTEGER)
> PRIMARY KEY(slot_id, cabinet_id, ts);  INDEX(ts);   -- 按 slot+时间
> ```
> 行为对齐点只有 P.5 的**写入节拍与类型归一化规则**，不是表结构。

---

## P.7 EdgeC 侧映射

| iems_v3 | EdgeC |
|---|---|
| 五阶段生命周期 | `bus_orchestrator` 采集 → DataHub 写 slot → 订阅分发；UA/IEC104 用 DataHub 订阅替代回调数组 |
| 三态值 | DataHub slot 增加 `raw_value`（或独立 raw 区） |
| 严格相等变化判定 | 订阅通知带 deadband 参数，默认 0 = 严格相等 |
| changed / flushed 两类回调 | DataHub 提供"变化事件"与"每帧事件"两种订阅 |
| history_type 归一化 | 在点位定义（`iems_points.def`）里直接写最终值，运行期不做分支 |
| 每点一表 | **单表多行 + 索引**（P.6） |
| 20000 条批量上限 | 沿用（事务批量大小） |

---

## P.8 验收

- [ ] 首帧必发一次变化事件（`inited` 语义）。
- [ ] `period` 点按 `sample_rate` 秒写一条；`change` 点在"有变化且距上次 ≥ sample_rate"时写。
- [ ] SWB 设备不落历史；`DIDO` 按变化；`Online` 不落快照。
- [ ] `both`/`period` 最终行为一致（都按 period）。
- [ ] 单表多行模型下，1000 万行按时段查询 P95 ≤200ms（对比旧版无索引全扫）。
- [ ] 1500 点开通历史后，库文件增长速率与旧版同量级（±20%），但表数量从 1500 降到 1。
- [ ] `string` 类型点位的"变化判定"行为与旧版**不同**（旧版反了）—— 迁移后按正确语义，并在 PR 里注明差异。

---

## P.9 明确不迁移的东西

- `MAX_CB_NUM=64` 每点回调上限
- `hash_intptr` 按名字查表（含 `strlen`+`strcmp` 热路径）
- 每点一张表的 storage 设计、`INTEDER` 拼写、`VARCHAR(64)` 存数值
- `TYPE_TAG_STRING` 反向的 `strcmp` 判定缺陷
- `ua-server.c` 中 `#if 0` / 大段注释掉的 `UA_DataSource` 方案



---

<!-- file: APPENDIX-Q-RELIABILITY.md -->

# 附录 Q：采集可靠性（超时 / 重试 / 离线 / 重连）

> 来源：`src/port_transf.c:46, 2247-2600, 1557-1560`、`src/proto_forward.c:829-886`、`src/common.c:1364-1383`。
> 这是采集链最后一个环节。**只取阈值与行为，不取实现**（线程内 `goto exit` 重启、`err_counter` 全局计数都不迁）。

---

## Q.1 五个阈值（迁移必须一致的数值）

| 常量 | 值 | 位置 | 语义 |
|---|---|---|---|
| `COMMUNIT_RETRY_MAX` | **5** | `port_transf.c:46` | 连续错误超过 5 次 → 退出通道循环（由上层重启线程） |
| `DEV_OFFLINE_COUNT` | 10 | `proto_forward.h:8` | 原设计"超时 × 10 次判离线"的倍数（**已被下面的 2 分钟硬阈值取代**） |
| 离线判定窗口 | **2 分钟** | `proto_forward.c:852` | `now - last_refresh_time > 120000ms` 或从未刷新 → 离线 |
| `SERIAL_TIMEOUT_MS` | **120000**（2 分钟） | `port_transf.c:2261` | 长时间无成功读 → 重开串口 |
| `MAX_SERIAL_REOPEN` | **10** | `port_transf.c:2263` | 重开串口次数上限 |
| 设备级 `timeout` | 模板配置 | `dev->timeout` | 单次事务响应超时，`modbus_set_response_timeout` |

> `DEV_OFFLINE_COUNT` 是遗留常量（源码注释明确说明改成了固定 2 分钟）。迁移时**不要**再按"超时×10"算，直接用 2 分钟窗口。

---

## Q.2 一次读事务的判定链

```
channel_lock(channel)
frame_wgap_delay(lastread, dev->write_gap)      // 帧间隔（附录 O 契约）
setmodebustimeout(ctx, dev->timeout)            // 每设备设置响应超时
rx_len = modbus_proto_read(...)
lastread = now; channel_unlock(channel)

if (rx_len > 0) {
    last_success_read_time = now
    refresh_online_state(dev)                   // 置在线 + 刷新时间戳
    modbus_update_tags(...)                     // 拆值写 read_cache（附录 P）
    err_counter = 0
} else {
    check_online_state(dev)                     // 可能判离线（2 分钟窗口）
    if (errno 是"非超时的 IO 错误")  goto modbus_channel_exit;   // 立即重启通道
    err_counter++
}
if (err_counter > 5) goto modbus_channel_exit;  // 连续错误过多，重启通道
```

关键分流：

| 错误类型 | 处理 |
|---|---|
| **非超时的 IO 错误**（`errno < MODBUS_ENOBASE && errno != ETIMEDOUT`） | **立刻**退出通道循环重建（串口/网卡被拔等） |
| 超时（`ETIMEDOUT`） | 累计 `err_counter`，超 5 次才重建 |
| 协议异常（`errno >= MODBUS_ENOBASE`，如非法地址/非法功能码） | 同样累计计数 |

---

## Q.3 在线状态机（三个入口）

| 入口 | 触发 | 结果 |
|---|---|---|
| `refresh_online_state(dev)` | 任一事务读到数据 | `last_refresh_time = now`，置 **ONLINE** |
| `check_online_state(dev)` | 事务失败后 | `now - last_refresh_time > 120s` 或 `last_refresh_time == 0` → **OFFLINE**，否则保持 |
| `set_dev_offline(dev)` | 显式调用（如探测失败） | 置 **OFFLINE** |

语义要点：
- **离线是"一直没读到"推出来的，不是"读失败次数"推出来的**（旧注释 `dev_ptr->timeout + min_scan_rate * DEV_OFFLINE_COUNT` 已废弃）。
- 在线状态本身是个点位：`dev->tags.sys_info_tags[DEV_ONLIEN_TAG_INDEX]`（`int`，0 离线 1 在线），走正常的 `read_cache`，因而**能被告警规则订阅**（`Online <= 0` → 离线告警，附录 K.2）。
- 从离线恢复不需要"连续 N 次成功"，**一次成功读即恢复**。

---

## Q.4 通道自愈（串口重开）

```
每轮循环开头：
  if (now - last_success_read_time > 120s) {
      if (serial_reopen_count < 10) {
          关闭串口 → 重新打开 → serial_reopen_count++
      } else {
          // 不再重开，仅告警
      }
  }
  读到数据成功 → last_success_read_time 重置（reopen_count 不清零，需重启进程才归零）
```

> 注意：`serial_reopen_count` **成功后不清零**，是既有缺陷（长时间运行后会把 10 次额度耗尽）。迁移时改成"成功后清零 + 指数退避"。

---

## Q.5 通道暂停 / 透传互斥（与 IEMS-01 相关）

| 机制 | 位置 | 语义 |
|---|---|---|
| `channel_should_pause_by_port(port_num)` | `:2526` | 该端口被外部占用（透传/调试）→ 本轮跳过轮询 |
| `channel_poll_paused(channel)` | `:2532` | 通道级暂停 → `usleep(20ms)` 后跳过 |
| `passthrough_req` / `passthrough_active` | `channel_t`（`tag.h:455-456`） | 透传请求/激活标志 |
| `channel_lock/unlock` | 每次事务 | 保证同一时刻只有一帧在总线上 |

> 这正是 EdgeC `IEMS-01 passthrough_manager` 需要互锁的东西：**通道必须以"帧"为粒度让出，而不是以"设备"或"整轮"为粒度**。

---

## Q.6 DLT645 与 CAN 的差异

| 协议 | 重试常量 | 特殊行为 |
|---|---|---|
| MODBUS | `COMMUNIT_RETRY_MAX = 5` | 见 Q.2 |
| DLT645 | `COMMUNIT_RETRY_MAX * 2 = 10`（`:3000`） | 广播抄表另起任务；DLT 不判断返回值，靠广播通道判断在线（`port_transf.c:6062`） |
| CAN | 独立 `proto_can_poll` | 非停止块 `chunks_nonstop` 为主 |

---

## Q.7 EdgeC 侧映射

| iems_v3 | EdgeC |
|---|---|
| `goto modbus_channel_exit` 重启整个通道线程 | `bus_orchestrator` 里把该 channel 置为 `RECOVERING`，关闭并重开 `io_handle_t`，其余通道不受影响 |
| `err_counter` 计数 + 5 次阈值 | 同上，计数挂在 channel 状态机里（非全局） |
| `refresh_online_state` / `check_online_state` | 在线状态作为**独立 quality 位**写 DataHub（不是普通点位），订阅者可读 |
| 2 分钟离线窗口 | 保持 2 分钟，可配 |
| `frame_wgap_delay` 忙等 `nanosleep` | 用 uv timer / 时间轮，不阻塞事件循环 |
| `channel_should_pause_by_port` | 与 IEMS-01 的独占总线 hold 统一为一个 `bus_hold` 状态 |

---

## Q.8 验收

- [ ] 设备超时 5 次后通道进入 RECOVERING 并重开句柄；其余通道采集不受影响（旧版是整线程退出重启）。
- [ ] 非超时 IO 错误（拔串口）1 次即触发重开。
- [ ] 离线判定：最后一次成功读后 120s 置离线；一次成功读即刻恢复在线。
- [ ] 在线状态作为 quality 位可被告警规则订阅（`Online <= 0` 产生离线告警）。
- [ ] `write_gap` 帧间隔在重试路径上同样生效（抓包）。
- [ ] 透传/调试占用总线时，轮询以**帧**为粒度让出，退出后下一帧立刻恢复。
- [ ] 串口重开次数在成功后**清零**（修正旧版缺陷），并带退避（1s/2s/4s…上限 30s）。

---

## Q.9 明确不迁移

- 线程内 `goto xxx_channel_exit` 后由上层 `while(1)` 重建整个通道（一错全通道哑）
- `last_success_read_time` / `serial_reopen_count` 只在函数栈上的设计（进程重启才归零）
- `frame_wgap_delay` 的 `nanosleep` 忙等
- `DEV_OFFLINE_COUNT=10` 这个已废弃的倍数常量
- `err_counter` 用同一个变量同时承担"协议异常"与"IO 异常"计数



---

<!-- file: APPENDIX-R-CHANNEL-DISCOVER.md -->

# 附录 R：平台层（通道互锁、透传、发现、参数上下行、硬件监控）

> 补齐 [覆盖核查表](https://github.com/cautonwong/EdgeC/issues/435) §3 的 5 个真实缺口。来源：`ems/channel_manage.c`(~800)、`ems/channel_manage_ubus_service.c`(~560)、`transparent.c`(574)、`ems/discover.c`(505)、`ems/data_up.c` + `data_command.c`(~2,200)、`mac_mul/`(666)、`hardware_monitor.c`(742)。

---

## R.1 通道管理状态机（RS485 ×8）

```c
typedef struct {
    bool in_use;
    channel_status_t status;      // IDLE=0 / BUSY=1 / ERROR=2
    bool pause_requested, resume_requested, protocol_paused;
    int  fd;                      // 当前打开的 fd
    char owner[..];               // 占用者（进程名）
    char device_path[..];         // /dev/ttySx
    pthread_cond_t pause_cond;    // 暂停/恢复握手
    pthread_mutex_t lock;
} g_channels[PORT_RS485_NUM_MAX];   // 8
```

### R.1.1 两段式暂停握手（**关键**）

```
外部（ubus/调试） : channel_request_pause(port)  → pause_requested = true
协议线程          : channel_should_pause_by_port(port) → 察觉后停下
协议线程          : channel_notify_paused(port)  → protocol_paused = true
外部              : channel_wait_for_paused(port, timeout) → 等握手完成
…  占用总线  …
外部              : channel_request_resume(port) → resume_requested = true
协议线程          : channel_should_resume_by_port(port) → 恢复轮询
协议线程          : channel_notify_resumed(port) → protocol_paused = false
```

**要点：暂停不是"外部一喊就停"，而是"请求 → 协议线程在当前帧结束后确认"**。这保证了不会在帧中间被抢走总线。

### R.1.2 占用检测

`find_process_using_device(device_path, ...)` 通过 `/proc` 查出哪个进程占着该 tty，写入 `owner`。用于"重启后残留占用"与"外部程序抢口"的判定。

### R.1.3 ubus 对外接口（4 个方法）

| 方法 | 作用 |
|---|---|
| `channel_open` | 打开端口（`channel_open_ex(port, sync_mode)`） |
| `channel_close` | 关闭端口（`channel_stop(port)`） |
| `channel_get_status` | 单端口状态（`status` / `owner` / `device_path`） |
| `channel_get_all_status` | 全部端口状态数组 |

> 这是 iems_v3 给**外部调试工具/上位机**开的门：外部通过 ubus 请求占用某个 485 口，协议线程让出。

---

## R.2 透传命令通道（`transparent.c`）

不是原始字节透传，而是**"按点位的文本读写"**：

```c
int transparent_command_write(device_t *dev, tag_t *tag, const char *text);
int transparent_command_read (device_t *dev, tag_t *tag, char *buf, size_t len);
```

| 行为 | 规则 |
|---|---|
| 写入 | 按 `tag->data_type` 解析文本：FLOAT 用 `strtod`、INT 用 `strtol`；尾部只允许空白；非法即 `-EINVAL` |
| 写入执行 | `modbus_transparent_write_sync(tag, &in)` —— **同步写**（等应答），与常规 `write_cache` 异步路径不同 |
| 读取 | 读点位后格式化成文本返回（云端命令层用） |
| 校验 | `transparent_validate` 检查 tag 是否真的是 Modbus 点、取到 `modbus_read_reg_info_t` 与 `channel_t` |
| 限流 | `transparent_read_throttle_get/set` —— 按 tag 记录上次读时间，避免云端狂读打爆总线 |

> **与 IEMS-01 的关系**：EdgeC 的 `passthrough_manager` 计划做的"原始字节 TCP↔串口"是**更底层**的能力；iems_v3 的 `transparent_command_*` 是"文本层的点位读写"。两者都要：底层给厂家工具用，文本层给云端命令用。

---

## R.3 多柜互相发现（`discover.c`，广播帧）

不是 TCP 连接建立，而是**周期广播 + 收包解析**：

| 函数 | 作用 |
|---|---|
| `package_and_send_discover(raw)` | 组播/广播发现帧 |
| `send_message_init(init_message)` | 初始广播：`sn` / `capacity` / `power` / `K3` |
| `write_self_pcs_val_and_k3(pcs_val, k3, ID)` | 把本柜的 PCS 输出与 K3 权重广播出去 |
| `write_self_pcs_status(status)` | 广播本柜状态 |
| `write_fire_and_send_now(fireState)` | **急停/消防信号立即广播**（不队列） |
| `detail_discover_data(data, len)` | 收到别柜广播 → 解析 |
| `get_total_pcs_val()` | 其它柜 PCS 输出总和（**不含自己**） |
| `get_extern_agv_pcs_val(&pcs, &k3)` | 其它柜 PCS 合计 + K3 合计（多柜分摊公式的输入） |
| `register_fire_cb(cb)` | 注册消防回调 |

> 这解释了附录 F.3 的 `k_val = K3 / (ex_total_k3 + K3)` 数据从哪来：**来自广播**，不是配置。
> 迁移含义：EdgeC 多柜协同要么保留广播发现（UDP/组播），要么改用 DDS/中心化，但**急停信号必须是"立即广播"语义**，不能排队。

---

## R.4 云侧参数上下行（`data_up.c` / `data_command.c`）

### R.4.1 上行：`add_param_item(array, pointid, offset, value)`

三元组结构，样例（`data_up.c:945-960`）：

```c
add_param_item(value_array, "1", "20721", "100");   // 容量限值
add_param_item(value_array, "1", "20730", "1");     // 防逆流使能
add_param_item(value_array, "1", "20731", "5");     // 防逆流限制
```

- `pointid`：组号（几乎恒为 `"1"`）
- `offset`：**参数号**（云侧协议的点号，与点位名是两个体系，见 A.13）
- `value`：一律字符串

上行函数族：`essDataup_iemsBasicData` / `essDataup_data_complement` / `essDataup_iemsStrategyData` / `essDataup_fullParseItem`。

### R.4.2 下行：参数号 → 点位

`data_command.c:463-469` 是 `20731`（防逆流限制）的分支样板；`essDataup_fullParseItem(value_list, data_point, reg, value)` 负责批量解析。

> **迁移关键**：参数号 ↔ 点位名是一张**人工维护的双向表**（`data_up.c` 写死 200+ 条 `add_param_item`，`data_command.c` 写死对应的 `case`）。这张表**不从任何配置文件生成**，必须整表导出后再迁移（附录 A.13 只列了 2 条样例）。

### R.4.3 云侧写保护

`en_mqtt_emms2_write` 开关（`emsctrlProc.c:298`）：只有远程模式才允许云端策略覆盖本地策略。迁移要保留这个门禁。

---

## R.5 `mac_mul`：裸 socket 收包

| 文件 | 作用 |
|---|---|
| `raw_sock.c` | `RAW_SOCK*` 抽象：`protocol_Init_with_group(net_node, "def", channel_name)` —— 按通道名建端口 |
| `mac_protocol.c` | MAC 层协议组包/解包（电表广播抄表的链路层） |
| `api.c` | 对外 API |

`port_transf.c:2265` 就在用：`RAW_SOCK *raw = protocol_Init_with_group(get_pcs_ctrl_var()->net_node, "def", channel->channel);`

> 这是**所有通道的 I/O 底座**。EdgeC 对应 `io_handle_t` + `io_executor`，不需要迁移这套 raw socket 抽象，但"按通道名映射到物理端口"的规则要保留（现场板型不同，tty 名不同）。

---

## R.6 `hardware_monitor.c`：硬件健康

| 采样源 | 指标 | 触发点位 |
|---|---|---|
| `/proc/stat` | CPU 使用率 | `EMS_CPU_HIGH`（20023） |
| `/proc/meminfo` | 内存 | `EMS_MEM_HIGH`（20024） |
| `/proc/mounts` | 磁盘使用率（EMMC / SSD 分别判定） | `EMMC_DISK_HIGH`（20025/0）、`SSD_DISK_HIGH`（20025/1） |
| 温度传感器 | 各点温度 | 温度阈值点位 |

- 两级阈值：`DISK_USAGE_ALARM_THRESHOLD`（告警）/ `DISK_USAGE_ALARM_URGENCY`（紧急），且**持续时长**才升级（`duration > DISK_USAGE_ALARM`）
- 线程：`update_ems_hardware_status_task`（`hardware_monitor.c:112`），由 `init_update_ems_hardware_status_task()` 启动（`ems_loop:197`）

> 这批点位正好对应附录 K.2 里 `20023/20024/20025` 三条规则——**而这三条在文案库里缺失**（附录 K.13），所以现场 CPU/内存/磁盘告警会显示空文案。

---

## R.7 EdgeC 映射

| iems_v3 | EdgeC |
|---|---|
| `g_channels[8]` 全局数组 | `bus_registry`（按 bus_id），状态 IDLE/BUSY/ERROR + `bus_hold` 状态 |
| 两段式 pause 握手 | `bus_orchestrator` 的 hold/release + 回调确认；与 IEMS-01 的 `exclusive bus hold` 统一 |
| ubus 4 个方法 | `edge_api` REST/Unix socket 对等接口（`channel_open/close/status`） |
| `transparent_command_write/read` | 云端命令层的"点位文本读写"能力（与 passthrough 原始字节能力**并存**） |
| `discover.c` 广播发现 | 多柜发现：保留广播（急停必须立即广播）或换 DDS，但**急停不可排队** |
| `data_up/data_command` 参数号表 | 参数表（200+ 条）导出后做成配置或静态表；`en_mqtt_emms2_write` 门禁保留 |
| `raw_sock` 抽象 | `io_handle_t`；保留"通道名 → 物理端口"映射规则 |
| `hardware_monitor` | 诊断项（MIG-14），并入 CPU/内存/温度/磁盘 + 两级阈值 + 持续时长升级 |

---

## R.8 验收

- [ ] 暂停握手：外部请求占用端口后，协议线程**在当前帧结束后**才让出（抓包无截断帧）；恢复后下一帧立刻继续。
- [ ] `channel_open` 时若端口被其它进程占用，返回明确的占用者（`owner` 字段有值）。
- [ ] 透传文本写：非法文本（`"abc"` 写 float 点）返回参数错误，不产生总线帧。
- [ ] 透传限流：1 秒内对同一点连续读 100 次，实际总线帧 ≤ 配置上限。
- [ ] 多柜广播：3 柜场景下 `get_extern_agv_pcs_val` 返回的 K3 合计 = 另两柜之和；急停广播延迟 ≤1 个广播周期。
- [ ] 参数表：200+ 条 `参数号 ↔ 点位` 双向表迁移后，任选 10 条上下行验证一致。
- [ ] `en_mqtt_emms2_write=0` 时云端策略被拒绝并记日志。
- [ ] 硬件监控：CPU/内存/磁盘超阈值后按"持续时长"升级告警，点位 `20023/20024/20025` 置位。

---

## R.9 明确不迁移

- `g_channels[8]` 定长全局数组（端口数应可配）
- `find_process_using_device` 用 `/proc` 扫进程判定占用（EdgeC 用 fd 独占即可）
- ubus 作为对外接口（EdgeC 用 `edge_api`）
- `transparent_read_throttle_*` 用 tag 上的字段存限流时间（应在访问层统一限流）
- `data_up.c` 里 200+ 条 `add_param_item` 硬编码（导出成表）



---

<!-- file: APPENDIX-S-IOT-OTA-LC.md -->

# 附录 S：iot 线程模型、断网补传、HTTP/OTA 分包、LC UA 客户端、协议小件

> 补齐 [覆盖核查表](https://github.com/cautonwong/EdgeC/issues/435) §3 的剩余 7 项。来源：`iot/*.c`、`opcua/ua_client.c`、`ota_upgrade/modbus_grade.c`、`ups.c`、`ydt1363.c`、`custom.c`、`proto_can_adp.c`。

---

## S.1 iot 侧线程模型（`iot/dataProcessThread.c`，2132 行）

`create_dataProcess_function_thread()` 起 **6 个线程**（全部 `PTHREAD_CREATE_DETACHED`，栈 1 MB）：

| 线程 | 职责 | 周期 |
|---|---|---|
| `dataProcess_Thread` | 主数据处理（组包、上报策略） | — |
| `dataCollection_Thread` | 南向数据采集（PSD1000 1V10 定时读） | — |
| `databaseWrite_Thread` | 断网期间把待发数据写分片库 | — |
| `dataRetransmission_Thread` | **断网补传** | 空库 30s / 发送后 100ms |
| `dataviriems_data_Thread` | 虚拟 EMS 周期上报 | 60s |
| `dataurl_data_Thread` | 按 URL 上报 | — |

> 迁移含义：这是 PSD1000 通道内部的 6 线程编排，EdgeC 用一个驱动 + 若干定时任务替代。**线程栈 1MB、detached、无 join** 是不可继承的实现细节（进程退出时可能丢在途数据）。

---

## S.2 断网补传（**行为契约**）

### S.2.1 存储：**20 个分片库**

```c
const int NUM_SHARDS = 20;
static uint32_t current_shard_index = 0;   // 写
static uint32_t read_shard_index    = 0;   // 读
路径: /data/database/mqttshard%d.db        // i = 0..19
```

- 写满一片切下一片（环形），读落后于写
- 每片一张表，记录序列化成 blob（`serialize_data`/`deserialize_data`）
- 读取即删除：`read_and_delete_data(&data)`（读一条删一条）

### S.2.2 补传循环

```
for (;;) {
    sleep(20);
    for (;;) {
        if (is_all_shards_empty()) { sleep(30); continue; }
        if (tunnState == DEVICE_STATE_TUNNEL_OK) {
            lock(report_realtime_mutex);
            if (read_and_delete_data(&data)) {
                if (data.type == VIR_DATA)  → 发 VIRIEMS_HISTORY_COMPRESSDATA
                else                        → 发 HISTORY_COMPRESSDATA（重建 property_table 后发）
                destroy_data(&data);
            }
            unlock;
            usleep(100000);        // 每条之间 100ms
        } else {
            sleep(10);             // 隧道未通则不补传
        }
    }
}
```

契约要点：
1. **补传走"历史压缩"主题**（`compressHisData`），不是实时主题 → 云端按历史数据处理
2. **发送成功才删除**（`read_and_delete_data` 内部先读后删）
3. **通道状态门禁**：`tunnState != TUNNEL_OK` 时不补传（不是丢弃，留在库里）
4. 每条间隔 **100ms**，空库轮询 **30s**

### S.2.3 `serialize_data` / `deserialize_data`

把 `data_t`（含 `list_send_data_t` 或虚拟点数组）序列化成 blob 存库，读时反序列化。**这是 EdgeC 侧的落点难点**：需要定义稳定的持久化格式（不能直接 memcpy 结构体，含指针）。

---

## S.3 分包队列与链表（`iot/packageSeqQueue.c` + `listlIb.c`）

| API | 作用 |
|---|---|
| `InitPackageQueue(name, size, packageLen)` | 建队列（按名字索引，全局数组） |
| `EnPackageQueue(name, src, len)` / `DePackageQueue(...)` | 入队 / 出队 |
| `GetHeadPackageQueue` | 只看队头不删 |
| `ClearPackageQueue` / `GetCountPackageQueue` | 清空 / 计数 |

`listlIb.c` 提供 `adddata` / `getdata` / `modifydata` / `freekey` / `accessdata` / `get_list_max_count`——一个**按整数 key 索引的双向链表**，配合分包重组。

> 用途：PSD1000 的**多包上报**（200 点/包，附录 C.2）需要按 seq 重组/发送；断网补传也要按序。迁移对应 EdgeC 的"发送队列 + 序号窗口"，需保留"按 key 索引、可修改在途包"的能力（云端会回执修改）。

---

## S.4 HTTP 上传下载（`iot/http.c`，446 行）

| 函数 | 作用 |
|---|---|
| `http_download_and_verify_file(firmware, file_name)` | 下载固件 → 校验 |
| `calculate_file_md5` / `verify_file_md5` / `file_md5_encrypt` | MD5 计算与校验 |
| `check_disk_space(path, threshold_mb)` | 下载前磁盘空间检查 |
| `read_fileData_to_string` / `read_callback` | 文件/响应体读取 |
| `response_body`（全局） | 上传成功后云端返回的文件下载路径 |

契约：
- **下载 → 校验 MD5 → 才允许升级**（与 MIG-12 一致）
- 上传（日志/事故文件）后云端回一个 URL，本地用它做后续引用
- `check_disk_space` 在下载前跑，不足则拒绝（避免写满 `/data`）

---

## S.5 配置/固件下发线程（`iot/upgrade.c`，342 行）

| 线程/函数 | 作用 |
|---|---|
| `upgrade_Thread` | 升级执行 |
| `upgrade_configfile_Thread` / `check_configfile` | **配置文件下发**（云端推配置 → 落地 → 重载） |
| `create_upgrade_begin_function_thread` / `create_upgrade_function_thread` | 线程创建 |
| `psd1000_full_parsing_config(node)`（外部） | 配置全量解析 |

> 这与 MIG-08 的计划表下发是**两条不同的配置通道**：计划表走 `newStTou/newStDemand`（LZ4），配置文件走 `Config`/`Template`（整包配置）。

---

## S.6 OTA 分包（`ota_upgrade/modbus_grade.c`，2548 行）

### S.6.1 结构

| 组件 | 作用 |
|---|---|
| `file_trans_step_e` + `upgrade_step_name()` | 升级状态机（步骤枚举，含可读名） |
| `crc32_init/finish/update` | 逐包 CRC32 |
| `_split_hook(file_path, head_len, buff, buf_size, img_info)` | **分包钩子**：按头部长度切分镜像 |
| `img_info_t` + `set_upgrade_info` | 镜像元信息 |
| `rd_file_data` / `wt_file_data` / `got_file_size` | 按偏移读写（断点续传基础） |
| `_fined_img_flag(buff, ptr, read_len, &head_len)` | 在字节流里找镜像头 |
| `_fmt_str_process` / `_fmt_str_hex_process` / `_fmt_u8_process` / `_fmt_array_process` / `_fmt_int_process` | 模板占位符格式化（把变量填进帧模板） |
| `check_dir_and_make` | 升级目录准备 |

### S.6.2 行为契约

1. **分包粒度由镜像头决定**：`_fined_img_flag` 找出头部长度，`_split_hook` 按此切分
2. **逐包 CRC32**，末包校验整包
3. **断点续传靠文件偏移**（`rd_file_data(path, ptr, ...)`），不是靠"已发送包数"
4. 帧模板用 `_fmt_*_process` 填充 → 与附录 A.8 的 `rate_fig.json` 槽位机制同源

> 迁移提示：2548 行里大部分是**逐厂商的帧格式与延时**，EdgeC 侧应做成"分包器 + 模板填充器"两个可配组件，不要逐厂商复制代码。

---

## S.7 LC 从柜 UA 客户端（`opcua/ua_client.c`）

| API | 作用 |
|---|---|
| `ua_client_call_read_cfg(client, par)` / `ua_client_call_read_cfg_by_hd` | **调用从柜 UA 方法读配置**（方法调用，不是读变量） |
| `ua_client_call_write_cfg(client, name, content, len)` / `_by_hd` | 写配置 |
| `ua_client_read_node_value_int/float(client, node_id)` | 按 node_id 读标量 |
| `ua_client_delete(client)` | 释放 |

契约：
- 主从之间**配置同步走 UA 方法调用**（`read_cfg`/`write_cfg`），不是文件拷贝
- 从柜参数/模板下发都通过这一层（MIG-10 的 `copy_remote_template_to_local` 底层就是它）
- 读值是**同步阻塞**调用

> EdgeC 侧：`iems_lc_master` 要提供等价的"远程方法调用"能力；若改用 DDS/REST，需要保证同样的语义（同步读配置、写后生效）。

---

## S.8 协议小件（4 类，790 行）

| 文件 | 行数 | 作用 | 迁移落点 |
|---|---|---|---|
| `ups.c` | 257 | UPS 协议（串口句柄 + 收发） | `modules/edge_io` 新增 driver（MIG-01 协议清单） |
| `ydt1363.c` | 221 | YDT 1363 通信协议（`ydt1363_code_tab` 码表） | 同上；码表是**业务资产**（开关量/告警码定义） |
| `custom.c` | 221 | 通用串口/TCP 句柄（**脚本协议 `PROTOCOL_TYPE_SCRIPT` 的 I/O 底座**） | `io_handle_t`；脚本执行本身在 EdgeC 用 QuickJS/WASM |
| `proto_can_adp.c` | 91 | **厂商私有 CAN 报文适配**（如 `olipower_0x80003221`），按报文 ID 分派 | driver injection；每厂商一个 `proto_can_adp` 条目 |

`proto_can_adp.c` 的模式值得注意：

```c
static int olipower_0x80003221(proto_can_poll *p);   // 按 CAN 报文 ID 一个处理函数
const proto_can_adp *find_proto_can_adp(const char *name);
int (*find_proto_can_adp_handle(const proto_can_adp *adp, uint32_t id))(proto_can_poll *);
```

→ 这是"协议 ID 分派表"，迁移时正好对应 EdgeC 的 `driver_contract_injection_t.lookup_by_key`（key = CAN ID）。

---

## S.9 MIG 影响

| Issue | 补充 |
|---|---|
| MIG-01 | 协议清单补 **UPS / YDT1363 / CUSTOM(脚本) / CAN 厂商适配** 四类；`proto_can_adp` 的 ID 分派 = injection 的 `lookup_by_key` |
| MIG-02 | `iot` 的 6 线程模型不继承；`custom.c` 的串口/TCP 句柄由 `io_handle_t` 承担 |
| MIG-10 | LC 配置同步是 **UA 方法调用**（`read_cfg`/`write_cfg`），不是文件拷贝 |
| MIG-11 | 断网补传：20 分片库、序列化 blob、补传走**历史压缩主题**、隧道 OK 才补传、每条 100ms |
| MIG-12 | OTA 分包：镜像头定分包粒度、逐包 CRC32、断点靠**文件偏移**、模板填充器与 `rate_fig.json` 同源 |
| MIG-14 | `hardware_monitor`（附录 R.6）+ 日志上传（`http.c`） |

---

## S.10 验收

- [ ] 断网 30 分钟后恢复：补传条数 = 断网期间产生的条数，且全部走 `compressHisData`。
- [ ] 补传过程中再次断网：未发出的数据仍在库里，不丢不重。
- [ ] 分片库写满第 20 片后回到第 0 片（环形），读取不落在写指针之后。
- [ ] 升级：篡改任一包 → CRC 失败 → 中止且设备保持原固件。
- [ ] 升级断点：中途断电重启，从**文件偏移**继续而非从头。
- [ ] LC 写配置后从柜 1 个周期内生效（UA 方法调用返回成功）。
- [ ] CAN 厂商适配：同一报文 ID 在两家厂商设备上解析出不同点位（injection 分派正确）。

## S.11 明确不迁移

- 6 个 detached 线程 + 1MB 栈 + 全局 `property_table` 复用
- 20 个 sqlite 分片库 + `memcpy` 式 blob 序列化（改成单库 + 显式格式）
- `listlIb.c` 的整数 key 链表
- `dataurl_data_Thread`（按 URL 上报，未见调用者，疑似遗留）
- `modbus_grade.c` 里逐厂商硬编码延时



---


---

## #440 [ADR-001] 点位模型归属与迁移策略（架构决策）

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

# ADR-001：点位模型的归属与迁移策略（v3，按实际代码纠正）

> 状态：**建议采纳**（待评审）
> **版本纠正**：
> - v1 误以 `cmd/iems/omnis_manifest.json` 为现状 —— **该文件已废弃**
> - v2 误提出三个 Python 生成器 —— **项目里没有生成器，约定是纯 C 手写表 + 组合根注入**
> - v3 按 `cmd/iems/iems_driver_adapter.c`（436 行）+ `cmd/iems/main.c:400-455` 的实际写法重写

---

## 1. EdgeC 现行点位模式（现状就是模板）

全部集中在产品 ACL：`cmd/iems/iems_driver_adapter.c`

```c
// ① 点位元数据（手写静态表，14 条）
static const edge_tag_meta_t s_iems_tag_metadata[] = {
    { .id = 4001, .name = "BATTERY_SOC", .type = "FLOAT", .unit = "%",
      .category = "BATTERY", .min = 0, .max = 100,
      .persist = true, .upload = true, .poll_interval_ms = 1000 },
    ...
};

// ② 槽位表（手写，tag_id → dense offset + 轮询周期）
static const iems_tag_slot_map_t s_iems_tag_slots[] = {
    {IEMS_TAG_BATTERY_SOC, 7, 1000},
    ...
};

// ③ 协议映射表（每协议一张，手写）
static const modbus_map_t s_modbus_points[] = {
    {.key=261, .tag_id=IEMS_TAG_BATTERY_SOC, .dense_idx=7, .scaler=1.0f, .length=1, .access=0x01},
    ...
};

// ④ 注入包（消费方声明，驱动实现）
static const driver_contract_injection_t s_modbus_injection = {
    .lookup_by_key = iems_lookup_modbus_by_key,
    .lookup_by_tag = iems_lookup_modbus_by_tag,
    .meta_list = s_modbus_points, .meta_list_len = N,
};

// ⑤ 手写分派（所谓 switch...case 的实际形态）
int iems_tag_map_fn(uint32_t tag_id, uint32_t device_id) {
    for (size_t i = 0; i < s_iems_tag_slots_count; i++)
        if (s_iems_tag_slots[i].tag_id == tag_id)
            return (int)(device_id * 16 + s_iems_tag_slots[i].offset);   // ← 16 硬编码
    if (tag_id < 64) return (int)tag_id;
    return -1;
}
```

组合根装配（`cmd/iems/main.c:400-455`）：

```c
const edge_tag_meta_t* tags = iems_get_tag_metadata(&tag_count);
edge_composition_config_t comp_cfg = {
    .product_name = "IEMS", .shm_name = shm_name,
    .ring_capacity = 4096, .datahub_capacity = 1024,
    .tags = tags, .tag_count = tag_count,
    .map_fn_v2 = iems_tag_map_fn,          // ← 点位→槽位由产品自己给
    ...
};
g_app.comp_root = edge_composition_root_create_in(&comp_storage, &comp_cfg);

const driver_contract_injection_t* inj = iems_get_driver_injection("ModbusRTU");
for (每个 SOUTHBOUND 连接)
    bus_orchestrator_setup_master(g_app.orch, conn->id, "ModbusRTU", conn->id, inj);
```

**结论**：EdgeC 的点位模型 = **产品内手写静态表 + 组合根注入 + `tag_map_fn` 手写分派**。没有 manifest、没有契约编译器、没有代码生成器。`dcu` 同构（`dcu_router.h` 用 `OAD_*` 宏做具名寻址，`dcu_driver_adapter.c` 手写三张映射表）。

---

## 2. iems_v3 对照

```
tag_t:  name "EMS.SOCmax" / dev_tag_name "LC1.BMS.SOC"
        data_type / property(只读|读写|告警) / coefficient / history_type
        proto_ptr（Modbus 地址、645 DI、IEC104 IOA）
业务：dev_get_dev_tag_float(DEV_NO_EMS, "SOCmax")
```

现场规模：500~1500 点；单台 BMS 就有 361 个告警点。

---

## 3. 真实缺口（v3 重评）

| # | 缺口 | 现状 | 后果 |
|---|---|---|---|
| ① | 点位规模 | 手写表 14 条 / `IEMS_TAG_*` 12 个 | 现场 500~1500 点，手写量 ×40~100 |
| ② | `SLOTS_PER_DEVICE` | 硬编码 **16** | BMS 361 点装不下；`tag_map_fn` 返回 -1 或越界，**静默失败** |
| ③ | `datahub_capacity` | 1024（`main.c:408`） | 只够 64 设备 × 16 点；现场需 8192+ |
| ④ | 业务取值 API | 无 | iems_v3 的 `dev_get_dev_tag_*` 无对等物 |
| ⑤ | 设备实例 | `device_id` 已参与槽位 ✔ | 无缺口（v1 判断错误，已撤销） |

---

## 4. 决策

### 4.1 点位标识跟着协议走，产品不自造 ID

**`tag_id` 就是协议原生 ID**，不是产品编的号：

| 协议 | 点位标识 | 命令/事件标识 |
|---|---|---|
| DL/T 698.45 | **OAD**（32 位：OI 2B + 属性 1B + 索引 1B） | **OI**（如 `0x8000` 拉闸、`0x6012` 任务、`0x3000` 失压） |
| DL/T 645 | **DI**（4 字节） | 控制字 DI |
| Modbus | 寄存器地址 + 功能码 | **无命令语义**（写寄存器即写点位） |
| CAN | 报文 ID / 参数 ID | 报文 ID |

因此分三层，**只有第三层用 switch**：

```
① 别名表（边界层 → 协议 ID）        直写数组；现场点表驱动
     iems_v3 点名 "EMS.SOCmax"  →  { "DLT698", OAD_..., dev }
     北向点表 / 告警规则 / 云端参数号 / 计划表 一律用点名，不碰协议 ID

② 协议映射表（协议 ID → 槽位）      直写数组；每协议一张
     { key = 原生 ID, tag_id = 原生 ID, dense_idx, scaler, length, access }

③ 命令/事件分派（协议 ID → 领域方法）  switch；每协议一份，放 cmd/iems/
     switch (oi) {
       case OI_REMOTE_CONTROL: iems_pcs_set_connect(...); break;
       case OI_VOLTAGE_DROP:   iems_event_on_voltage_drop(...); break;
       default: break;
     }
```

**为什么 switch 只在第 ③ 层**：switch 的价值是"每个分支不同行为 + 编译器查漏"。第 ①② 层是纯数据（同样处理、不同参数），写成 1500 个 `case` 只是噪音；而第 ③ 层每个分支调不同领域方法，且需求常变 —— 这正是 `cmd/` 下该显眼地变的东西。

**协议常量归属**：`OI_*` / CAN 报文 ID 属协议规范，应下沉到 `modules/edge_protocol`（当前只在 `cmd/dcu/dcu_router.h` 里，需迁）。

**iems_v3 对照**：它的 `tag_t` 是产品自造的字符串名，与协议 ID 脱钩，导致"某个协议 ID 要触发某个领域动作"这件事只能散落在 `adapter/*.c`（set_*）、`cc_lc_com/automatic.c`（条件闭包）、`iec104_server.c`（遥控写入）三处。迁移要把这层收成第 ③ 层的显式 switch。

### 4.2 槽位扩容量（必须改）

```c
#define IEMS_SLOTS_PER_DEVICE   512     // BMS 361 告警 + 余量（当前 16，必须改）
#define IEMS_SLOTS_PER_CABINET  2048    // EMS 核心 + 4 类设备
slot = cabinet_id * IEMS_SLOTS_PER_CABINET
     + device_type_ordinal * IEMS_SLOTS_PER_DEVICE
     + dense_idx;
datahub_capacity = 8192;                // 支持 4 柜（main.c:408 当前 1024）
```

并在 `tag_map_fn` 里加**编译期断言**：

```c
_Static_assert(IEMS_DENSE_MAX <= IEMS_SLOTS_PER_DEVICE, "dense_idx overflow");
```

### 4.3 业务取值接口（新增，消费者定接口）

```c
/* cmd/iems/iems_access.h —— 策略/告警/计量只依赖这个 */
typedef struct iems_access_s iems_access_t;
double  iems_get_f(const iems_access_t*, uint32_t tag_id, uint32_t cabinet_id);
int64_t iems_get_i(const iems_access_t*, uint32_t tag_id, uint32_t cabinet_id);
int     iems_set_f(iems_access_t*, uint32_t tag_id, uint32_t cabinet_id, double v);
/* 实现：tag_id → dense_idx（编译期常量）→ slot（4.2 公式）→ DataHub */
```

替代 iems_v3 的 `dev_get_dev_tag_float(DEV_NO, "SOCmax")` → 改为 `iems_get_f(acc, IEMS_TAG_EMS_SOCMAX, 0)`。

---

## 5. MIG-01 交付物（据此改写）

1. **`cmd/iems/iems_alias.c`** —— 别名表：iems_v3 点名 → `{protocol, native_id, device}`，直写数组，现场点表驱动
2. **`cmd/iems/iems_point_maps.c`** —— 协议映射表：每协议一张直写数组（`dlt698_map_t` / `dlt645_map_t` / `modbus_map_t` / `can_map_t`），含 `dense_idx / scaler / length / access`
3. **`cmd/iems/iems_dispatch_*.c`** —— 命令/事件分派：每协议一份 `switch`，键是协议标准常量，`default: break` 兜住纯数据点
4. **`cmd/iems/iems_tag_map_fn`** —— 槽位公式（§4.2）+ `_Static_assert`
5. **`cmd/iems/iems_access.{h,c}`** —— `iems_get_f/i/set_f(acc, tag_id, cabinet_id)`，替代 iems_v3 的按名字取值
6. **协议常量下沉** —— 把 `OI_*` / CAN 报文 ID 从 `cmd/dcu` 移到 `modules/edge_protocol`

**没有生成器、没有 X-macro、没有点位枚举**。转换脚本可写，但只做一次性转换产出直写数组，不进构建。

## 6. 验收

- [ ] 别名表覆盖现场点表全部点名（按 `(cabinet_id, 点名)` 比对 diff 为空）。
- [ ] 协议映射表直写数组编译通过，无重复原生 ID / `dense_idx`（`_Static_assert` 拦住）。
- [ ] `SLOTS_PER_DEVICE=512` 下 BMS 361 点全部有槽位，4 柜互不覆盖（单测）。
- [ ] `datahub_capacity=8192` 下 `slot < capacity` 静态断言通过。
- [ ] 业务侧只依赖 `iems_access_t`，可 mock 单测。
- [ ] 北向：IEC104 IOA / Modbus key / 云端点名与迁移前逐字节一致。

---

## 7. 风险

- **`dense_idx` 一旦发布不可重排**：重排 = 历史数据与告警错位，纳入回归基线。
- **别名表与映射表是手写资产**：1500 行人工转换必然有错，必须配"转换脚本 + 抽样回读"（读一个点与现场点表地址比对），脚本只做一次性转换。
- **协议常量散落**：`OI_*` 现在在 `cmd/dcu/`，若多产品共用 698 需先下沉，否则会重复定义。
- **`16` 这个硬编码**是最容易漏的：不改则现场大批点位 `tag_map_fn` 返回 -1，表现为"点位一直不更新"，且无告警。
- **不要为点位造枚举**：点位 `tag_id` 是协议 ID，不可枚举；只有协议命令/事件 ID（OI/CAN ID）才是枚举，因为它们是规范定义的有限集合。


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。


---

## #441 [SLICE-01] 20 点位纵向切片实施方案

> **iems_v3 → EdgeC 迁移系列**　索引 [#435](https://github.com/cautonwong/EdgeC/issues/435) · 任务 [#421–#434](https://github.com/cautonwong/EdgeC/issues/421) · 附录 [#436](https://github.com/cautonwong/EdgeC/issues/436) [#437](https://github.com/cautonwong/EdgeC/issues/437) [#438](https://github.com/cautonwong/EdgeC/issues/438) [#439](https://github.com/cautonwong/EdgeC/issues/439) · 决策 [#440](https://github.com/cautonwong/EdgeC/issues/440) · 切片 [#441](https://github.com/cautonwong/EdgeC/issues/441)

# SLICE-01：20 点位纵向切片实施方案

> 目的：用**最小可运行切片**把整条链路打穿——点位表 → 采集 → DataHub → 策略 → 下发 → 北向 → CLI 读回。
> 通过后再批量灌 1500 点。**不改动任何现有行为**，只在 `cmd/iems/` 内新增。

---

## 1. 切片范围与验收

| 项 | 内容 |
|---|---|
| 点位 | **20 个**（覆盖 float/int/bool/double、读/写、普通/计量/参数/告警四类属性） |
| 协议 | 只走 **Modbus RTU**（用 `tests/sim_modbus_slave.py` 仿真从站） |
| 策略 | 只接 **1 个**：防逆流窗口（附录 B.3，公式最明确） |
| 北向 | 只接 **1 条**：`northbound_mgr` + `mqtt_producer`（已有） |
| 读回 | `iems-cli tag read <tag_id>`（已有，走 `datahub_read_shadow`） |

**端到端验收（一条命令可验）**

```bash
./products/iems/bin/iems &                        # 起节点
python3 tests/sim_modbus_slave.py &               # 仿真从站，喂 20 点的值
./products/iems/bin/iems-cli tag read 4001        # 读到 SOC = 仿真值
./products/iems/bin/iems-cli tag write 40014 85   # 写 SOCmax
# 1 个采集周期后，仿真从站侧寄存器 40014 变为 85
```

---

## 2. 20 个点位（选型覆盖所有路径）

| # | 点名（边界层） | 协议 ID（Modbus 寄存器） | 类型 | 属性 | 功能码 | 用途 |
|---|---|---|---|---|---|---|
| 1 | `EMS.BatterySoc` | 4001 | FLOAT | 读 | FC3 @100 | 采集主链路 |
| 2 | `EMS.GridPower` | 4002 | FLOAT | 读 | FC3 @102 | 防逆流输入 |
| 3 | `PCS.Power` | 4003 | FLOAT | 读 | FC3 @104 | 策略输出对象 |
| 4 | `PV.Power` | 4004 | FLOAT | 读 | FC3 @106 | 光伏协同 |
| 5 | `EMS.SysStoped` | 1001 | INT | 读 | FC1 @0 | 遥信 |
| 6 | `EMS.PowerReflux` | 1002 | INT | 读 | FC1 @1 | 遥信（防逆流状态） |
| 7 | `PCS.Online` | 1003 | INT | 读 | FC1 @2 | 在线状态 |
| 8 | `BMS.Online` | 1004 | INT | 读 | FC1 @3 | 在线状态 |
| 9 | `EMS.SOCmax` | 40011 | INT | **写** | FC3/FC16 @110 | 遥调 |
| 10 | `EMS.SOCmin` | 40012 | INT | **写** | FC3/FC16 @111 | 遥调 |
| 11 | `EMS.OnOff` | 10011 | INT | **写** | FC1/FC5 @10 | 遥控 |
| 12 | `EMS.SetConnect` | 10012 | INT | **写** | FC1/FC5 @11 | 遥控 |
| 13 | `EMS.GridOpEnergy` | 3001 | DOUBLE | 读+持久化 | FC3 @120(2 寄存器) | 计量 |
| 14 | `EMS.GridFpEnergy` | 3002 | DOUBLE | 读+持久化 | FC3 @122(2 寄存器) | 计量 |
| 15 | `EMS.Pmlmax` | 40013 | INT | 读写 | FC3 @112 | 参数 |
| 16 | `EMS.PSet` | 40014 | INT | 读写 | FC3 @113 | 防逆流余量 |
| 17 | `BMS.CellOverVol3` | 2001 | INT | 读（告警） | FC1 @20 | 告警输入 |
| 18 | `PV.PowerLimit` | 40021 | FLOAT | 读写 | FC3 @130 | 光伏限功率 |
| 19 | `PV.Online` | 1005 | INT | 读 | FC1 @4 | 在线 |
| 20 | `EMS.OverTemp` | 2002 | INT | 读（告警） | FC1 @21 | 告警输入 |

> `tag_id` 一列即**协议 ID**（切片用 Modbus，故写作寄存器地址）；真实 698/645/CAN 设备上就是 OAD/DI/报文 ID，产品不再另编号。
> **`dense_idx` 按上表顺序 0..19 分配，发布后不可重排**（ADR-001 §4.2）。

---

## 3. 文件级改动清单

### 3.1 新增（5 个）

| 文件 | 行数估算 | 内容 |
|---|---|---|
| `cmd/iems/iems_alias.c` | ~30 | 别名表：点名 → `{protocol, native_id, device}`（切片只 20 条） |
| `cmd/iems/iems_point_maps.c` | ~40 | Modbus 映射表：直写 `modbus_map_t[]`，`tag_id` = 寄存器地址 |
| `cmd/iems/iems_slots.h` | ~25 | `SLOTS_PER_DEVICE/CABINET` + `dense_idx` 宏常量 + `_Static_assert` |
| `cmd/iems/iems_access.h` | ~40 | `iems_access_t` + `iems_get_f/i`、`iems_set_f/i`、`iems_refresh` |
| `cmd/iems/iems_access.c` | ~90 | slot 计算 + DataHub 读写 |
| `cmd/iems/iems_strategy_pf.c` | ~120 | 防逆流窗口（附录 B.3）纯函数实现 |

> 切片用 **Modbus**，无命令/事件语义 → **不写 dispatch switch**（写寄存器即写点位）。协议分派层等接 698/CAN 时再加（ADR-001 §4.1 第 ③ 层）。

### 3.2 测试（2 个）

| 文件 | 内容 |
|---|---|
| `tests/test_iems_point_model.c` | 静态断言：`dense_idx` 唯一、`slot < capacity`、`tag_id` 无重复；`name→tag_id` 一致 |
| `tests/test_iems_strategy_pf.c` | 表驱动：附录 B.3 的数值用例（40/5/40→75；逆流 −2→33；3 拍空转） |

### 3.3 修改（4 个文件，均为**追加**）

| 文件 | 改动 |
|---|---|
| `cmd/iems/iems_driver_adapter.c` | ① `s_modbus_points` 换成 `iems_point_maps.c` 的直写数组（`tag_id` = 寄存器地址）；② `iems_tag_map_fn` 换新槽位公式；③ 加 `_Static_assert`；④ `iems_get_tag_poll_interval_ms` 走新表 |
| `cmd/iems/main.c` | `.datahub_capacity` 1024 → 2048（20 点 × 预留）；创建并注入 `iems_access_t` |
| `cmd/iems/CMakeLists.txt` | `iems_app_lib` 追加 `iems_access.c`、`iems_strategy_pf.c` |
| `tests/CMakeLists.txt` | 追加两个 test（照现有 `add_test(NAME ...)` 模式） |

---

## 4. 七步执行（每步可独立验证、可回退）

### Step 1：表与常量（不改行为）

1. 写 `iems_alias.c`（20 条点名 → 协议 ID 别名）
2. 写 `iems_point_maps.c`（Modbus 映射表直写 20 行，`tag_id` = 寄存器地址 + 功能码）
3. 写 `iems_slots.h`（`SLOTS_PER_DEVICE=512`、`dense_idx` 宏、`_Static_assert`）
4. `iems_driver_adapter.c` 里**先不动**旧表，只 include 新头、加断言

**验证**：`./build.sh` 编译通过；`test_iems_point_model` 绿。

### Step 2：换表（行为等价替换）

把 `s_modbus_points` / `s_iems_tag_slots` 换成 `iems_point_maps.c` 的直写数组（20 行），`iems_tag_map_fn` 用新公式 `cabinet*2048 + type*512 + dense`。

**验证**：`iems-cli tag read` 读到的还是 0（无采集），但**不崩、不返回 -1**（说明 slot 全部有效）。

### Step 3：采集打通

`sim_modbus_slave.py` 起从站喂值；确认 `bus_orchestrator` 按 `poll_interval_ms` 把 20 点写入 DataHub。

**验证**：`iems-cli tag read 4001` = 仿真值；`tag read 3001` = 计量值（2 寄存器合成 double）。

### Step 4：写路径

`iems-cli tag write 40014 85` → DataHub → 执行层 → FC16 写寄存器。

**验证**：从站侧寄存器 113 = 85；`coefficient≠1` 的点写后原始值正确。

### Step 5：访问层

实现 `iems_access.c`：`iems_get_f(acc, tag_id, cabinet_id)` → slot → `datahub_read_shadow`。

**验证**：`test_iems_point_model` 增加一条：mock access 读 20 点全部返回值正确。

### Step 6：策略接入（防逆流）

`iems_strategy_pf.c` 实现附录 B.3 的窗口算法，入参是**快照**（不碰 DataHub）：

```c
typedef struct { double grid_power, pcs_output, pcs_max, pcs_min;
                 double anti_reflux, filter; } iems_pf_in_t;
typedef struct iems_pf_ctx_s iems_pf_ctx_t;      // 窗口状态（非 static）
double iems_pf_step(iems_pf_ctx_t*, const iems_pf_in_t*);
```

**验证**：`test_iems_strategy_pf` 用附录 B.3 的三组数值用例全绿。

### Step 7：北向 + CLI 闭环

`northbound_mgr` 挂 `mqtt_producer`，把 20 点按 `reportInterval` 上报；`iems-cli` 读回。

**验证**：`mosquitto_sub` 收到 20 点；值 = 从站值 = CLI 读回值（三方一致）。

---

## 5. 代码骨架

### 5.1 `iems_alias.c`（边界层点名 → 协议 ID）

```c
/* 北向点表 / 告警规则 / 云端参数号 用点名；内核用协议 ID */
static const iems_alias_t s_alias[] = {
    { .name = "EMS.BatterySoc", .protocol = "Modbus", .native_id = 100, .device = 0 },
    { .name = "EMS.GridPower",  .protocol = "Modbus", .native_id = 102, .device = 0 },
    { .name = "EMS.SOCmax",     .protocol = "Modbus", .native_id = 110, .device = 0 },
    /* … 20 条 … */
};
```

### 5.2 `iems_point_maps.c`（协议 ID → 槽位，直写数组）

```c
/* tag_id 就是协议 ID：Modbus 用寄存器地址；698 用 OAD；645 用 DI；CAN 用报文 ID */
static const modbus_map_t s_modbus_points[] = {
    { .key = 100, .tag_id = 100, .dense_idx = IEMS_DENSE_BATTERY_SOC, .scaler = 1.0f,  .length = 1, .access = 3 },
    { .key = 102, .tag_id = 102, .dense_idx = IEMS_DENSE_GRID_POWER,  .scaler = 0.1f,  .length = 1, .access = 3 },
    { .key = 110, .tag_id = 110, .dense_idx = IEMS_DENSE_SOCMAX,      .scaler = 1.0f,  .length = 1, .access = 3 },
    { .key = 120, .tag_id = 120, .dense_idx = IEMS_DENSE_GRID_OP,     .scaler = 0.01f, .length = 2, .access = 3 },
    /* … 20 条 … */
};

/* 槽位：dense_idx 宏，发布后不可重排 */
#define IEMS_DENSE_BATTERY_SOC  0
#define IEMS_DENSE_GRID_POWER   1
/* … */
_Static_assert(IEMS_DENSE_MAX <= IEMS_SLOTS_PER_DEVICE, "dense_idx 溢出");
```

### 5.2b 命令/事件分派（**切片阶段不写**）

接 698 / CAN 时才需要，形状如下（键是协议标准常量，不是点位）：

```c
/* cmd/iems/iems_dispatch_dlt698.c —— 每协议一份 */
switch (oi) {                                   /* oi = (oad >> 16) & 0xFFFF */
case OI_REMOTE_CONTROL: iems_pcs_set_connect(node, cab, val); break;
case OI_VOLTAGE_DROP:   iems_event_on_voltage_drop(node, cab); break;
default: break;                                 /* 纯数据点：只落 Shadow */
}
```

### 5.3 `iems_access.h`（消费者定接口）

```c
typedef struct iems_access_s iems_access_t;              // 不透明
iems_access_t *iems_access_create(datahub_t *hub);
void           iems_access_destroy(iems_access_t *);
uint32_t       iems_access_slot(uint32_t tag_id, uint32_t cabinet_id);   // 纯计算，可单测
int            iems_get_i (const iems_access_t*, uint32_t tag_id, uint32_t cabinet_id, int64_t *out);
int            iems_get_f (const iems_access_t*, uint32_t tag_id, uint32_t cabinet_id, double  *out);
int            iems_set_i (iems_access_t*, uint32_t tag_id, uint32_t cabinet_id, int64_t  v);
int            iems_set_f (iems_access_t*, uint32_t tag_id, uint32_t cabinet_id, double   v);
```

> **带返回码**，不返回 0 伪装成功（附录 N.6 第 1 条：拒绝继承 iems_v3 的静默失败）。

### 5.4 `iems_strategy_pf.c`（状态在上下文，不用 static）

```c
#define IEMS_PF_WINDOW 10
typedef struct iems_pf_ctx_s {
    double window[IEMS_PF_WINDOW]; int cnt; int inited;
    double min, pcs_power, pcs_output_last;
    int anti_reflux_en, anti_reflux_cnt, delay_cnt;
    time_t time_new;
} iems_pf_ctx_t;

void   iems_pf_ctx_init(iems_pf_ctx_t*);                       // 等价 flag=1 清窗
double iems_pf_step(iems_pf_ctx_t*, const iems_pf_in_t*, time_t now);
```

---

## 6. 风险与回退

| 风险 | 处置 |
|---|---|
| 统一写 `edge_tag_meta_t` 与 `modbus_map_t` 两张表，1500 点时 `tag_id` 与 `dense_idx` 需人工保持一致（用 `_Static_assert` + 一次性转换脚本 + 抽样回读兜住） |
| `dense_idx` 重排 | 写进回归基线；`test_iems_point_model` 断言 `DENSE_X == 固定值` 逐条锁死 |
| `datahub_capacity` 改动影响现有用例 | 只调大不调小；现有 test 不受影响 |
| 仿真从站与真实 PCS 时序差异 | 切片只验"值能双向流动"，时序精度留到 Step 7 后用真实报文录波验证 |
| 20 点选型与现场点表不一致 | 点表本身是占位，**真实点表到位后只改 `.def` 一行一处**，避免返工 |

## 7. 工作量

| Step | 人日 |
|---|---|
| 1 常量与表 | 1 |
| 2 换表 | 0.5 |
| 3 采集打通 | 1 |
| 4 写路径 | 0.5 |
| 5 访问层 | 0.5 |
| 6 策略 | 1 |
| 7 北向 + CLI 闭环 | 1 |
| **合计** | **5.5 人日** |

## 8. 完成后的下一步

切片绿了之后：
1. 用现场真实点表替换 `.def`（1500 行，一次性转换 + 抽样回读）
2. 按 MIG-03→04→06 顺序接状态机与其余 5 套策略
3. 北向按现场实际加载的那几条（先确认 EMMS2 是否在编译范围，见覆盖核查表 §0）


---
> 证据附录：数据契约与协议 #436 · 算法与控制 #437 · 运行时与点位 API #438 · 采集/存储/北向 #439
> 索引与覆盖核查表 #435 · 架构决策 ADR-001 #440 · 纵向切片 SLICE-01 #441
> 源项目 iems_v3 @ `3b5c73f`（154 个 .c / 129,813 行）。

