# ADR-0021: `stream_ring` 二进制黑匣子（`.elog`）、双有界故障快照与闭环虚拟时钟回放

**状态**：已通过 (Accepted，2026-12-28，按 #645 v2 总规划第七部分 7.2/7.4/7.5
草案落盘，Stage 1 Sprint 3 实施；新增
`components/edge_core/include/elog_writer.h`，扩展
`components/data_plane/point_store/include/point_store.h`）

现场跳闸或通信失步后要能留证，并能在实验室用同一份记录确定性复现。

## 背景

1. `stream_event_t`（64B 定长、无指针）只有内存环（`shmring.h`），
   没有二进制落盘格式：掉电即丢，事后无从复现根因。
2. `point_store` 的过期判定耦合系统时钟：`point_store_read()` 内部直接
   取 `CLOCK_MONOTONIC`，回放历史事件时 stale 语义无法按事件时间复现，
   闭环控制律回放不确定。
3. 外部参考：PX4 ULog 的 16B 头 + 8B 同步魔数 + `'O'` 显式丢包记录 +
   70% 链路带宽配额；ROS 2 rosbag2 Snapshot Mode 的双有界（字节数 +
   时长）双缓冲快照切换。

## 决策

1. **`.elog` 紧凑二进制格式（v1）。**
   - 16B 文件头：7B 魔数 `EDGELOG` + 1B 版本 + 8B `start_ts_ns`
     （小端）。草案的 `appended_offsets[3]` 与 16B 定长头冲突，v1 不设，
     崩溃后追加信息走 `'P'` 记录，格式演进靠版本号。
   - 3B 记录头（`uint16_t len` 小端 + `uint8_t type`）+ 载荷：
     `'F'` 点表/结构定义、`'P'` 定值快照（载荷由调用方定义）、
     `'D'` 直接嵌入 64B `stream_event_t`、`'O'` 显式丢包
     （`uint16_t` 丢包时长 ms + `uint8_t drop_reason`）、
     `'S'` 8B 同步魔数。写端在文件头后与每次缓冲切换时写 `'S'`。
   - 掉电截断恢复：解析器遇到截断/损坏记录时向前扫描下一个完整
     `'S'` 同步记录并从其后恢复，报告跳过字节数；任意字节截断后
     已完整写入的记录仍可读出。
2. **双有界双缓冲快照。**
   - 调用方提供两块等长缓冲；活动缓冲追加记录，字节数将超上限
     （默认目标 4 MB）或缓冲时长超上限（默认目标 120 s，任一先到）
     即 `swap_buffers` 封存快照并切换，封存块经 sink 端口异步落盘
     （sink 由组合根实现，写端不做文件 IO）。
   - 触发事件（`FIRE_STAGE_2`/`EMERGENCY_TRIP`/`.eapp` 崩溃）由调用方
     调 `elog_snapshot()` 立即封存；快照头部补写点表元数据与保护定值
     由调用方以 `'F'`/`'P'` 记录在封存前写入，格式层不耦合 point_store。
   - 记录放不进空缓冲或 sink 失败时计入丢包，下一次成功写入前先补
     `'O'` 丢包记录，丢包不静默。
   - 流式外传受 70% 链路带宽配额令牌桶限速
     （`ELOG_LINK_QUOTA_PERCENT`）；配了链路率时超额快照封存待发，
     `elog_flush_pending()` 在配额恢复后补发，不挤占实时通道。
3. **可注入时钟与虚拟时钟回放。**
   - `point_store` 新增可选 `edge_clock_port_t` 注入
     （`point_store_set_clock()`），默认仍为 `CLOCK_MONOTONIC`，
     `point_store_read()` 的 stale 判定与 `point_store_now_ns()` 走注入
     时钟；既有调用方行为不变。
   - `.elog` 回放器逐条读出记录并把 `'D'` 事件时间戳喂入虚拟时钟
     （`elog_virtual_clock_port()` 适配为 `edge_clock_port_t`），
     同一份 `.elog` 回放两次事件序列与 stale 判定字节级一致。
   - `app_now`（WASM ABI 侧）注入同一时钟端口是后续接线，本 ADR 先
     打通 point_store 与回放器。

## 后果

- 黑匣子留证、截断恢复、双有界快照、70% 配额、虚拟时钟回放均有单测
  锁定（见 `tests/test_elog_replay.c`：写 `.elog` 后回放事件序列一致、
  截断任意尾部后恢复、字节/时长双有界触发快照、配额限速）。
- 写端零动态分配、缓冲与 sink 均由调用方持有；未接线的产品行为不变。
- 组合根接线（sink 落盘路径与轮转、触发源订阅、快照头部 `'F'`/`'P'`
  内容组装、`app_now` 时钟注入）是后续产品级工作，不在本 ADR 宣称
  已完成。
