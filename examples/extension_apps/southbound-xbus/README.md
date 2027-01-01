# southbound-xbus — 专有多从站半双工串行总线主站 .eapp 范例

面向「不支持的、新的、复杂的南向设备接入」的可运行范例：一条自拟的
多从站半双工串行总线 **XBus**（环境/气体传感节点阵列主站），完整演示
帧层流式解析、分片重组、超时重传、广播发现与地址冲突处理、参数下发/
回读/回滚、固件分块透传/校验激活/回滚/断点续传、断线重连与主站重启
恢复、广播校时与偏差告警，以及 TLV → 点位语义映射的三方一致性校验。

纯 C11，零堆分配，全部静态有界缓冲，`-Wall -Wextra -Werror` 零告警。
CI 不连接真硬件：从站模拟器与主站逻辑在同一进程内通过字节队列
loopback 真跑；`src/main.c` 只做参数解析与 device fd fail-closed 检查。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 manifest（id `southbound-xbus`，native，device_io capability） |
| `include/xbus.h` | 协议常量、数据结构、`XBUS_POINTS` 语义点表、内存上界 |
| `src/xbus_frame.c` | CRC16-CCITT-FALSE / CRC32、TLV、帧编码、逐字节流式解析 |
| `src/xbus_master.c` | 主站状态机：发现/采集/参数/固件/校时/探活恢复/持久化 |
| `src/xbus_slave_sim.c` | 多台模拟从站、故障注入、字节队列 loopback 总线 |
| `src/xbus_scenarios.c` | 25 个 loopback 场景（test 与 main --selftest 共用） |
| `src/main.c` | .eapp 入口骨架：`--selftest` 或无参数 device fd 检查 |
| `tests/test_xbus.c` | 场景套件独立二进制入口 |
| `config/edge_point_mapping.yaml` | hx edge_point_mapping 风格映射样例 |
| `tools/check_mapping.py` | 代码表 / YAML / manifest 三方一致性校验（含 `--selftest`） |

## 构建与运行

```bash
PKG=examples/extension_apps/southbound-xbus
gcc -std=c11 -Wall -Wextra -Werror -I$PKG/include \
    $PKG/src/xbus_frame.c $PKG/src/xbus_master.c \
    $PKG/src/xbus_slave_sim.c $PKG/src/xbus_scenarios.c \
    $PKG/tests/test_xbus.c -o /tmp/test_xbus
/tmp/test_xbus

gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I$PKG/include $PKG/src/xbus_frame.c $PKG/src/xbus_master.c \
    $PKG/src/xbus_slave_sim.c $PKG/src/xbus_scenarios.c \
    $PKG/tests/test_xbus.c -o /tmp/test_xbus_san
/tmp/test_xbus_san

gcc -std=c11 -Wall -Wextra -Werror -I$PKG/include \
    $PKG/src/xbus_frame.c $PKG/src/xbus_master.c \
    $PKG/src/xbus_slave_sim.c $PKG/src/xbus_scenarios.c \
    $PKG/src/main.c -o /tmp/southbound-xbus
/tmp/southbound-xbus --selftest
/tmp/southbound-xbus            # 无 EDGEC_DEVICE_FDS 时 fail-closed，退出码非零

python3 $PKG/tools/check_mapping.py
python3 $PKG/tools/check_mapping.py --selftest
```

CI 接线：`ci/scripts/check_eapp_ci.py` 的 `southbound_xbus(root)` 一步
（manifest schema + 普通构建运行 + ASAN/UBSAN 构建运行 + mapping 正反校验）。

## 协议摘要

```text
[AA AA 可选前导(当噪声跳过)] | 7E | addr | ctrl | len | payload(TLV...) | CRC16 BE
addr: 0x00 广播 | 0x01..0xF0 从站 | 0xFF 未分配
ctrl: bit7 响应 | bit6 MORE 分片 | bit5-4 功能组 | bit3-0 seq
len <= 64；CRC16-CCITT-FALSE 覆盖 addr..payload
```

功能组：管理（发现/分配地址/时钟/心跳）、采集（响应可分片）、
参数（下发/回读/回滚）、固件（查询位图/分块/校验激活/版本/回滚）。

## 必须实现的能力与场景（25 项全 PASS）

流式解析 4 项：噪声重同步、半帧等待+连续帧、len 超限重同步、CRC 损坏
丢弃；发现/冲突 3 项：广播发现分配、冲突检出隔离并重分配其一、冲突
未解决拒绝采集；采集/重组 6 项：分片成功、缺片超时整组丢弃、重复片
去重、乱序丢弃、seq 不匹配丢弃、重复响应去重；重传/恢复 2 项：重传
耗尽判离线+周期探活恢复、掉线恢复后重新校时与参数影子核对；校时 1 项：
偏差超阈告警；参数 3 项：成功提交影子表、回读不一致回滚、NAK 回滚；
固件 5 项：升级成功、块 CRC 错只重传该块、整包 CRC 失败不激活、激活后
心跳失败自动回滚、断点续传只补缺块；主站重启恢复 1 项：从 kv 影子表
恢复地址表，不重新冲突分配。映射三方不一致由 `tools/check_mapping.py
--selftest` 四项篡改用例覆盖。

## 能力清单（manifest）

- `device_io`：总线串口 fd 由 launcher 经 `EDGEC_DEVICE_FDS`（fd 4..15）
  授予；没有授权时 `src/main.c` fail-closed 非零退出。
- `points.publish`：`app.southbound-xbus.{temperature,humidity,gas_ppm,supply_voltage}`。
- `command.handle`：参数下发/固件传输/回滚命令入口。
- `log`、`tags.read=[]`、`tags.write=[]`（点位不来自 host tag）。
- `contributes.telemetry.points` 与 `XBUS_POINTS` / YAML 映射三方一致。

## 语义映射

代码 `XBUS_POINTS(X)`（`include/xbus.h`）、`config/edge_point_mapping.yaml`
与 `manifest.json` 三方必须一致（点位名、单位、缩放、TLV type、
semantic_id 唯一、发布点名）。`semantic_id` 使用自拟命名空间
`xbus.env.*`，**须经 `catalog/semantic-dict/` 流程注册后才算正式语义**；
本范例不修改字典或 catalog 种子。

## 内存上界（x86_64 实测 `sizeof`，全部静态，零 malloc）

| 项目 | 上界 |
| --- | --- |
| 单帧最大编码长度 | 70 B（SOF+addr+ctrl+len+64 payload+CRC16） |
| 解析器缓冲 | 70 B |
| 分片重组 | 4 片 × 64 B = 256 B |
| 固件镜像 | 256 B（8 块 × 32 B） |
| 参数组 | 4 × u16 = 8 B |
| `xbus_master_t` | 1704 B |
| `xbus_slave_t`（每台） | 344 B |
| `xbus_bus_t`（8 从站 + 双向 16 帧队列） | 5848 B |
| 总线队列帧 | 96 B/槽 × 16 × 2 方向 |

## 非目标

- 不连接真硬件、不做真 RS485 方向控制（见指南「砍掉的能力」）。
- 不实现加密帧、多主总线仲裁（判据见指南）。
- 不生成点表、不改 `catalog/semantic-dict`、不改 `sdk/wit`。
