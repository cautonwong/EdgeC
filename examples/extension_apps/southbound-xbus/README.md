# southbound-xbus — 专有多从站半双工串行总线主站 .eapp 范例

面向「不支持的、新的、复杂的南向设备接入」的可运行范例：一条自拟的
多从站半双工串行总线 **XBus**（环境/气体传感节点阵列主站），完整演示
帧层流式解析、分片重组、超时重传、广播发现与地址冲突处理、参数下发/
回读/回滚、固件分块透传/校验激活/回滚/断点续传、断线重连与主站重启
恢复、广播校时与偏差告警，以及 TLV → 点位语义映射的三方一致性校验。

纯 C11，零堆分配，全部静态有界缓冲，`-Wall -Wextra -Werror` 零告警。
CI 不连接真硬件：从站模拟器与主站逻辑在同一进程内通过字节队列
loopback 真跑；传输层与故障注入套件用 pty、socketpair 与 127.0.0.1
临时端口 TCP loopback 真跑 fd I/O。`src/main.c` 无参数时经
`EDGEC_DEVICE_FDS` 的第一个 live granted fd 真跑主站 discover/collect。

## 文件

| 路径 | 说明 |
| --- | --- |
| `manifest.json` | ABI v2 manifest（id `southbound-xbus`，version 1.1.0，native，device_io capability） |
| `include/xbus.h` | 协议常量、数据结构、`XBUS_POINTS` 语义点表、内存上界 |
| `include/xbus_transport.h` | fd 传输抽象：配置、统计、链路状态机、主站胶水 `xbus_link_t` |
| `src/xbus_frame.c` | CRC16-CCITT-FALSE / CRC32、TLV、帧编码、逐字节流式解析 |
| `src/xbus_master.c` | 主站状态机：发现/采集/参数/固件/校时/探活恢复/持久化 |
| `src/xbus_slave_sim.c` | 多台模拟从站、故障注入、字节队列 loopback 总线（含 `xbus_bus_dispatch`） |
| `src/xbus_scenarios.c` | 25 个 loopback 场景（test 与 main --selftest 共用） |
| `src/xbus_transport.c` | 串口/流式 socket 配置、写全量/读超时、退避重连状态机 |
| `src/main.c` | .eapp 入口：`--selftest` 或经 granted fd 真跑 discover+collect |
| `tests/test_xbus.c` | 场景套件独立二进制入口 |
| `tests/test_xbus_transport.c` | 17 个 fd 传输/故障注入场景（pty/socketpair/TCP） |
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
    $PKG/src/xbus_slave_sim.c $PKG/src/xbus_transport.c \
    $PKG/tests/test_xbus_transport.c -o /tmp/test_xbus_transport
/tmp/test_xbus_transport

gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I$PKG/include $PKG/src/xbus_frame.c $PKG/src/xbus_master.c \
    $PKG/src/xbus_slave_sim.c $PKG/src/xbus_transport.c \
    $PKG/tests/test_xbus_transport.c -o /tmp/test_xbus_transport_san
/tmp/test_xbus_transport_san

gcc -std=c11 -Wall -Wextra -Werror -I$PKG/include \
    $PKG/src/xbus_frame.c $PKG/src/xbus_master.c \
    $PKG/src/xbus_slave_sim.c $PKG/src/xbus_scenarios.c \
    $PKG/src/xbus_transport.c $PKG/src/main.c -o /tmp/southbound-xbus
/tmp/southbound-xbus --selftest
/tmp/southbound-xbus            # 无 EDGEC_DEVICE_FDS 时 fail-closed，退出码非零
EDGEC_DEVICE_FDS=99 /tmp/southbound-xbus   # 假 grant / 未打开 fd 非零退出

python3 $PKG/tools/check_mapping.py
python3 $PKG/tools/check_mapping.py --selftest
```

CI 接线：`ci/scripts/check_eapp_ci.py` 的 `southbound_xbus(root)` 一步
（manifest schema + loopback/transport 套件普通与 ASAN/UBSAN 构建运行 +
main 构建后 `--selftest` 与无 grant/假 grant 非零校验 + mapping 正反校验）。

## 传输层设计（`xbus_transport.{h,c}`）

- **fd 所有权**：`xbus_transport_init` 成功即接管 fd 所有权，`close()` 关闭
  该 fd；init 失败不接管，由调用方关闭。reconnect 回调返回的新 fd 经配置
  失败会被立即 `close()`，视为本次重连失败继续退避。
- **无裸 IO 后门**：传输层永不 `open()` 设备路径、永不 `connect()` 地址；
  只接受调用方授予/已连接的 fd 或调用方 reconnect 回调提供的新 fd。
- **配置与 fail-closed**：`AUTO`/`SERIAL`/`STREAM`；标准 `Bxxx` 表
  9600..921600（表外拒绝）、data_bits 7/8、parity N/E/O、stop 1/2。
  `fstat` 拒绝普通文件/目录/非 tty 非 socket；`SERIAL` 要求 `tcgetattr`
  成功并设 raw（关 ICANON/ECHO/ISIG/IEXTEN/IXON/ICRNL/OPOST, VMIN=0,
  VTIME=0, CLOCAL|CREAD）后 `tcflush`；`STREAM` 要求非 tty，`tcp_nodelay`
  走 `setsockopt(TCP_NODELAY)`（失败即错误；AF_UNIX socketpair 测试用 0）。
  fd 设 `O_NONBLOCK` + `FD_CLOEXEC`（保留其余 flags 位）。`rs485` 请求
  `ioctl(TIOCSRS485, SER_RS485_ENABLED)`，失败即 init 错误（pty 上必失败，
  不静默忽略）。不支持的 baud/组合全部错误返回。
- **tx/rx**：`tx` 为 write-all + `poll(POLLOUT)` + `write_timeout_ms`
  真实单调时钟 deadline，EINTR 重试、部分写续写，超时返回
  `XBUS_TR_ERR_TIMEOUT` 并计入 `stats.tx_timeouts`；EPIPE/ECONNRESET/EIO
  转 link-down。`rx` 用 `poll(POLLIN)`，返回 >0 / 0 超时 / 负错误；
  `read()==0`（EOF）、POLLHUP/POLLERR、EIO/ECONNRESET 置 link-down 并返回
  `XBUS_TR_ERR_LINK_DOWN`；DOWN 后再次 `rx` 立即返回错误，不暗转、不忙循环。
- **链路状态机与退避**：DOWN 后按 `backoff_initial_ms` 翻倍、封顶
  `backoff_max_ms` 调度重试；`tick(now_ms)` 使用注入时钟（虚拟时钟可确定
  性测试退避时序），tx/rx 超时使用真实 `CLOCK_MONOTONIC`。有
  reconnect 回调时到点调用，返回新 fd 并配置成功则关旧 fd、置 UP、
  重置退避与 `stats.current_backoff_ms=0`；配置失败关新 fd 继续退避。
  无回调时：SERIAL 在原 fd 上 `tcflush`+重配尝试恢复；STREAM 保持 DOWN
  （不假装恢复）。统计字段：`tx_bytes/rx_bytes/tx_timeouts/link_down_events/
  reconnect_attempts/reconnect_success/current_backoff_ms`。
- **主站胶水**：`xbus_link_t { master*, transport* }`；
  `xbus_link_tx` 适配 `xbus_master_init` 的 tx 签名；`xbus_link_pump(now_ms)`
  将 rx 可用字节逐字节喂主站、推进 transport tick 与 master tick，返回
  link 状态。主站超时/重传状态机未改。
- **生产入口**：`src/main.c` 无参数时保留 `EDGEC_DEVICE_FDS` 严格校验
  （fd 4..15、逗号分隔、至少一个 live），取第一个 live fd 走
  `AUTO` + 默认 115200 8N1，真实单调时钟跑 discover 与每从站一轮
  collect；`XBUS_RUN_DEADLINE_MS` 总 deadline 默认 5000，非法值
  fail-closed。打印每从站样本与 link stats，成功 exit 0 否则非零。
  main 不注册 reconnect 回调（grant fd 断了即报错退出）。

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

## fd 传输与故障注入场景（17 项全 PASS）

`tests/test_xbus_transport.c` 单进程单线程 pump 循环，主站侧走
transport + link pump，peer 侧 harness 读主站帧入 `xbus_bus_dispatch`
再经可选故障变换写回 peer fd；虚拟 `now_ms` 每 pump +1ms，真实 poll
timeout 1ms：

1. pty 串口 115200 8N1：tcgetattr 回读波特率/CS8/无校验/raw 标志，经 pty
   discover+collect 成功且样本值正确。
2. 非法配置 fail-closed：表外 baud、data_bits=9、非法 parity、非法
   stop_bits、零超时/零退避、max<initial 全部 init 错误。
3. fd 类型不匹配：SERIAL 配 socketpair、STREAM 配 pty、普通文件、目录
   全部错误。
4. socketpair STREAM discover+collect+param_set 成功（影子/从站参数一致）。
5. TCP 127.0.0.1 临时端口 loopback，tcp_nodelay=1（getsockopt 回读）
   discover+collect 成功。
6. 半包：响应逐字节滴漏，collect 成功且无重传。
7. 噪声：响应前注入垃圾（含假 SOF 0x7E+坏 len），collect 成功，
   parser `noise_bytes>0` 且坏 len 重同步。
8. 线上 CRC 损坏一次：翻转响应一字节，主站重传后 collect 成功
   （`retransmits>0`、`crc_dropped>0`）。
9. 断链+重连自愈：collect 中 peer 关闭 -> `link_down_events>0`；
   reconnect 回调给新 socketpair -> 退避后重连成功 -> 再次 collect 成功，
   地址/影子/从站表保留且不重新 discover。
10. 退避时序（虚拟时钟确定性）：前 3 次 cb 返回 -1，验证尝试时刻
    1010/1030/1070/1110、间隔 10→20→40→封顶 40，成功后 backoff 重置 0。
11. EOF/HUP：peer shutdown/close 后 rx 返回 link-down；重复 100 次立即
    返回错误（不阻塞/不忙循环），事件只计一次，tx 也立即返回 down。
12. 写阻塞超时：缩小 socket 缓冲且 peer 不读，64KB tx 以 200ms 真实
    deadline 返回超时（耗时 >=190ms 且 <2s，不挂死），drain 后 tx 可完成。
13. rs485 请求在 pty 上 `TIOCSRS485` 失败 -> init 错误（fail-closed）。
14. 固件透传经 TCP：256B 镜像升级成功，`fw_running` 更新为 0x0101，
    8 块全部镜像一致。
15. 无 cb 的 STREAM 断链保持 DOWN：多次 tick 不假恢复，`link_up()==0`，
    `reconnect_attempts==0`。
16. 主站重启+传输重建：kv 影子恢复后经新 socketpair/新 transport
    collect 成功，地址表/影子/样本正确（场景 25 的 fd 版）。
17. init 失败回滚 fd flags：socketpair(AF_UNIX) 上 `tcp_nodelay=1` 必失败，
    失败后 `O_NONBLOCK`/`FD_CLOEXEC`（完整 F_GETFL/F_GETFD）恢复为 init 前值。

## 能力清单（manifest）

- `device_io`：总线串口 fd 由 launcher 经 `EDGEC_DEVICE_FDS`（fd 4..15）
  授予；没有授权/假 grant/fd 无效时 `src/main.c` fail-closed 非零退出。
  有 live grant 时取第一个 fd（AUTO 探测串口/流式 socket，默认 115200
  8N1）经传输层真跑 discover + 每从站 collect，总 deadline 由
  `XBUS_RUN_DEADLINE_MS` 控制。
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
| `xbus_transport_cfg_t` | 32 B |
| `xbus_transport_stats_t` | 40 B |
| `xbus_transport_t` | 128 B |
| `xbus_link_t` | 16 B |

## 非目标

- 不连接真硬件；真 RS485 方向控制仍依赖硬件驱动的 `TIOCSRS485` 支持：
  传输层已按配置请求该 ioctl，硬件/pty 不支持时 init 明确失败退出
  （fail-closed 暴露，不静默忽略），但未在真 RS485 硬件上验收。
- 不实现加密帧、多主总线仲裁（判据见指南）。
- 不生成点表、不改 `catalog/semantic-dict`、不改 `sdk/wit`。
- **host ABI 缺口（未解决，仍待 host 侧）**：
  - grant 重发：传输层/主站已支持 reconnect 回调接新 fd，但 host 侧
    `EDGEC_DEVICE_FDS` 没有断链后重发 grant 或重连通知机制，故
    `src/main.c` 不注册回调，grant fd 断了即报错退出；
  - 串口参数元数据下发：波特率/数据位/校验/停止位/rs485/tcp_nodelay
    目前由产品侧默认（115200 8N1 AUTO），host manifest/grant 尚无对应
    参数元数据下发通道；
  - TCP endpoint grant：host 尚无对 TCP 设备 endpoint 的授权/连接下发
    机制；传输层只接受已连接的 STREAM fd 或回调 fd，自身不 connect。
  这些 host 侧缺口未宣称已解决。
