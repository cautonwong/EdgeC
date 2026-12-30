# APP-POINT-SHM-627：.eapp point 共享内存热路径（#627 lever 1）

状态：实现完成，focused 测试与基准实测如下；等 Gemini 复审，不自合。

## 设计（最小真实闭环）

- 每 app 一条通道：两个 sealed memfd 段 + 一个 wake eventfd，布局契约单点
  定义在 `sdk/c/edge_app_point_shm.h`，host 与 C SDK 共用。
  - 读段 host RW / app `PROT_READ`：header（grant generation、统计）+
    每 resolved handle 一个 64B slot（seqlock + FNV 校验）。app 物理上
    写不了，slot 即 host 已授权的证明。
  - 发布段 host RW / app RW：256 条 SPSC ring（commit 序号 + 校验）+
    eventfd 唤醒。app 可写任意内容，host drain 时逐条复检
    commit/校验/generation/kind/quality，再走与 JSON publish 完全相同
    的授权路径（`host_publish`，含 rate debit 与 history），不合格丢弃计数。
- Fail-closed 回落 JSON/UDS（任一不满足即回落，JSON 在 host 重新授权）：
  attach 校验 magic/layout 版本/尺寸/seal；本地读要求 slot generation
  等于 header grant generation、seqlock 稳定、校验通过、host 刷新年龄
  ≤ `EDGE_APP_POINT_SHM_READ_TTL_MS`（10ms）；ring 发布要求 slot 已被
  host 标记 publish-ready（一次同步 JSON publish 成功后才标记，首发
  错误仍同步暴露）、generation 当前、ring 有空位；text 值走 JSON。
- 刷新来源：resolve（记 slot）、JSON read/publish（含 batch）成功、
  point_store dirty drain 镜像（复检 tags.read 授权后刷新读 slot）。
  因此本地读的陈旧上界是 10ms TTL；慢读者自动回落精确 JSON 读。
  授权撤销靠 generation：撤销后 slot generation 不再匹配，下一次
  host 调用同步 header generation；本地读至多在 TTL 窗口内服务旧值。
- 接入范围（不假装）：C SDK 自动 attach（runtime 经 env 传 fd）；
  runtime 仅 direct-spawn（sidecar fd 4/5/6、app-host dup 继承）创建
  通道。launcher 沙箱路径暂不传段 fd——沙箱把 fd 3 之后每个继承 fd
  列进 `EDGEC_DEVICE_FDS`，段 fd 会污染 device-fd 契约，待沙箱学会
  排除后再接；launcher app 继续走 JSON，行为不变。通道创建失败
  只记 warn，JSON 照常。（后续：沙箱透传已补齐，见
  docs/evidence/IEMS-EAPP-DEMAND-CONTROL/summary.md。）
- 并发：host slot 写者有两条线程（loop 线程 refresh、dirty drain
  线程镜像），用通道内 mutex 串行化 seqlock 写；drain 每 pass 有界
  64 条，service 循环至多 16 pass 且余量 re-wake（仅在有进展时，
  伪造 head 无 commit 不自旋）。

## 基准实测（tests/bench_app_point_hotpath.c）

真实 `app_host_server` + product ports（loop 线程）对真实 C SDK，
同 store/grants 两台 server：一台无通道（纯 JSON/UDS 基线），一台有。
本机（共享 CPU）连跑 5 次取中位，原始值见 PR 描述：

| 操作 | JSON/UDS | shm | 倍数 |
| --- | --- | --- | --- |
| point_read（20000 次） | 59,018 ns/op | 224 ns/op | ~264× |
| point_publish（20000 次） | 59,677 ns/op | 5,224 ns/op（持续，ring+JSON 混合） | ~11× |
| point_publish ring 入队（256 burst） | — | 1,335 ns/op | ~45×（对 JSON） |

说明：持续发布时生产者跑赢 256 ring，约 98% 走 ring、其余 JSON
背压回落，dropped=0、末值正确；burst 入队含每条一次 eventfd write
（可优化为空 ring 才写，需 seq_cst Dekker 式握手，留作后续）。
本地读 slot 扫描为线性（cap 256），基准中目标 slot 在表头；
满表最坏扫描未测。

复现：构建 `bench_app_point_hotpath` 目标后直接运行（非 ctest，
时序断言不进 CI）。

## 测试

`tests/test_app_point_shm.c` 6 例：本地读与回落（未刷新/未知 handle/
TTL 过期/generation 撤销）、发布 ring 与伪造条目丢弃、未 seal 段
attach 拒绝、200 条 burst pending/drain 分批、partial env offer
忽略且不关 fd、全栈（server+product ports 对 fork 子进程 SDK：
1 次 JSON 预热 + 50 次本地读、dirty 镜像后 TTL 回落精确读、
1 次同步发布 + 200 条 ring 发布全 applied、撤销后读被拒）。

同批小修：`acceptance/iems/tests/test_iems_transport.py` 台架首帧
等待至 `WAIT_S`（启动竞态下「还没发」不再误判「没走这个传输」）。
