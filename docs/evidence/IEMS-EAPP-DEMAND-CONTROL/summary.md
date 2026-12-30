# IEMS-EAPP-DEMAND-CONTROL：iEMS 领域 .eapp + launcher 沙箱热路径

状态：实现完成，focused 测试与门禁实测见 PR 描述；等 Gemini 复审，不自合。
基线 origin/main 2969c0d7（#669/#670/#671 已合入）。

## 1. launcher 沙箱共享内存热路径（补齐 #627 缺口）

此前 runtime 仅 direct-spawn 创建 point-shm 通道，launcher 沙箱把
fd 3 之后每个继承 fd 列进 `EDGEC_DEVICE_FDS`，段 fd 会污染
device-fd 契约。本批：

- 协议：`EDGEC_LAUNCH_FLAG_POINT_SHM`（flags bit 1，wire 结构不变）。
  置位时最后三个 client fd 为 shm read/publish/wake trio（device fd
  之后）；daemon 追加的 egress proxy fd 仍在最末。`validate_spec`
  拒绝 flag 置位但 fd_count < 4 的规格。
- 沙箱：纯函数 `launcher_build_fd_env()` 从映射后布局铸 env——trio
  与 proxy 排除出 `EDGEC_DEVICE_FDS`，trio 导出为
  `EDGEC_POINT_SHM_READ_FD/PUBLISH_FD/WAKE_FD`（与 direct-spawn
  完全一致，C SDK 自动 attach）。布局非法（重叠/重复/含 fd 3/越界）
  拒绝 spawn，不错标 fd。client 自带 trio env 名被
  `edge_launcher_env_entry_valid` 拒绝，只有沙箱能铸。
- runtime：恒创建通道；launcher spawn 时 trio 附在 device fd 之后，
  预算须给 egress proxy 留一槽（fd_count + 3 ≤ 12）。超预算只不传
  fd、app 走 JSON（fail-closed，热路径永不让 launch 失败）；通道
  本体保留（server wake poll 持有其 fd，无人 attach 的通道是惰性的）。
- 回落保持：attach 校验、TTL、generation、ring 复检等 #627 的
  fail-closed 语义全部不变；无 flag 的旧 client 行为不变。

验证：`test_edge_launcher` 新增纯布局正反例、spec/env 拒绝、真
launcher 探针（device fd 与 trio 并存：`EDGEC_DEVICE_FDS=4`、trio
env 5/6/7、mmap 读段/写发布段/eventfd 唤醒、fd 8..15 关闭）；
`test_device_io_opener` 断言 runtime 附 trio 置 flag、9 个 device
fd 时超预算回落不置 flag。

## 2. iems-demand-control .eapp（种子目录形态，runnable 硬规则）

`catalog/seeds/iems-demand-control/`：需量控制 / 防逆流 / 峰谷调度
完整 .eapp（native ABI v2），不进 iems 主二进制。

- 纯决策核 `demand_control.c`：峰谷基线 → 需量叠加（超限放电、
  释放带锁存、近限禁充）→ 防逆流上限（预测关口 ≥ 裕度、已逆流
  强制吸收、满电无法吸收置 `export_unresolved`）→ SOC 门 →
  限幅/死区/爬坡（保护动作绕爬坡）；无效输入立即待机。
- 外壳每 tick 读 `GRID_KW/DEMAND_KW/SOC_PCT/SECOND_OF_DAY`，发布
  `app.iems-demand-control.pcs_target_kw`（正放负充）+ reason 日志；
  坏质量发布待机 0。SDK 点读/发布自动走共享内存热路径（含沙箱）。
- runnable 三证据入 CI：manifest-schema + gcc-run 决策核手算断言
  + eapp-host-run fake host 四 tick 断言（谷充 -60 / 需量爬坡 40 /
  防逆流上限 40 / 坏质量待机 0），并登记 `check_eapp_ci` 样本门。
  种子数 15→16，cap 与 README/legend 同步。
- 诚实边界：默认时段表/限值为示例工商业形态，上站须按电价表与
  PCS 额定重整定；不声称替代 iems 协调器真机闭环。

## 3. rt-control-loop 升级

限幅（输出钳位 + slew）、死区、保护（非有限测量安全输出+冻结
积分、条件积分抗饱和+积分钳位、连续 deadline miss 跳闸与恢复）。
默认配置保持原冒烟数学不变；host 测试逐项断言。不声称实时能力
（仍以 docs/rt/RT_CHECKLIST.md E1/E2 为门）。

## 体积

种子 .eapp 不链接进 iems 主二进制；runtime/launcher 增量为小函数
级。iems Release 体积实测见 PR 描述（预算 4,096 KiB，waiver
ceiling 以 check_product_budgets 为准）。
