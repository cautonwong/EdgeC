# building-retrofit-pack — 楼宇存量改造 BACnet/Modbus 接入种子

面向既有楼宇改造的南向接入二开种子：BACnet/IP 对象读写子集
（Who-Is/I-Am、ReadProperty/ComplexACK、WriteProperty/SimpleACK、
Error/Reject/Abort 识别）、同进程 loopback 模拟 BACnet 设备、有界重试
+ 回读校验 + 写失败回滚客户端、Modbus 存量寄存器原始值→工程值解码，
以及 provisional `building.*` 点位语义表。方案 B：`hx edge_point_mapping`
+ 语义映射，不引入点表生成器。纯 C11、零堆分配、有界缓冲、
`-Wall -Wextra -Werror` 零告警。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 native manifest（`id=building-retrofit-pack`，最小 capabilities） |
| `building_retrofit.h/.c` | 协议子集编解码、loopback 设备、客户端、Modbus 解码、`BR_POINTS` 语义表 |
| `building_retrofit_test.c` | 手算帧对账 + loopback 正向 + 负向 fail-closed（gcc-run） |
| `config/edge_point_mapping.yaml` | BACnet 楼宇点位语义映射样例（`hx edge_point_mapping` 风格） |
| `profiles/modbus-ahu-brand-a.yaml` | AHU Modbus Profile 占位（**UNCHECKED**） |
| `profiles/modbus-meter-brand-b.yaml` | 楼宇电表 Modbus Profile 占位（**UNCHECKED**） |
| `tools/check_mapping.py` | 代码表 / YAML / manifest 三方一致性校验（含 `--selftest`） |

## 输入点位（BACnet 对象 + Modbus Profile）

- **BACnet loopback 设备**（Device-1234，maxAPDU 1476，segmentation 3，
  vendor 999）：`AI-1 present-value=23.5`（Real，只读）、
  `AO-2 present-value=22.0`（Real，可写）、`BI-1 present-value=1`
  （Enumerated active，只读）。对象类型子集：analog-input(0)、
  analog-output(1)、binary-input(3)、device(8)；property 仅
  present-value(85)，`object-name` 等不支持的 property 明确返回
  `Error(property/unknown-property)`，不假装支持。
- **Modbus 存量小核**：`br_modbus_decode_{u16,i16,u32,i32}` 按
  `scale/offset/min/max` 解码；`scale=0` 返回 `BR_ERR_MODBUS_SCALE`、
  越界返回 `BR_ERR_MODBUS_RANGE`，失败时不写输出（不产假数）。
  例：raw 235、scale 0.1 → 23.5。
- **Profile 占位**（地址/scale/reg_type/access 全为占位，`hx schema
  validate/gen` 路径见文件头注释）：
  - `modbus-ahu-brand-a.yaml`：送/回风温度、风机状态/转速、设定值、在线；
  - `modbus-meter-brand-b.yaml`：电压、电流、有功功率、电量、频率、在线。

## 输出点位（`points.publish`）

| 点位 | 语义表来源 | 单位 | 说明 |
| --- | --- | --- | --- |
| `app.building-retrofit-pack.zone_temp_c` | AI-1 `present-value`（pre-read） | degC | 区域温度（Real，RO） |
| `app.building-retrofit-pack.zone_temp_setpoint_c` | AO-2 `present-value`（写后回读确认） | degC | 设定值（Real，RW；写失败/回读不一致→回滚+quality=bad） |
| `app.building-retrofit-pack.ahu_fan_status` | BI-1 `present-value` | "" | AHU 风机状态（Enumerated，RO） |
| `app.building-retrofit-pack.device_online` | 派生（Who-Is/I-Am 对账 + 请求存活） | "" | 设备在线（Boolean；超时/无响应→0） |

## 配置项

- `br_client_config_t.retry_limit`：单请求最大尝试次数（1..`BR_MAX_RETRIES`=8，
  默认 2）；每次无响应记一轮超时，用尽后判离线 `quality=bad`、
  `device_online=0`。
- `br_client_config_t.write_priority`：WriteProperty 可选 `[4] priority`
  （0=省略，1..16=编码 `49 <prio>`，默认 8）。
- **对象实例如何改**：换真实 BACnet 设备时改 `config/edge_point_mapping.yaml`
  的 `bacnet_object_type`/`bacnet_instance`，并同步 `building_retrofit.h`
  的 `BR_POINTS(X)` 与 loopback 设备对象表（三方一致性由
  `tools/check_mapping.py` 校验）；`br_client_*` API 直接接收
  `(obj_type, instance)` 参数。

## 二开路径

1. **换品牌 Modbus 设备**：改 `profiles/*.yaml` 的 `address`
   （`unit_id/fc/addr/reg_type/count`，宽度须一致：U16/I16=1，
   U32/I32/F32=2，U64/I64/F64=4）、`scale`、`unit`、`min`/`max`；改完跑
   `hx schema validate <yaml>` 与 `hx schema gen <yaml> -o <gen-dir>`，
   并按厂商手册逐项核对。
2. **换 BACnet 设备**：改 `config/edge_point_mapping.yaml` 的
   `bacnet_instance`/`bacnet_object_type` 与 `BR_POINTS(X)`（再跑
   `check_mapping.py`）；换实测对象表时用
   `br_bacnet_device_add_object` 注入模拟器或接真实 UDP fd。
3. **改策略/阈值**：重试上限与 priority 见上；写路径固定顺序
   「读旧值→写→回读校验→失败写回旧值并回读确认」，返回主错误码且
   `quality=bad`、`has_value=false`。

## 验证

```sh
PKG=catalog/seeds/building-retrofit-pack
gcc -std=c11 -Wall -Wextra -Werror -I$PKG $PKG/building_retrofit.c \
    $PKG/building_retrofit_test.c -o /tmp/test_building_retrofit
/tmp/test_building_retrofit
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -I$PKG \
    $PKG/building_retrofit.c $PKG/building_retrofit_test.c \
    -o /tmp/test_building_retrofit_san
/tmp/test_building_retrofit_san
python3 $PKG/tools/check_mapping.py
python3 $PKG/tools/check_mapping.py --selftest
python3 catalog/check_catalog.py --root .
```

CI 接线：`ci/scripts/check_eapp_ci.py::building_retrofit_pack()`（manifest
schema + 普通构建运行 + ASAN/UBSAN 构建运行 + check_mapping 正反校验）。

## 诚实边界

- **非完整 BACnet 栈、未认证**：仅 BVLC/NPDU v1/APDU 子集；无分段、
  COV、趋势、报警/事件、路由、BBMD、foreign-device，无 BACnet/SC，
  无认证，未过 BTL。不支持的 property/类型/服务明确报错，不假装。
- **未真机、未接真实楼宇设备**：没有真实 BACnet 控制器、UDP socket 或
  Modbus 从站；测试证据为同进程 loopback 模拟（真实字节经编解码器）+
  手算帧对账，不声称现场闭环。
- **Modbus Profile UNCHECKED 占位**：两份 Profile 的地址/scale/reg_type
  均为占位，无厂商手册或真机证据，上站前必须按手册填写并重新
  `hx schema validate/gen`。
- **`semantic_id` provisional**：`building.*` 未在
  `catalog/semantic-dict/` 注册，须经该流程后才算正式语义。
- **`entry_sha256` 占位**：64 个 0，打包/签名时填充。
- **不进 products 闭包**：种子独立于 `products/`，不修改 `products/`。

### Domain pack 边界（domain-pack-spec-v1）

- 适用：既有楼宇改造的 BACnet/IP 对象读写子集（loopback 模拟）+ Modbus 存量寄存器解码 + provisional `building.*` 语义映射样例。
- 不支持：非完整 BACnet 栈/未过 BTL（无分段、COV、趋势、报警、路由、BBMD、BACnet/SC、认证），不接真实 UDP 设备或 Modbus 从站，不声称现场闭环；`semantic_id` 未注册。
- 依赖：由 launcher 授出的 `device_io` fd 模型（BACnet/IP UDP 与 legacy Modbus）、profiles 下两份 UNCHECKED Modbus 模板、`config/edge_point_mapping.yaml` 与 `BR_POINTS` 的三方一致性（`tools/check_mapping.py` 守卫）。
- 实测状态：verification_level=L1_UNIT；catalog/seeds/index.json 证据为 gcc-run 单测 + profile-run 点位映射检查，无 fake-host 场景；未真机，profiles 为 UNCHECKED 模板，未接真实楼宇设备。
