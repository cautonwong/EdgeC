# 南向设备 .eapp 接入指南（以 southbound-xbus 为可运行范例）

本文面向「仓库现有驱动未覆盖的、专有的、新的或复杂的南向设备」，给出从
选型到上线的完整施工路径，以及边界、性能、安全与当前 host ABI 缺面。
所有实现细节以范例 `examples/extension_apps/southbound-xbus/` 为准；
本文引用的路径均为仓库内真实存在的文件。

示例场景：专有多从站半双工串行总线 **XBus**（环境/气体传感节点阵列
主站），帧层、分片、重传、发现/地址冲突、参数回滚、固件透传、校时、
断线恢复全部在 `.eapp` 内实现，纯 C11、零堆分配、有界静态缓冲。

---

## 1. 新设备从零到上线完整路径

### 1.1 选型判断（先定落位，再写代码）

先按第 2 节的判据表决定「哪些进 `.eapp`，哪些必须回核心」。判断顺序：

1. 设备是否已有 `infra/drivers/io_drivers/src/` 现有驱动（modbus_rtu/tcp、
   dlt645、dlt698、dlms、iec101、iec104、can、cia402、ydt1363、
   mqtt_json、sparkplug_b、adc、relay）可直接复用？能复用就不写新驱动。
2. 现有驱动不支持、协议专有、帧层/状态机/参数/固件流程复杂，但不需要
   <1 ms 硬实时、中断/DMA、核心端口或安全信任根 → 写 `.eapp`。
3. 涉及硬件引脚、总线独占仲裁、内核驱动或密钥根 → 必须回核心，用
   capability + grant 面暴露，不允许 `.eapp` 绕过。

本范例选择 XBus 专有协议帧层 + 主站状态机全部在 `.eapp`，硬件串口经
`device_io` grant 拿到的 fd 访问（launcher 继承 fd 4..15，环境变量
`EDGEC_DEVICE_FDS`；核心侧 allowlist + `O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK`
打开，见 `targets/common/product_skeleton/src/edge_device_io.c`；核心端口
永不开放）。参考入口 `examples/extension_apps/driver/driver_app.c`。

### 1.2 帧层（`src/xbus_frame.c`）

- 自定帧格式贴近真实工业总线：
  `[AA AA 可选前导] | 7E | addr | ctrl | len | payload(TLV) | CRC16 BE`。
- 流式解析逐字节喂入：噪声字节跳过、SOF 同步、半帧等待、`len` 超限
  立即丢弃重同步、CRC 错误计数并丢弃、连续帧自然衔接；前导 `AA AA`
  当噪声跳过，不在长度/CRC 覆盖内。
- CRC16-CCITT-FALSE 覆盖 `addr..payload`；固件整包用 CRC32。
- payload 统一 TLV（type 1 B + len 1 B + value），避免为每个功能组写
  硬编码偏移，协议扩展只加 TLV 类型。
- 所有缓冲静态定长（单帧 70 B、TLV 上限见 `include/xbus.h`），零堆分配。

### 1.3 状态机（`src/xbus_master.c`）

主站用显式操作状态机 + 注入式时钟（`now_ms` 参数）与传输回调（`tx`），
不绑定真实串口，因而可在 CI 内确定性重放：

- 请求/响应：seq 匹配、响应 seq 不匹配丢弃、重复响应去重、超时重传
  上限 `XBUS_MAX_RETRIES` 次后判从站离线并计告警。
- 分片重组：`MORE` 位 + seq 递增；乱序/缺片超时丢弃整组；重复片去重。
- 发现与地址冲突：广播发现，从站以序列号应答；同地址不同序列号被判
  冲突，隔离该地址、重分配其一，未解决前拒绝采集（`XBUS_ERR_CONFLICT`）。
- 参数：下发 → 回读比对 → 不一致或 NAK 则下发旧值回滚并上报失败；
  成功才提交到主站影子表（并写入模拟 kv）。
- 固件透传：查询已收块位图（断点续传只补缺块）→ 分块（块号 + 块
  CRC16）→ 整包 CRC32 校验激活（失败不激活、旧固件继续运行）→ 版本
  回读确认 → 激活后心跳失败自动回滚旧版本并版本回读确认。
- 校时与恢复：广播校时；逐从站回读偏差，超阈值告警；连续超时判离线
  → 周期探活（`XBUS_PROBE_PERIOD_MS`）→ 恢复后重新校时 + 参数影子
  核对 → 回到采集。主站重启从持久化影子表恢复地址表，不重新发现/冲突
  分配。
- 模拟从站与故障注入在 `src/xbus_slave_sim.c`：同进程字节队列 loopback
  真跑，可注入 CRC 损坏、丢帧、延迟、掉线、参数 NAK/回读不一致、固件
  块/整包/心跳故障、地址冲突、分片丢失/乱序/重复。
- 场景套件 `src/xbus_scenarios.c` 共 25 项，`tests/test_xbus.c` 与
  `src/main.c --selftest` 共用；入口 `src/main.c` 无参数时检查
  `EDGEC_DEVICE_FDS` 并 fail-closed 非零退出。

### 1.4 语义映射（`include/xbus.h` + `config/edge_point_mapping.yaml`）

采用方案 B：**hx + `edge_point_mapping` + 语义字典**，绝不加点表生成器。

- 代码侧单一来源：`include/xbus.h` 的 `XBUS_POINTS(X)` 表（TLV type →
  点位名 / 发布点名 / semantic_id / 单位 / 缩放整数比）。
- 配置样例：`config/edge_point_mapping.yaml`（`kind: edge_point_mapping`，
  hx 风格字段 `name`/`semantic_id`/`unit`/`scale` 等；格式参照
  `targets/iems/mappings/iems_modbus_mapping.yaml`，不修改后者）。
- manifest 贡献：`manifest.json` 的 `contributes.telemetry.points` 与
  `capabilities.points.publish`。
- 三方一致性由 `tools/check_mapping.py` 校验（点位名、单位、缩放、
  TLV type、semantic_id 唯一、发布点名），任一不一致非零退出；
  `--selftest` 在临时副本上篡改单位、重复 semantic_id、manifest 缺点、
  缺发布项四项，验证均被检出。
- `semantic_id` 目前使用自拟命名空间 `xbus.env.*`。**正式上线前必须经
  `catalog/semantic-dict/` 流程注册**（`catalog/semantic-dict/README.md`、
  `validate_dict.py`）；本范例不修改 `catalog/semantic-dict/`、不改
  `catalog/` 种子、不进任何 `product.yaml`。

### 1.5 打包与签名

- `.eapp` 为签名包：签名覆盖整个 payload，未签名入口已被堵死；manifest
  中的 `entry_sha256` 绑定入口二进制（本范例与 `taiqu-algo` 一致先用
  64 位零占位，发布流水线填入真实摘要）。
- manifest 必须通过 `catalog/check_catalog.py::manifest_schema_errors`
  校验（native 要求 abi 2、`limits.storage_kb`、64-hex `entry_sha256`）。
- 本范例 manifest 声明：`capabilities.device_io`、`points.publish`（4 个
  `app.southbound-xbus.*`）、`command.handle`、`log: true`、
  `tags.read/write` 空数组带 reason、`limits`（`heapKb 256` 等）。
- 构建与运行命令见 `examples/extension_apps/southbound-xbus/README.md`；
  CI 接线在 `ci/scripts/check_eapp_ci.py` 的 `southbound_xbus(root)` 一步。

### 1.6 grant 申请（最小权限）

1. manifest 声明 `capabilities.device_io`（带 reason）与精确的
   `points.publish` / `command.handle` scope。
2. 安装后进入 `awaiting_grant`，管理员通过设备本机 `appctl grant`
   显式批准（自动批准策略不覆盖 `device_io` 这类高风险能力；详见
   `docs/design/app-platform/02-authorization.md`）。
3. grant 绑定 `(app_id, capability, scope)`；`device_io` 的每个 scope
   是设备路径，必须命中产品 allowlist 且不是核心端口；核心侧以
   `O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK` 打开并以 fd 4..15 继承给 native
   应用，同时设置 `EDGEC_DEVICE_FDS`。
4. 没有 grant 或 fd 无效时应用 fail-closed：本范例 `src/main.c` 直接
   打印原因并以非零码退出；未签名/无授权裸 IO 绝不开。

### 1.7 上线、升级与回滚

- 上线：测试场景全绿（plain + ASAN/UBSAN）→ 映射三方校验 → 打包签名
  → grant 批准 → 激活 → `health_report` 上报 online。
- 升级：新版本提交进入 `awaiting_grant`（未变/收窄的能力自动继承，
  新增或扩大 scope 重新审批）；旧版本继续服务直到批准并健康发布。
- 回滚：既支持平台级 .eapp 版本回滚（grant 恢复旧版本、撤销新版本），
  也支持设备侧固件回滚（本范例 `XBUS_TLV_FW_ROLLBACK` 与心跳失败自动
  回滚、版本回读确认）。

---

## 2. 哪些写 `.eapp`，哪些必须回核心（判据表）

| 需求特征 | 落位 | 判据 |
| --- | --- | --- |
| 实时性 <1 ms、位时序、RS485 DE 精确切换、硬中断/硬截止期 | **核心** | 用户态调度抖动与 ABI 事件面无法保证；需内核/RT 线程 |
| 中断、DMA、内核驱动、字符设备底层控制 | **核心** | 应用无内核态权限，安全边界不可绕过 |
| 核心端口（console/调试/产品自用 ttyS） | **核心** | 核心端口永不开放，allowlist + 核心端口谓词拒绝 |
| 安全信任根、密钥库存、包验签根、权限判定 | **核心** | 信任根不能下放到被授权方；grant/验签在核心 |
| 多 app 共享总线仲裁、总线独占租约、公平调度 | **核心** | 跨应用协调与撤销必须由唯一控制面执行 |
| 专有协议帧层（SOF/CRC/TLV/转义/流式重同步） | **.eapp** | 纯协议逻辑，无特权；高频变化适合边缘层 |
| 请求-响应状态机、超时重传、分片重组、去重 | **.eapp** | 设备语义与调度策略，可在注入时钟下确定性验证 |
| 设备发现、地址分配、地址冲突隔离与重分配 | **.eapp** | 协议内主站行为，不触碰核心资源 |
| 参数下发/回读校验/回滚、影子表 | **.eapp** | 设备参数策略；持久化用 host kv（`kv-get/kv-set`） |
| 固件分块透传、断点续传、激活/版本确认/回滚 | **.eapp**（验签根在核心） | 传输与设备交互属应用；信任根与密钥库属核心 |
| TLV → 点位缩放/单位/名称映射 | **.eapp + 配置/hx** | 单一来源表 + `edge_point_mapping` + 语义字典注册 |
| ms 级轮询与低速超时调度（用 `now()` 毫秒时间戳） | **.eapp** | 现有 `now()` 可满足毫秒级轮询；硬实时除外 |
| 产品点位命名、发布配额、能力授权 | **核心/grant** | 由 manifest + grant 与配额执行器约束 |
| 硬件 GPIO/复位脚/使能脚控制 | **核心（当前缺失）** | 需新的 grant 化硬件面，应用不可直接操作 sysfs/gpiochip |

---

## 3. host ABI 现状与缺面（诚实清单）

已具备（ABI v2，`sdk/wit/app.v2.wit` 及 v1 基座）：

- point publish/resolve/read/subscribe/history、stream-pull/ack、
  command-submit/ack、action-ack、secret-get、alarm-raise/clear、
  health-report、kv-get/set/delete、log、now。
- `device_io` capability + grant + allowlist：launcher 把授权 device fd
  继承给 native `.eapp`（fd 4..15，`EDGEC_DEVICE_FDS`），核心打开时
  使用 `O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK`、校验字符设备与 `FD_CLOEXEC`，
  核心端口不可达（`targets/common/product_skeleton/src/edge_device_io.c`）。
- WIT 里没有裸 IO 调用面；南向字节流只能经被继承的 fd。

缺面（均未实现，不得假定可用）：

1. **串口线参数无 grant 化配置面。** fd 交出前核心未设置 termios
   （波特率/数据位/校验/停止位/流控），`edge_device_io_open_path` 仅
   `open()`；native 应用自行 `tcsetattr()` 不受 grant 授权边界约束，
   也容易与共享 fd/产品策略冲突。
   - 加法式 v2 兼容提案：新增能力 `device_io.serial`（或在
     `device_io` scope 中携带串口参数结构：路径、baud、data bits、
     parity、stop bits、RS485 方向模式），由核心在交出 fd **之前**校验
     参数范围并配置 termios/RS485 模式，未获批或校验失败 fail-closed；
     应用只收已配置 fd，不再拥有 `tcsetattr` 授权边界。**必须回核心**。
2. **无 GPIO/复位脚控制面。** 无法经 grant 控制传感器供电/复位/方向
   引脚；应用不得直开 gpiochip/sysfs。
   - 提案：新增 `device_io.gpio`（或独立 `gpio.line`）capability，
     grant scope 指定 chip/line 与方向/初始电平，核心负责打开与独占，
     应用只拿受控 fd/句柄；**必须回核心**。
3. **无总线独占/多 app 仲裁声明。** manifest 只能声明 device_io
   reason，无「独占总线租约」语义，两个 .eapp 获批同一设备可能互相
   抢帧。
   - 提案：新增 `bus.lease` / `device_io.exclusive` scope，由 grant
     引擎保证同一时刻单一持有者、应用停止/撤销时自动释放并审计；未获
     租约的采集/发送 fail-closed。**必须回核心**。
4. **无 monotonic 高精度定时事件面。** 已核实 SDK：`sdk/c/edge_app_sdk.c`
   `edge_app_now()` 解析 host 返回的 `now_ms`，host 侧
   `targets/common/product_skeleton/src/edge_app_host_backend.c`
   `edge_app_host_backend_now_ms()` 使用 `clock_ms(CLOCK_MONOTONIC)`
   → **单位是毫秒（`u64`，monotonic）**，不是秒；没有定时器回调、
   wait-until、亚毫秒时间戳或硬实时事件。
   - 提案（加法 v2）：host 增加 `clock-mono-ns` 与 `timer-arm` 事件 /
     按截止期唤醒；毫秒级轮询与超时可先用现有 `now_ms` 在 **.eapp 内
     可解**（本范例 25 场景即注入 now_ms 驱动）；亚毫秒精度、低抖动
     硬截止期**必须回核心**。
5. **固件透传无核心验签钩子。** 核心验 `.eapp` 包签名；设备固件包的
   验签完全由 `.eapp` 自行负责，核心不提供统一公钥根/吊销/验签结果
   回执。
   - 责任划分：`.eapp` 用 CRC32/块 CRC 做传输完整性，用 `secret-get`
     取固件验签公钥指纹或口令做设备固件包验签；设备端再做二次校验与
     回滚（本范例模拟从站已实现整包 CRC 校验失败不激活、激活后心跳失败
     自动回滚）。若要把信任根、密钥轮换与审计下沉到统一策略，提案新增
     `firmware.verify` host 调用（输入包摘要/签名，核心返回验签结果与
     密钥指纹）；纯传输校验与设备侧二次校验 **.eapp 内可解**，信任根
     与密钥库存 **必须回核心**。

---

## 4. 性能与实时边界

### 4.1 帧时间估算公式

串口 8N1 每字节 10 bit（1 起始 + 8 数据 + 1 停止）：

```text
frame_time_ms = frame_bytes * 10 * 1000 / baud
```

XBus 帧长 = 6 + payload（SOF+addr+ctrl+len+CRC16），前导 `AA AA` 可选。
本范例典型帧：

| 帧 | 字节数 | 9600 bps | 115200 bps |
| --- | --- | --- | --- |
| 采集请求（TLV READ_REQ len 0） | 8 B | 8.33 ms | 0.69 ms |
| 单帧采集响应（4×SAMPLE TLV） | 26 B | 27.08 ms | 2.26 ms |
| 分片采集响应（每片 10 B payload） | 2 × 16 B | 33.33 ms | 2.78 ms |
| 最大帧（64 B payload） | 70 B | 72.92 ms | 6.08 ms |
| 最大帧 + 前导 | 72 B | 75.00 ms | 6.25 ms |

一次 115200 采集往返（请求 + 2 分片响应）约 3.47 ms；9600 约 41.67 ms，
加从站处理与总线转向余量。

**诚实的参数提示**：范例默认 `XBUS_REQ_TIMEOUT_MS = 30`。在 115200 下
典型往返 3.5 ms 有余量；在 9600 下分片采集往返 41.7 ms 已超过 30 ms
超时。实际按波特率调参时须满足
`timeout_ms > (请求帧 + 响应帧总长)*10*1000/baud + 从站处理/转向余量`
（如 9600 建议 ≥100–150 ms，或减少分片/缩短 payload），而不能沿用
115200 的常数。

### 4.2 轮询周期、配额与 `publishPerSec`

- 范例配置单从站 4 点位、10 Hz 上限内的发布配额 `publishPerSec: 10`。
  配额约束是**聚合**的：8 台从站 × 4 点位 × 1 Hz = 32 sample/s 会超过
  manifest 的 10/s。上线前必须二者取其一：调低轮询频率（8 台 4 点位
  约 0.3 Hz），减少单次发布点位数/节点数，或走 grant 变更提高配额。
- 115200、8 台、1 Hz：每次约 3.5 ms × 8 ≈ 28 ms/s 总线占用（约 3%），
  毫秒级轮询在 `now_ms` 精度内可做。
- 9600、8 台、1 Hz：约 41.7 ms × 8 ≈ 333 ms/s（约 33% 占用），已接近
  建议上限，不宜再加密轮询。
- 重传风暴保护：单请求最多 `XBUS_MAX_RETRIES = 3` 次重传（即 4 次
  发送），耗尽即判离线并转入 `XBUS_PROBE_PERIOD_MS = 1000` 周期探活，
  避免离线从站持续占满总线。

### 4.3 内存上界表（与 `include/xbus.h` / README 一致）

全部静态，零 `malloc`；下表为 x86_64 实测 `sizeof` 与协议常量：

| 项 | 上界 |
| --- | --- |
| 单帧最大编码长度 | 70 B |
| 解析器缓冲 | 70 B |
| 分片重组 | 4 片 × 64 B = 256 B |
| 固件镜像 | 256 B（8 块 × 32 B） |
| 参数组 | 4 × u16 = 8 B |
| `xbus_master_t` | 1704 B |
| `xbus_slave_t`（每台） | 344 B |
| `xbus_bus_t`（8 从站 + 双向 16 帧队列） | 5848 B |
| manifest `limits.heapKb` | 256（本范例实际热路径 0 堆） |

热路径（逐字节解析、重组、重传、采集解析）不做任何分配；manifest
`heapKb` 仅为宿主运行时与未来扩展留余量。

---

## 5. 安全边界

- **grant 最小权限**：只申请实际需要的 `device_io` scope（精确设备
  路径）与自身命名空间 `points.publish`、`command.handle`；不申请宽泛
  tags/egress。`device_io` 需管理员显式批准，自动批准策略不覆盖。
- **fail-closed**：`EDGEC_DEVICE_FDS` 缺失/非法、fd 未打开、路径不在
  allowlist、命中核心端口，全部拒绝并不进行任何总线 I/O（核心侧
  `edge_device_io.c` 拒绝打开；应用侧 `src/main.c` 非零退出）。
- **secret-get 用法**：总线口令、固件验签公钥指纹等敏感值经
  `secret-get` 按 key 读取，不写入 manifest、源码、日志或 kv 明文；
  验签/认证失败与 NAK 同一路径上报失败并回滚，不降级为明文继续。
- **固件透传验签责任划分**：
  - 核心验 `.eapp` 包签名（签名覆盖 payload），未签名入口已堵死；
  - `.eapp` 验设备固件包（本范例：块 CRC16 + 整包 CRC32，激活失败
    不激活；正式设备还需签名/公钥指纹校验与版本回滚保护）；
  - 设备端二次校验（模拟从站自行计算 CRC32、失败拒绝激活、心跳失败
    回滚旧版本）。
- **未签名/无授权裸 IO 绝不开**：WIT 无裸 IO 面；应用不得自行打开
  `/dev/ttyS*`、`/dev/gpiochip*` 或 sysfs。当前原生进程若自行
  `tcsetattr` 属于已知缺面（见第 3 节），应通过后续核心 grant 面收敛，
  而不是在 `.eapp` 中扩散。
- **输入边界**：帧 `len > 64` 拒绝、TLV 长度越界拒绝、分片总长超
  `XBUS_REASSEMBLY_BYTES` 丢弃、固件块/整包大小越界拒绝，均不截断、
  不越界写。

---

## 6. 砍掉的能力与原因

| 砍掉的能力 | 原因 / 后续路径 |
| --- | --- |
| 真硬件 RS485 方向控制（DE/RE 引脚翻转） | 当前无 grant 化 GPIO/串口方向配置面（第 3 节缺面 1/2）；需核心提供 `device_io.serial`/GPIO 面后再接真硬件 |
| 真串口 termios 配置 | 同上；应用自行 `tcsetattr` 无授权边界，本范例只在 loopback 跑 |
| 加密帧 / 认证总线 | 列为扩展点：帧层 TLV 预留类型空间，可加加密 TLV/口令挑战；本范例未实现，避免宣称已加密 |
| 多主总线仲裁 / 多 app 共享总线调度 | 属于跨应用独占与公平性问题，按第 2 节判据必须回核心（`bus.lease` 提案） |
| 亚毫秒硬实时与中断/DMA | ABI 无对应事件面且属内核边界，必须回核心 |
| 语义字典正式注册 | `xbus.env.*` 为临时命名空间；需走 `catalog/semantic-dict/` 评审流程，本范例不改字典/种子 |
| 点表代码生成器 | 明确禁止；采用方案 B（hx + `edge_point_mapping` + 字典）三方校验 |
| 真设备固件签名验签根 | 无核心验签钩子；当前以 CRC + 设备端二次校验演示责任划分，正式信任根按第 3 节缺面 5 提案回核心 |

---

## 7. 参考范例文件

- `examples/extension_apps/southbound-xbus/README.md`
- `examples/extension_apps/southbound-xbus/manifest.json`
- `examples/extension_apps/southbound-xbus/include/xbus.h`
- `examples/extension_apps/southbound-xbus/src/xbus_frame.c`
- `examples/extension_apps/southbound-xbus/src/xbus_master.c`
- `examples/extension_apps/southbound-xbus/src/xbus_slave_sim.c`
- `examples/extension_apps/southbound-xbus/src/xbus_scenarios.c`
- `examples/extension_apps/southbound-xbus/src/main.c`
- `examples/extension_apps/southbound-xbus/tests/test_xbus.c`
- `examples/extension_apps/southbound-xbus/config/edge_point_mapping.yaml`
- `examples/extension_apps/southbound-xbus/tools/check_mapping.py`
- `ci/scripts/check_eapp_ci.py`（`southbound_xbus(root)` 步骤）
- `examples/extension_apps/driver/driver_app.c`（device_io fd 参考）
- `targets/common/product_skeleton/src/edge_device_io.c`（核心 fd 打开与 allowlist）
- `sdk/wit/app.v2.wit`、`sdk/c/edge_app_sdk.c`（host ABI 与 `now()` 毫秒语义）
- `targets/common/product_skeleton/src/edge_app_host_backend.c`（`CLOCK_MONOTONIC` 毫秒实现）
- `catalog/semantic-dict/README.md`、`catalog/semantic-dict/validate_dict.py`
- `targets/iems/mappings/iems_modbus_mapping.yaml`（映射格式参考，未修改）
- `examples/extension_apps/taiqu-algo/`（.eapp 范例与 CI 模式参考）
