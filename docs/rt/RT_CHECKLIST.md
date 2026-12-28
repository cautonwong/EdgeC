# RT 配置检查清单与证据等级

EdgeC 实时基础骨架（Stage 3）：先有可复现的检测与证据采集，再谈
PREEMPT_RT 部署与延迟结论。本清单每一项都标注检查方法、通过判据
与证据等级；没有证据的项只能写「未验证」，不得写「已支持」。

配套工具：

- `tools/rt/rt_detect.py` — 只读检测，输出结构化 JSON（E1）
- `tools/rt/cyclictest_evidence.py` — cyclictest 短时证据采集（E2）；
  工具缺失或运行失败时如实报告，不伪造延迟数字

## 证据等级

| 等级 | 含义 | 可支撑的说法 |
| --- | --- | --- |
| E0 | 口头/文档声称，无实测 | 仅「计划/目标」 |
| E1 | `rt_detect.py` 在目标机实跑输出 | 「该机内核/配置现状为 X」 |
| E2 | cyclictest 短时（分钟级）实跑，有原始 JSON | 「短时空载/轻载延迟量级为 X」 |
| E3 | cyclictest 长时（小时级）+ 代表性负载/压力（hackbench、stress-ng、真实业务负载） | 「负载下延迟上界观察值 X」 |
| E4 | 目标硬件 + 目标内核/配置冻结 + E3 复测 + 配置清单逐项签核 | 「该配置下可承诺延迟预算 X」 |

规则：结论等级不得高于证据等级；E2 短跑不得写成硬实时合格；
开发机/容器结果不得冒充目标机结果（注明机器与内核版本）。

## 1. 内核配置

| 项 | 检查方法 | 通过判据 | 等级 |
| --- | --- | --- | --- |
| PREEMPT_RT | `rt_detect.py` 的 `preempt_rt`（`/sys/kernel/realtime`、uname、`CONFIG_PREEMPT_RT` 三路互证） | `is_rt_kernel=true` 且 basis 非空 | E1 |
| 高精度定时器 | `kernel_config.values.CONFIG_HIGH_RES_TIMERS` | `y` | E1 |
| Tick 模式 | `CONFIG_NO_HZ_FULL` + cmdline `nohz_full=` | 隔离核在 `nohz_full` 列表内 | E1 |
| RCU 回调卸载 | `CONFIG_RCU_NOCB_CPU` + cmdline `rcu_nocbs=` | 隔离核在 `rcu_nocbs` 列表内 | E1 |
| 内核配置可读性 | `kernel_config.source` | 非空；为空时配置项一律记「未知」，不得推断 | E1 |

## 2. CPU 隔离

| 项 | 检查方法 | 通过判据 | 等级 |
| --- | --- | --- | --- |
| 隔离核划分 | cmdline `isolcpus=`（建议 `isolcpus=managed_irq,domain,<cpus>`）+ `cpu.isolated_sysfs` | RT 线程独占核已隔离，系统核与 RT 核不重叠 | E1 |
| 进程亲和 | RT 进程 `sched_setaffinity` 绑隔离核；`rt_detect.py` 的 `sched.affinity_cpus` 仅反映检测进程自身 | RT 进程 affinity 只含隔离核 | E1（目标进程需另测） |
| 频率与闲置 | governor=performance、限制 C-state 深度（cmdline 或 cpuidle 配置） | 无深度 C-state 唤醒抖动源，或已量化其影响 | E1 配置 / E3 影响 |
| SMT 兄弟核 | 隔离核的 SMT 兄弟一并隔离或离线 | 兄弟核无系统负载 | E1 |

## 3. IRQ 亲和

| 项 | 检查方法 | 通过判据 | 等级 |
| --- | --- | --- | --- |
| 默认 IRQ 亲和 | `irq.default_smp_affinity` / cmdline `irqaffinity=` | 默认亲和不含隔离核 | E1 |
| 线程化 IRQ | cmdline `threadirqs`（RT 内核默认）+ `/proc/<pid>/status` 查 `irq/` 线程优先级 | 设备 IRQ 线程优先级低于 RT 控制线程、高于普通负载 | E1 |
| 关键设备 IRQ | 逐个查 `/proc/irq/<n>/smp_affinity_list` | 网卡/现场总线 IRQ 不落隔离核（或专核专绑并计入预算） | E1 |

## 4. 内存锁定（mlock）

| 项 | 检查方法 | 通过判据 | 等级 |
| --- | --- | --- | --- |
| 锁定上限 | `rt_detect.py` 的 `mlock.rlimit_memlock_*` 与 `capabilities.CAP_IPC_LOCK` | 上限足够或具备 CAP_IPC_LOCK；容器需显式放行 | E1 |
| 进程锁定 | RT 进程启动期 `mlockall(MCL_CURRENT\|MCL_FUTURE)` 后预触页（prefault） | 无缺页抖动；锁定失败必须显式报错退出，不得静默降级 | E2 起验证效果 |
| 分配纪律 | RT 路径零动态分配/零文件 IO/零日志格式化 | 代码审查 + 运行时计数 | E0→E3 |

## 5. 调度优先级

| 项 | 检查方法 | 通过判据 | 等级 |
| --- | --- | --- | --- |
| 策略可用性 | `rt_detect.py` 的 `sched.SCHED_FIFO/RR` 优先级范围 | 范围非空（一般 1–99） | E1 |
| 权限 | `capabilities.CAP_SYS_NICE` 或 root / RLIMIT_RTPRIO | RT 进程能设置目标优先级，失败显式报错 | E1 |
| 优先级规划 | 书面规划表：看门狗 > 控制环 > 采集 > 通信 > 后台；避开 99（留给迁移/看门狗类内核线程） | 无优先级反转设计缺陷；共享资源用 PI 互斥量 | E0 规划 / E3 验证 |
| SCHED_DEADLINE | 需设策略才能探测，`rt_detect.py` 明确记为未探测 | 用到时单独实测并记录 runtime/period/deadline | E2 起 |

## 6. 证据采集流程

1. 目标机跑 `python3 tools/rt/rt_detect.py --pretty --out rt_detect.json`（E1）。
2. 装 `rt-tests` 后跑 `python3 tools/rt/cyclictest_evidence.py --duration 60 --out cyclictest.json`（E2）。
   工具缺失/权限失败时 JSON 的 `status` 如实记录，先修环境再测，不补数字。
3. 晋级 E3：小时级 + 代表性负载下复测，保留原始 JSON 与负载说明。
4. 晋级 E4：冻结内核/配置/cmdline，逐项签核本清单，结论注明机器、
   内核版本、配置与证据文件路径。

## 当前状态（如实）

- 本骨架只提供检测与采集工具，尚未在任何 PREEMPT_RT 目标机上取得
  E1 以上证据；开发环境为非 RT 内核时脚本会如实输出
  `is_rt_kernel=false` 与 `tool_missing`，这正是预期行为。
- RT 控制环应用种子见 `catalog/seeds/index.json` 的
  `rt-control-loop`（planned），待目标机证据链建立后再施工。
