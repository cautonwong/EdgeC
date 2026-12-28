# ADR-0024: `edgeos:app@2.1` WASM 批量 64B 定长切片 ABI、崩溃熔断与 CPU/I/O 分离配额

**状态**：已通过 (Accepted，2026-12-28，按 #645 v2 总规划第七部分
7.2/7.3/7.4/7.5 草案落盘，Stage 1 Sprint 2 实施；增量扩展
`docs/adr/0020-unified-extension-app-platform.md`）

高频微网/储能应用批量读写点位不许再走逐点 JSON；崩溃循环的应用
不许无限重启；死循环插件不许饿死主控，慢串口驱动也不许被误杀。

## 背景

1. `sdk/abi/functions.v2.json` 中 point_read_batch、point_publish_batch、
   stream_pull 的 wasm_symbol 均为 null；WASM 应用只有 v1 单点
   point_read/point_publish，批量只能逐点循环调用。
2. `components/edge_app_host/src/app_host_v2.c` 的 JSON 批量路径硬限
   64 条且逐项 cJSON 解析；point_store 的 point_slot_t 本身已是
   64B 对齐无指针结构体，天然适合作为跨边界二进制切片。
3. 应用崩溃后由产品层按 APP_HOST_RESTART_CAP（5）重启，超限后停留在
   APP_STATE_FAULTED，没有与普通故障区分的熔断隔离态；故障计数是
   「间隔窗口内的连续 streak」，不是 5 分钟滑动窗口。
4. CPU 配额只有 calls/publish 每秒计数，没有区分 CPU 耗时与 I/O
   等待墙钟：慢 I/O 与死循环在墙钟上无法区分。
5. 外部参考：Proxy-Wasm vNEXT 与 Envoy Dynamic Modules 的跨边界
   性能教训、WAMR 线性内存校验 API、Cloudflare Workers 的
   CPU/I/O 分离计费。

## 决策

1. **64B 定长切片 ABI（`sdk/c/edge_app_wasm_abi.h`）。**
   - 新增 edge_wasm_point_slice_t：与 point_slot_t 同为 64B 且
     handle/时间戳/seq/stale_after_ms/value_type/val 偏移一致，但
     不是字节级同构（4..7 为 slice flags 而非 owner_id，38..39 为
     逐项 status 而非 flags+填充，quality 编码顺序亦不同），禁止
     两者直接 memcpy。value_type 编码与宿主 EDGE_VAL_* 对齐
     （1=f64、2=i64、3=u64、4=bool，0/未知值逐项
     EDGE_APP_ERR_INVALID 拒绝发布）。静态断言 64B 与各字段偏移。
     单次最多 256 点 = 16 KB 连续线性内存。
   - 新增 3 个导入：point_read_slice、point_publish_slice、
     stream_pull_slice。它们是 v2 既有 point_read_batch、
     point_publish_batch、stream_pull 的二进制 wasm_symbol 形态，
     在 `sdk/abi/functions.v2.json` 补齐 wasm_symbol（abi_version
     升至 2.1.0），并同步 `components/edge_mgmt/src/edge_wasm_imports.c`
     白名单与 app-host 的 NativeSymbol 注册表；WIT 逻辑名不变。
   - 宿主零拷贝校验契约（app-host 子进程内实现）：先校验
     count 在 1..256，再对 handles 区、slots 区、out 区各做一次
     整段线性内存范围校验与对齐校验，任一越界/未对齐整批拒绝
     （EDGE_APP_ERR_INVALID，零部分写入）；校验通过后直接在客体
     线性内存的切片数组上逐项填充/读取并回填逐项 status，
     不做 JSON 编解码、不逐点字符串查找。纯校验逻辑抽为
     头文件内联函数 edge_wasm_slice_validate()，原生单测覆盖
     长度/对齐/越界拒绝。
   - 现状边界（如实记录）：app-host 子进程与产品进程之间仍走
     SDK JSON 通道逐点转发，本次打通的是 WASM 客体到 app-host
     宿主的二进制切片边界；产品侧 point_store 直达的真零拷贝与
     WAMR 真机批量性能（200 点较 v1 循环下降 10 倍的验收门禁）
     未测，不宣称已达，待目标板卡微基准验证。
2. **崩溃熔断隔离态 APP_STATE_QUARANTINED。**
   - app_state_t 新增 APP_STATE_QUARANTINED（值 5，既有值不变，
     注册表持久化兼容）。纯逻辑在
     `components/edge_app_host/include/app_host_quarantine.h`：
     5 分钟滑动窗口崩溃时间戳环，窗口内崩溃超过
     APP_HOST_RESTART_CAP（5）次即判定熔断（前 5 次允许重启，
     与既有重启上限语义一致）。
   - edge_app_mgr_report_fault() 接入滑窗计数：窗口内第 6 次崩溃
     转入 QUARANTINED（此前为 FAULTED 并允许产品层重启），
     产品层重启门（restart_count 不超过 cap）与开机恢复扫描
     跳过 QUARANTINED，停止拉起。滑窗时间戳取 CLOCK_MONOTONIC
     （只量间隔，不受 NTP 校时回拨/前跳影响；last_fault_ms 同为
     单调毫秒）。人工 start 或新版本 upgrade 清除滑窗与计数后
     恢复（复位路径；upgrade 成功后 QUARANTINED/FAULTED 按
     desired_state 回到 RUNNING/STOPPED，失败回滚保留隔离态）。
   - 滑窗时间戳环为管理器进程内状态；QUARANTINED 状态本身经
     注册表持久化，产品进程重启后仍隔离、不会被自动拉起。
3. **CPU/I/O 分离计费最小闭环。**
   - app_host_quarantine.h 提供 CPU 计量：以
     CLOCK_THREAD_CPUTIME_ID 记 CPU 耗时、CLOCK_MONOTONIC 记
     墙钟，I/O 等待 = 墙钟 - CPU（钳制非负）。判定纯函数
     app_cpu_meter_verdict()：单次回调 CPU 超预算（默认 20 ms）
     判 CPU 超限，墙钟超独立超时判墙钟超限，两者分开报告，
     慢 I/O 不误判为 CPU 死循环。
   - app_host_v2_dispatch() 对每个 v2 处理器做 CPU/墙钟计量并
     累计到 server 计数（cpu 总量、I/O 等待总量、CPU 超预算
     次数），经 app_host_runtime_cpu_counters() 可查。本次只
     计量与计数、不中断执行；WAMR epoch/fuel 硬中止与 25 ms
     内中止死循环的验收门禁待真机验证，不宣称已达。

## 后果

- WASM 应用可一次批量读/写 256 点、批量拉流事件，客体侧零 JSON；
  非法切片（超长、未对齐、越界）在宿主校验层整批拒绝。
- 崩溃循环应用在 5 分钟内第 6 次崩溃后进入隔离态并停止重启，
  与普通单次故障的 FAULTED 区分，运维可据状态定位。
- CPU 与 I/O 等待分开计量后，配额策略可只惩罚 CPU 死循环；
  硬中止能力留待 WAMR 真机验证后另行决策。
