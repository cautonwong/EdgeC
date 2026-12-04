# DCU 审计任务池（2026-11-30）

来源：`docs/evidence/DCU-AUDIT-2026-11-30/audit.md`、`docs/architecture/00-debt-register.md`、`docs/architecture/09-architecture-refactor-proposal.md`。
状态（2026-12-01）：AUDIT-01/02/05 已合并 main `7a24cba4`；AUDIT-26 已拍板；AUDIT-03 已合并 main `dab83845`；AUDIT-04 已合并 main `e39d3494`（AUDIT 批完成）；D-33 已拍板（DCU/IEMS 双应用平台目标，不写代码）；D-62 已合并 main `97f20f8e`；D-20 已合并 main `a7fcd689`；D-18 已合并 main `2ddf00af`（feat/dcu 已同步 `5663f6d9`）；D-18-tests 补轮 `5663f6d9` 已合并 main `5663f6d9`；D-43 已合并 main `49c7a3ca`（code `d5e4fe11`，evidence `docs/evidence/DCU-D-43/`）；D-56 已合并 main `7636222c`（code `d3aa19f2`，evidence `docs/evidence/DCU-D-56/`）；AUDIT-07 已合并 main `bc628519`（code `830db53f`/`5645bb19`，evidence `docs/evidence/DCU-AUDIT-07/`；行号重定向 `823cf7d3`，doc 两守卫 rc=0）；AUDIT-06 已合并 main `09335b48`（tree 5851；code `0a67298f`、红 `e0f39aaf`、mutation `2e347d6a`、spec `127181e1`、decode `dd927836`，evidence `docs/evidence/DCU-AUDIT-06/`）；attempt 3 窗口确认 ASAN 444/444、mutation 59/59、UBSAN 444/444、acceptance 2/2；TSAN 仅环境限制（sysctl 只读，47 处 unexpected memory mapping，0 race）；auditor 记 `AUDIT-06-final` VERIFIED；AUDIT-27 已合并 main `94bda984`（code `95ce527c`、红 `022039dc`、证据 `70979288`，evidence `docs/evidence/DCU-AUDIT-27/`；合并树 focused 2/2、mutation 红→绿、五项门禁+selftest 绿；catch-up build rc=124 属环境，20:48 窗口 mutation 65/65 通过（含本单）；补交证据合入 main `50faf09b`（merge `b0841387`，`mutation.log` 入库，auditor finding `DCU-AUDIT-27-evidence` 关闭，tree 5871）。
顺序：AUDIT-01 → AUDIT-05 → AUDIT-26 → AUDIT-02 → AUDIT-03 → AUDIT-04 → D-62 → D-20 → D-18 → D-43 → D-56。

工作树与临时产物根（2026-12-01）：`/home/power/worktrees/`；build 目录 `/tmp/edgec-build/<worktree-name>`（overlayfs；`/tmp` 仅用于该 build 根，其他 scratch 仍写 `/home/power/worktrees`）；日志 `/home/power/worktrees/logs`；`/tmp/dcu-*` 旧 worktree 已迁移或删除，证据中的 `/tmp` 历史路径按当时记录。AUDIT-07 的既有构建在 `/var/tmp/edgec-build/dcu-AUDIT-07` 跑完，不重建；此后新构建用 `/tmp` 根。全量 CI/电池每 6 小时统一窗口跑一次，单任务只跑 focused + 相关守卫，其他会话避让。

AUDIT-02/03/04 共用 `targets/dcu/mappings/dcu_698_object_model.c`、`targets/dcu/app/dcu_698_axdr.c`、`targets/dcu/app/dcu_698_appconn.c`，属串行冲突域，按顺序执行，不并行。若要并行，先抽一个只改对象模型/ACL 的共享接线单。

决策（2026-11-30）：operator 拍板“跟标准修，缺源回 DAR 5”。AUDIT-02/03/04 按此执行；AUDIT-01 在 `dcu/AUDIT-01-decode-pool`，AUDIT-05 在 `dcu/AUDIT-05-slot0`。

## AUDIT-01 解码池跨调用回归

| 字段 | 内容 |
| --- | --- |
| 标题 | 修复 `dlt698_decode_data` 在线程池索引非零时拒绝合法数组 |
| 类型 | bug |
| 证据 | `foundation/src/protocol/dlt698_codec.c:805,826-829`；复现 `gdb -q -batch -x /home/power/worktrees/_logs/audit-pool-gdb.txt ./build/tests/test_dlt698_axdr`，ARRAY(5) 后 ARRAY(60) 返回 -1；审计 §3 P0-1 |
| 验收谓词 | 同一线程先解 `ARRAY(5)` 再解 `ARRAY(60)` 返回 0；调用内 68 元素溢出仍返回 -1；新增正反用例和变异守卫 |
| 非目标 | 不扩大 64 项池；不改 `dlt698_data_t` 布局；不引入动态内存 |
| 依赖 | 无 |
| 来源 | `docs/evidence/DCU-AUDIT-2026-11-30/audit.md` §3 P0-1；计划 §12.8 |

## AUDIT-05 slot 0 采样绑定

| 字段 | 内容 |
| --- | --- |
| 标题 | 档案清空或删除后保留终端计量点 slot 0 绑定 |
| 类型 | bug |
| 证据 | `targets/dcu/app/dcu_node.c:276`、`targets/dcu/app/dcu_inventory.c:226-232`、`targets/dcu/app/dcu_698_class_acq.c:421-425`；审计 §3 P0-5 |
| 验收谓词 | 6000 M134 清档案后重新加表，采样仍进需量、统计、停电检测；删除 slot 0 不再静默停止；新增档案变更回归用例 |
| 非目标 | 不改 `MAX_METERS`；不新增全局状态 |
| 依赖 | 无 |
| 来源 | `docs/evidence/DCU-AUDIT-2026-11-30/audit.md` §3 P0-5；计划 §12.8 |

## AUDIT-26 Class 18/19/23 标准一致性拍板

| 字段 | 内容 |
| --- | --- |
| 标题 | 决定 Class 18、19、23 按标准修还是回退成诚实 DAR 5 |
| 类型 | decision |
| 证据 | 审计 §3 P0-2/P0-3/P0-4；标准 `docs/698_parsed.md:4851,8977,8981,9002,9008,4957-4958,4981-4983,5267-5270,5297-5303,5404-5413` |
| 验收谓词 | 在计划 §12.8 写一条拍板记录，列出每类选“跟标准”或“DAR 5”；选跟标准时列出标准帧和 DAR 合同；本单不写代码 |
| 非目标 | 不在本单改实现、改测试或改文档正文 |
| 依赖 | operator 拍板 |
| 来源 | `docs/evidence/DCU-AUDIT-2026-11-30/audit.md` §3；计划 §12.8 |
| 决策结果 | 2026-11-30 operator 拍板“跟标准修，缺源回 DAR 5”；AUDIT-02/03/04 按标准修，属性/方法编号按标准，缺源值回 DAR 5。 |

## AUDIT-02 Class 18 F001 标准一致性

| 字段 | 内容 |
| --- | --- |
| 标题 | 让 F001 的 A3/A4 与 M7/M9/M10 符合标准，或回退成诚实 DAR 5 |
| 类型 | bug |
| 证据 | `targets/dcu/app/dcu_698_file.c:237`、`targets/dcu/app/dcu_698_axdr.c:602-615`、`targets/dcu/mappings/dcu_698_object_model.c:421`；审计 §3 P0-2 |
| 验收谓词 | 标准帧 GET F001 A3/A4、ACTION M7/M9/M10 按拍板结果通过或回 DAR 5；M9 不再空心成功；新增 wire 级正反例和变异守卫 |
| 非目标 | 不实现文件存储、DFU 激活、校验或回滚来源 |
| 依赖 | AUDIT-26 |
| 来源 | `docs/architecture/00-debt-register.md` D-44；`docs/architecture/09-architecture-refactor-proposal.md` §2.4；审计 §3 P0-2 |

## AUDIT-03 Class 23 总加组标准一致性

| 字段 | 内容 |
| --- | --- |
| 标题 | 让 Class 23 的 M1/M3/M4/M5、A2 和 A7..A10 符合标准；缺源回诚实 DAR 5 |
| 类型 | bug |
| 证据 | `targets/dcu/mappings/dcu_698_object_model.c:80-92`、`targets/dcu/app/dcu_698_group.h:23-29`、`targets/dcu/app/dcu_698_group.c:219-234`；审计 §3 P0-3；实现证据 `docs/evidence/DCU-AUDIT-03/` |
| 验收谓词 | 标准帧 M1 清空、M3 添加一个、M4 原子批量、M5 按 TSA 删除；A2 保留总加方向和运算符；A3..A10 保持广告但 GET 恒 DAR 5；`dcu_698_group_sample` 仅内部/测试，不接线上路径；未来有 producer 时另立总加值用例 |
| 非目标 | 不在本单接总加值 producer；不改 Class 23 对象行数量 |
| 残余/处置 | 组满回 DAR 2，标准 DAR 8「越界」需扩展 `edge_slave_plane.h` rc 映射；偏差 `D-AUDIT-03-1` 由后续 rc 映射扩展单复核，不在本单 |
| 依赖 | AUDIT-26；AUDIT-02（共用 object_model/axdr/appconn 串行域） |
| 来源 | `docs/architecture/00-debt-register.md` D-44；`docs/architecture/09-architecture-refactor-proposal.md` §2.4；审计 §3 P0-3 |

## AUDIT-04 Class 19 4300 标准一致性

| 字段 | 内容 |
| --- | --- |
| 标题 | 修正 4300 的 A5/A6 互换和 M5 事件初始化假成功 |
| 类型 | bug |
| 证据 | `targets/dcu/app/dcu_698_devmgr.c:111`、`targets/dcu/mappings/dcu_698_object_model.c:104,437`；审计 §3 P0-4 |
| 验收谓词 | 标准帧 GET 4300 A5 返回子设备 OI 列表、A6 返回规约列表，或按拍板回 DAR 5；M5 真清事件存储或回 DAR 5；新增 wire 级正反例 |
| 非目标 | 不在本单接设备身份、版本、复位或初始化来源 |
| 依赖 | AUDIT-26；AUDIT-03（共用 object_model/axdr/appconn 串行域） |
| 来源 | `docs/architecture/00-debt-register.md` D-44；`docs/architecture/09-architecture-refactor-proposal.md` §2.4；审计 §3 P0-4 |

## D-62 645 地址表随档案刷新

| 字段 | 内容 |
| --- | --- |
| 标题 | 档案增删后刷新 645 地址表，停止按数组下标取旧地址 |
| 类型 | bug |
| 证据 | `targets/dcu/app/dcu_driver_adapter.c:43-71`、`targets/dcu/app/main.c:142`、`targets/dcu/app/dcu_bus_source.c:161-166`；00 D-62 |
| 验收谓词 | 6000 档案增删后，645 请求帧地址与新表一致；新增档案变更用例，改前必红 |
| 非目标 | 不改 645 驱动协议；不改地址格式 |
| 依赖 | 无 |
| 来源 | `docs/architecture/00-debt-register.md` D-62；`docs/architecture/09-architecture-refactor-proposal.md` 缺陷前置 |

## D-20 从站逐点 ACL

| 字段 | 内容 |
| --- | --- |
| 标题 | 从站写路径逐点鉴权，默认拒绝 |
| 类型 | bug |
| 证据 | `components/edge_io/src/engines/slave_engine.c:38-42`；00 D-20 |
| 验收谓词 | 无写权限的点被拒；有权限的点放行；默认拒绝有负例；新增守卫或变异条目 |
| 非目标 | 不新建认证模型；不改 698 Class 20 ACL 表 |
| 依赖 | 无 |
| 来源 | `docs/architecture/00-debt-register.md` D-20；`docs/architecture/09-architecture-refactor-proposal.md` §2.4 与阶段 5 |

## D-18 OI 8000 控制帧经驱动与响应校验

| 字段 | 内容 |
| --- | --- |
| 标题 | OI 8000 遥控帧走驱动编码与响应校验，不再用 raw_io 预拼 |
| 类型 | bug |
| 证据 | `targets/dcu/app/dcu_node.c:726-747`、`components/edge_io/src/requests/req_raw_io.c:29-37`；00 D-18 |
| 验收谓词 | 控制成功只在设备响应校验通过后返回；失败返回错误；端到端测试用假驱动响应；`raw_io` 不再承载控制路径 |
| 非目标 | 不接真实继电器 DO；映射和 DO 未齐前 OI 8000 保持 fail-closed |
| 依赖 | 无；真实 DO 另行立项 |
| 来源 | `docs/architecture/00-debt-register.md` D-18；`docs/architecture/09-architecture-refactor-proposal.md` §2.4 |

## D-43 698 三表同源

| 字段 | 内容 |
| --- | --- |
| 标题 | 对象表、Class 20 ACL、Class 8 参数白名单同源生成或同源校验 |
| 类型 | refactor |
| 证据 | `targets/dcu/mappings/dcu_698_object_model.c:143`、`targets/dcu/app/dcu_698_appconn.c:122,232-236`、`targets/dcu/app/dcu_698_param.h:24-30`；实测对象 155、ACL 150 |
| 验收谓词 | 一处生成或校验三表；对象 155、ACL 150 由同一来源产出；文档计数同源；不一致时守卫变红 |
| 非目标 | 不改对象模型语义；不新增类 |
| 依赖 | 无 |
| 来源 | `docs/architecture/00-debt-register.md` D-43；`docs/architecture/09-architecture-refactor-proposal.md` §2.3 |

## D-56 五个墓碑文件清理

| 字段 | 内容 |
| --- | --- |
| 标题 | 删除 `components/edge_io/src` 下五个一行墓碑文件 |
| 类型 | refactor |
| 证据 | `components/edge_io/src/dcu_poller.c`、`dcu_dynamic_poller.c`、`dcu_inventory.c`、`dcu_router.c`、`dcu_storage.c`，`wc -l` 均为 1，内容指向 `/workspaces/...`；00 D-56 |
| 验收谓词 | 五个文件删除；构建、目标测试和守卫通过；无残留引用 |
| 非目标 | 不移动 `targets/dcu/app` 的真实文件；不改模块边界 |
| 依赖 | 无 |
| 来源 | `docs/architecture/00-debt-register.md` D-56；`docs/architecture/09-architecture-refactor-proposal.md` 阶段 1 |

## AUDIT-07 未采样统计无效时标

| 字段 | 内容 |
| --- | --- |
| 标题 | 无样本统计编码表 49 非法 date_time_s（年 FFFF、其余 FF），不再写全零 |
| 合入 | main merge `bc628519`（code `830db53f`/`5645bb19`，evidence `docs/evidence/DCU-AUDIT-07/`；行号重定向 `823cf7d3`） |
| 类型 | bug |
| 证据 | `targets/dcu/app/dcu_698_stat.c:124-132`；标准 `docs/698_parsed.md:2218-2220`（year=FFFFH，其余=FFH）；对照 `targets/dcu/app/dcu_698_class_event.c:132-137` |
| 验收谓词 | 无样本统计编码 `1C FF FF FF FF FF FF FF`；有样本仍编码公历时标；新增正反用例与 mutation 红/绿 |
| 非目标 | 不改统计累加与编码宽度（AUDIT-06 另单）；不改事件时标语义 |
| 依赖 | 无 |
| 来源 | 审计 §4 P1-2；计划 §12.8 AUDIT-07 |

## AUDIT-06 Class 15 累加值饱和（拍板 A）

| 字段 | 内容 |
| --- | --- |
| 标题 | Class 15 累加和在 INT32_MAX 饱和；按统计周期聚合后再累加，wire 不变 |
| 类型 | bug |
| 决策 | 2026-12-01 拍板：`window_s = max(cycles,1) × OI 基准单位秒数`（2110×60、2111×3600、2112×86400；2113/2114 固定 30d/365d，日历月/年留后续）；`bucket_s = min(15min, window_s)`，默认 15min（1h 仅显式配置，本单先 15min）；TI 只是采样间隔（`docs/698_parsed.md:6732-6741`、`:4582`、`:4634`）；sum=Σ桶均值，avg=桶均值之均值，count=接受样本数；打开桶实时计入。spec `3365d98f` 已批准（2111 wire 88,000/22,000 确认；无自动轮转）；实现 `dd927836`（focused 红/绿/mutation 绿、decode-only 2112/2114；ASAN 由 attempt 3 窗口覆盖） |
| 标准 | `docs/698_parsed.md:4612-4655`（7.3.15 累加平均）：A3＝{OAD，统计周期 unsigned，统计频率 TI}；A2 累加和/平均值为 instance-specific，按 TI 采样、按周期统计，未规定逐样本和。选项 A 成立 |
| 证据 | `targets/dcu/app/dcu_698_stat.c:117-122`（`_scale_i32_x100`）、`:54-87`（每样本累加）、`dcu_node.c:278`（每轮询样本）；M3 解码 `:333-335` 现把 TI 秒当 `period_s` 且忽略统计周期倍数，周期应为 统计周期 × TI（cycles=1 时与现状一致） |
| 验收谓词 | ≥月周期长样本旧实现饱和、A 后不饱和；红测试覆盖 2110 cycles=15（1 桶，sum=avg=22,000）、2111 cycles=1（4 桶，sum=88,000、avg=22,000）、2110 cycles=1（打开桶实时）、2113 cycles=1（2880 桶，sum=633,600、avg=220）；桶边界、count=0、时标回退边界；avg 不得由 count 反算；wire/ACL/对象表零改动；focused ctest + mutation 红/绿 |
| 窗口验证 | attempt 3（2026-12-01T08:43:03Z 至 09:20:16Z，head `09335b48`，日志 `/home/power/worktrees/logs/full-ci/20261201T084303Z/`）：ASAN 444/444（`test_dcu_698_stat` #47 Passed）、UBSAN 444/444、mutation 59/59（AUDIT-06 两条红 rc=8/恢复绿，`arch.log:909-918`）、acceptance 2/2。TSAN 62/444 失败，47 处 `FATAL: ThreadSanitizer: unexpected memory mapping`，0 条 race 报告，`tsan-sysctl.log` 为 Read-only file system；按 AGENTS.md 记环境限制，不阻塞 AUDIT-06，auditor 另记 `TSAN-matrix-attempt3` INCONCLUSIVE。auditor `AUDIT-06-final` VERIFIED（supersedes `AUDIT-06-postmerge` INCONCLUSIVE，`.audit/auditor-verdicts.tsv`）。 |
| 非目标 | 不改 `_put_u32`/DOUBLE_LONG tag；不改 ACL/对象表；不跑全量（6h 窗口） |
| 残余 | 无自动窗口轮转（本单不加）：连续不 M1 时 wire sum 饱和约 2110 c1 67.8 天、2110 c15 2.78 年、2111 c1 2.78 年（88,000/h）、2113 c1 2.82 年；另立 AUDIT-28 决定运行要求或后续自动清零 |
| 依赖 | AUDIT-07（同 `dcu_698_stat.c`，串行；AUDIT-07 合入后从新 main 开 worktree） |
| 来源 | 审计 §4 P1-1；计划 §12.8 AUDIT-06；2026-12-01 拍板 |

## AUDIT-27 6013 任务单元空时标

| 字段 | 内容 |
| --- | --- |
| 标题 | `_put_empty_time` 在 6013 A2 任务单元写 7 个零字节 date_time_s，与表 49 无效时标不一致 |
| 合入 | main merge `94bda984`（code `95ce527c`，evidence `docs/evidence/DCU-AUDIT-27/`；红 `022039dc`、证据提交 `70979288`；merge tree 5870；合并树 focused 2/2、mutation 红→绿、五项门禁+selftest 绿；mutation runner catch-up build rc=124 属环境，20:48 窗口 mutation 65/65 通过（含本单，`arch.log:917-922`、`:973`）；补交证据合入 main `50faf09b`（merge `b0841387`，`mutation.log` 入库，finding `DCU-AUDIT-27-evidence` 关闭，tree 5871）；worktree、分支与 `/tmp/edgec-build/dcu-AUDIT-27{,-asan}` 已清理 |
| 类型 | bug（标准已确认） |
| 标准 | 6013 属性 2 的 12 字段结构中开始/结束时间均为必选 `date_time_s`（`docs/698_parsed.md:8312-8334`、`:8326-8327`）；表 49 规定 year=FFFFH、其余=FFH 为无效（`:2213-2226`）；标准无 NULL/缺省编码，空时标只能是 `1C FF FF FF FF FF FF FF` |
| 证据 | `targets/dcu/app/dcu_698_axdr.c:656-661`（7×0），`:670` 两处调用；实际测试 `tests/test_dcu_698_tasks.c::test_a2_bytes_are_exact`（`_empty_time` :95-98）；spec `1ec9a1fe` |
| 验收谓词 | 红测试先失败（`1c 00…` vs `1c ff…`）；修复改调 `dcu_698_put_invalid_date_time_s`；mutation `DCU-AUDIT-27-empty-time` 红 rc=8/绿；ASAN；实现已合入 `94bda984` |
| 非目标 | 不改 6013 排程语义；不扩 AUDIT-07 范围；`dcu_poller.h:154` 的 6012 全零策略不动 |
| 依赖 | 已满足（attempt 3 窗口 2026-12-01T09:20:16Z 结束） |
| 来源 | AUDIT-07 残余风险 2；审计 P1-2 邻域 |

## AUDIT-28 Class 15 报告窗轮转/复位语义（待决策）

| 字段 | 内容 |
| --- | --- |
| 标题 | 无自动轮转时分钟窗 68 天饱和；需决定主站 M1 定期复位为运行要求，或后续实现窗口边界自动清零 |
| 类型 | decision |
| 证据 | AUDIT-06 spec D6；`_scale_i32_x100` ×100；连续不重置饱和估算：2110 c1 约 67.8 天、2110 c15 约 2.78 年、2111 c1 约 2.78 年（4 桶/h × 22,000 = 88,000/h）、2113 c1 约 2.82 年（220 量级） |
| 验收谓词 | 拍板 A：主站 M1 定期复位写入运行要求（文档/验收）；B：另单实现窗口边界自动清零（红测试 + 守卫），不并入 AUDIT-06 |
| 非目标 | 不在 AUDIT-06 扩范围 |
| 来源 | auditor 2026-12-01；AUDIT-06 残余 |

## D-33 应用平台目标（decision recorded）

| 字段 | 内容 |
| --- | --- |
| 标题 | DCU 与 IEMS 双应用平台目标 |
| 类型 | decision |
| 决策 | Operator 2026-11-30：DCU 和 IEMS 都是应用平台目标，不是二选一。 |
| 验收谓词 | 决策记录在池；`docs/adr` 的 ADR-0012 与 00 的 D-33 由 edgec 统一改；本单不写代码。 |
| 非目标 | 不在 DCU 池实现 app platform；不动 DCU 代码。 |
| 依赖 | 无 |
| 来源 | `docs/architecture/00-debt-register.md` D-33；operator 2026-11-30 拍板 |
