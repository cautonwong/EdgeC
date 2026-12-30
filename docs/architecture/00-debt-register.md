# 00 债务登记

状态：2026-11-30，基线 `main@bb8f81ae`。已修复条目保留状态与证据；重构顺序与验收见 09。

## 1. 使用方式

- 每条债务有编号、严重度、证据与去向阶段。编号在 01 到 09 与重构方案中复用。
- 严重度：`blocker` 表示功能或安全已破；`high` 表示会产生错误行为或让后续改动系统性出错；`medium` 表示维护成本与漂移风险；`low` 表示清理项。
- 证据只写 `path:line` 或命令。找不到证据的判断不进本表，放在 09 的判断段落。

## 2. 最高风险

| 编号 | 问题 | 为什么先处理 |
|---|---|---|
| D-49 | 【部分完成/风险接受 2026-11-30】仓库历史仍含 PEM 私钥；工作树已清理、PEM 门禁已加 | operator 决定不做历史重写与签名轮换，接受当前状态 |
| D-51 | 【部分修复 2026-12-01：tick 已接、v3 立即 trip、B1 未到、功能闭环待 B1】消防三级倒计时 2026-11-30 已修；产品 100ms timer 接线 tick，任一有效险情同拍置 `is_pcs_emergency_stop`，不置 gas/breaker/damper/fan | B1 点表未到前无真实消防输入；trip 仅标志位、无执行器，现场仍依赖独立消防主机 |
| D-31 | 【已修复 2026-12-04，W1-03】C 产品只暴露本地 UDS RPC，网络管理面收敛到单一 `edge-webd`；OpenAPI 只登记真实实现 | 安全与契约一致，前端 E2E 直连真实栈 |
| D-33 | 【决策已定 2026-11-30】应用平台半成品，目标产品为 DCU 与 IEMS 双产品 | 投入方向已定（双产品）；实现（注册表事务、ABI、双产品接线）待推进 |
| D-44 | 产品域部分未接线或演示态 | 质量证据覆盖的是产品不运行的代码 |
| D-07 | 死目标与演示物进入交付 | 交付面与构建时间被无价值代码占用 |
| D-05 | 【已修复 2026-12-04，W1-02c】测点映射统一到进程内 point_store；未映射 tag 显式失败，回退路径不存在 | 映射错误不再变成静默槽位冲突 |
| D-18 | 【已修 2026-12-01】DCU 控制帧绕过驱动与响应校验 | 控制走 `CMD_ACTION_CONTROL` + `req_prepare_control`；9C/DC 校验在 645 驱动；`raw_io` 退出控制路径 |
| D-20 | 【已修 2026-11-30】从站写 ACL 恒真 | 引擎改为纯传输；逐点授权在 698 Class 20 ACL/产品 accept 口 |
| D-38 | 文档与代码多处计数和路径漂移 | 每个新人都先学到错的事实 |

## 3. 事实源与构建

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-01 | high | 【已修复 2026-11-30，PLAT-03 merge `3996c78e`】`EDGEC_PRODUCT` 按 `cmd/*/prj.conf` 选择产品，`CONF_FILE` 默认 `cmd/<p>/prj.conf`（显式优先），只加入选中 `cmd` 子目录 | `CMakeLists.txt:4-16`、`:68-74`、`:289-307`；commit `c2b453ac`；验证：`-DEDGEC_PRODUCT=iems/dcu` configure+build、bogus 值 configure 失败 | 残余：单产品仍编译全部共享模块/平台工具；产品模式不含测试 |
| D-02 | medium | 【已修复 2026-11-30，PLAT-12 merge `f961547e`（code `4ae4c5c8`，evidence `25893e41`）】`build.sh` 已改用 `ENABLE_WEB_BUILD`；cmocka 的 `find_package` 移入默认测试分支（`CMakeLists.txt:301`），单产品模式不要求；CI 的 `ENABLE_UI` 已改 `ENABLE_WEB_BUILD` | `build.sh:49-51`；`CMakeLists.txt:301`；`.github/workflows/ci.yml:338`；commits `b09d5dcc`、`4ae4c5c8`；验证：默认 `./build.sh` exit 0、单产品 `CMAKE_DISABLE_FIND_PACKAGE_cmocka=ON` configure rc=0、默认同 disable rc=1、441 ctest 全绿 | 默认全产品构建仍要求 cmocka（测试需要），刻意保留；单产品/生产构建不要求 |
| D-03 | medium | 安装规则不一致：只有 DCU 用 `install_edge_product`，IEMS 直接装二进制 | `targets/dcu/CMakeLists.txt:130`；`targets/iems/CMakeLists.txt:167`、`:193` | 打包产物不一致 |
| D-04 | medium | 运行路径硬编码；systemd 单元现已存在（`deploy/systemd/`、`targets/*/systemd/`），部署缺口见 01 | `targets/dcu/app/main.c:96`；`targets/iems/app/iems_app_runtime.c:160`、`:171-174`；`infra/platform/src/edge_launcher_client.c:43`；`targets/dcu/systemd/edge-dcu.service` | 部署不可移植；DCU/IEMS 单元与应用平台仍有 01 所列缺口 |
| D-07 | high | 【部分修复 2026-12-03，W0-02：`edge_algo_stream`、`edge_security_policy`、`nexus_lab` 已删除】smoke 脚本仍引用不存在的 `device_simulator` | `scripts/smoke_test.sh:6` | smoke 脚本死路径 |
| D-08 | high | 【日志一半已修复 2026-12-03，W1-01：`edge_log` 已是纯 C11 sink 端口，zlog 移到 `infra/platform`】foundation 仍被声明只用标准库；组合根 `calloc` DataHub 却声称运行时零分配 | `foundation/CMakeLists.txt:1`；`targets/common/assembly/src/edge_composition_root.c:113`、`:221` | 纯度与零分配声明不可信，二开裁剪困难 |
| D-09 | medium | Docker 入口传 `--config`，IEMS 丢弃 argv | `docker/Dockerfile.prod:72`；`targets/iems/app/main.c:32-33` | 镜像参数静默无效 |

## 4. 组合与产品

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-05 | high | 【已修复 2026-12-04，W1-02c】两套测点映射仍存在（产品各有 `map_fn`），但都映射到进程内 point_store，未映射显式返回 -ENOENT；单位与缩放三处来源仍在；两个空跑脚本已在 W1-02a 删除（不存在） | `targets/dcu/app/dcu_router.c:14-37`；`targets/iems/app/iems_driver_adapter.c:425-432`；`infra/datahub_bridges/src/datahub_read_bridge.c`；`tools/check_contract_collisions.py`（不存在）；`scripts/check_tag_consistency.sh`（不存在） | 量纲错误仍难发现；槽位冲突静默已消除 |
| D-43 | high | 【2026-12-04 W2-02 取代】698 对象表、Class 20 ACL、Class 8 白名单改为单一 `targets/dcu/mappings/dcu_698_registry.yaml`，由 `hx schema gen` 生成 C 表（514/150/11）；`ci/scripts/check_dcu_698_registry.py` 以 `hx schema verify --strict-stale` 拒绝任何手改生成物。历史修复见 `docs/evidence/DCU-D-43/` | `targets/dcu/mappings/dcu_698_registry.yaml`；`targets/dcu/generated/`；`targets/dcu/mappings/dcu_698_object_model.c`；`targets/dcu/app/dcu_698_appconn.c`；`ci/scripts/check_dcu_698_registry.py`；`docs/evidence/DCU-P6/` | 改一处漏两处；审计口径不一致 |
| D-44 | blocker | 产品域部分未接线或演示态：DCU 电能质量仅经 `dcu_698_harmonic.c`（其更新函数无调用者），4300、组与 F001 ACTION 已接线但标准一致性见 AUDIT-02..04；IEMS 策略只观察、`write_enable` 默认 false 且无产品调用者、BESS 聚合未接入、SOC 四处，observe-only 与 `write_enable=false` 是刻意 staging，缺陷是路径未闭合；W0-02 用 nm 确认产品二进制零 `edge_power`/`edge_battery` 符号并解除链接。2026-12-21 review #20 已删除无生产调用的 DCU 线损/拓扑、负荷控制与死引擎 | `domain/dcu_grid/src/dcu_power_quality.c`；`targets/iems/app/iems_app_lifecycle.c`；`targets/iems/app/iems_node.c`；`domain/iems_ess/src/iems_bess_aggregate.c:109` | 质量证据与真实产品行为脱节 |
| D-45 | high | 两个组合根职责过重；`edge_bootstrap` 成第二个聚合器；产品复制链接列表 | `targets/dcu/app/main.c:122-211`；`targets/iems/app/iems_app.c:390-589`；`targets/common/assembly/CMakeLists.txt:22-33`；`targets/iems/CMakeLists.txt:149-166` | 产品隔离与二开 onboarding 受阻 |
| D-48 | medium | 【已修复 2026-12-03，W0-02】`nm` 确认 dcu/iems 二进制零 `edge_power_`/`edge_battery_`/`battery_thermal_`/`algo_battery_`/`vsg_controller_`/`facility_` 符号，产品链接已移除 | `targets/dcu/CMakeLists.txt`；`targets/iems/CMakeLists.txt` | 构建体积与依赖面收敛 |

## 5. 数据面

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-10 | blocker | 【已过时 2026-12-04，W1-02c】C 侧 POSIX 影子段已删除（`datahub_shm.h` 不存在），Go 对 C 共享内存的直接映射不再是值路径；W1-03 收口 Go 侧 `go/pkg/shm` | `go/pkg/shm/shm.go`；`components/edge_core/src/datahub.c` | 跨语言 ABI 风险随影子表一起退出值路径 |
| D-11 | high | 流写入经 worker 在主连接执行 SQL，可能加入主线程事务或忙等 5 秒；与单连接不变量文档冲突 | `sqlite_service.c:1133-1136`、`:1146-1162`；`standard_stages.c:209-235`；`app_points_sqlite.c:145`；`docs/design/SQLITE_SINGLE_CONNECTION.md:67-71` | 事件循环抖动；事务污染 |
| D-12 | high | 【已修复 2026-12-03，W1-02a】MQTT DataHub 后端从未 connect，硬编码 broker，发送失败返回 0，绑定类型为 HYBRID；后端源码已删除，MQTT 只保留在 `components/edge_north` | `infra/core/bus_mqtt/datahub_mqtt.c`（已删除，不存在） | 云端链路静默失败 |
| D-13 | high | 【已修复 2026-12-03，W1-02a】BEST_EFFORT 路由器把多后端成功掩盖成一个 0；路由器已删除（不存在），未注册的后端回退 SHM 并由组合根记录一条显式告警 | `components/edge_core/src/datahub_router.c`（已删除，不存在） | DDS 与 MQTT 故障被隐藏 |
| D-14 | high | 【已修复 2026-12-04，W1-02c】跨进程环槽改为 POD-only `stream_event_t`，REF/BATCH 在编译期无法入环；`local_batch_t` 只在进程内管线使用 | `components/edge_core/include/shmring.h`；`components/data_plane/stream_ring/include/stream_engine.h`；`docs/design/BATCH_OWNERSHIP.md:18` | 跨进程无效指针/潜在 UAF 已消除 |
| D-15 | high | DB GC 可能删掉唯一分片表；`incremental_vacuum` 未配 `auto_vacuum`；结果被忽略；只统计主库不统计 WAL；DCU 无保留期 | `sqlite_service.c:63-94`、`:764-770`；`targets/dcu/app/dcu_storage.c` | 数据被误删或磁盘失控 |
| D-16 | medium | 【部分修复 2026-12-04，W1-02c】影子写指标 12004 随影子表删除；12001 仍是写位置取模、12003 注册后不输出、drop 统计不全 | `components/edge_core/src/datahub.c` | 运行观测仍部分失真 |
| D-17 | high | 【已修复 2026-12-03，W1-02a】契约残留与 ADR-0010 冲突：运行时注册表、弱符号查找、`datahub_init_from_contract`、白名单过期路径；注册表与入口已删除（不存在），DPI 元数据改由消费者注入查询 | `foundation/src/contract_registry.c`（已删除，不存在）；`contracts/schema/core_readonly_whitelist.txt` | 两套寻址模型并存 |
| D-46 | medium | 订阅者在写线程持 `sub_lock` 同步执行；回调内订阅或退订会自死锁；慢回调反压所有写者 | `datahub.c:168-216`、`:304-316`、`:362-376` | 延迟尖峰与死锁风险 |

## 6. 南向

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-18 | high | 【已修复 2026-12-01，DCU-D-18 merge `2ddf00af`（code `6590afe8`，evidence `docs/evidence/DCU-D-18/`）】DCU 控制帧在 `cmd` 内预拼，走 `raw_io`，回调 NULL；现改为 `CMD_ACTION_CONTROL` + `req_prepare_control`，驱动组 1CH 并校验 9C/DC，成功只由完成回调报告；守卫 `ci/mutation_guards.tsv` 的 `DCU-D18-control-response-verified` | `targets/dcu/app/dcu_node.c:704`；`components/edge_api/src/edge_api.c:150`；`infra/drivers/io_drivers/src/driver_dlt645.c:310`、`:336`；`tests/test_dcu_control_path.c` | 提交成功不再被当作执行成功 |
| D-19 | high | `net_buf_alloc` 对正超时只等待一次就退出，无截止时间；owner 审计未实现，`reclaimed` 恒 0 | `foundation/src/net_buf.c:123-130`、`:139`、`:238-267`；`bus_orchestrator.c:198` | 池耗尽时立即失败；泄漏不可见 |
| D-20 | blocker | 【已修复 2026-11-30，DCU-D-20 merge `e1038b9d`（code `ef912b11`，evidence `96f85dbb`）】从站写 ACL 恒真：`_slave_is_write_allowed` 忽略 tag、恒返回 true，且在驱动 `write_async(resp)` 之后才执行，只能事后丢消息；引擎改为纯传输，逐点授权留在 698 Class 20 ACL 与产品 accept 口（均可在组应答前拒绝）；源码守卫 `check_slave_engine_no_write_acl.py` | `components/edge_io/src/engines/slave_engine.c`（旧 `_slave_is_write_allowed` 已删，现为 transport-only 注释）；`ci/scripts/check_slave_engine_no_write_acl.py`；`tests/test_driver_dlt698.c`；`docs/evidence/DCU-D-20/summary.md` | 残余：legacy `handle_rx` 驱动失去引擎兜底（授权需驱动/产品自担）；`resp_out` 仍在异步消息前发送 |
| D-06 | high | 协议 ID 门禁只检查名字前缀与声明；裸数字、控制码、A-XDR 类型码可穿透 | `ci/scripts/check_protocol_id_isolation.py:22-44`、`:56-71`；`foundation/include/dlt645_codec.h:14-19`；`infra/drivers/io_drivers/src/driver_dlt698.h:12-17` | 协议知识回流到通用层 |
| D-21 | medium | CRC16 四处实现；Modbus RTU 与 TCP 解码重复；两套产品驱动表重复 | `modbus_codec.c:6`；`foundation/include/edge_common_types.h:28`；`components/edge_mgmt/src/api/sniffer_ws.c:13`；`driver_radar_fmcw.c:7`；`modbus_rtu_driver.c:113-160`；`modbus_tcp_driver.c:118-160` | 修一处漏两处 |
| D-22 | medium | 重试与退避没有模型；`max_retries` 未读；超时恢复窗口加倍占用总线 | `infra/drivers/io_drivers/include/driver_manager.h:30`；`arbiter.c:181-190` | 弱链路吞吐低，错误恢复靠运气 |
| D-23 | medium | 【部分修复 2026-12-21，EAP-1】进程内热插拔死桩（`infra/drivers/io_drivers/{include,src}/driver_hotplug.{h,c}`）与对应单元测试已按 ADR-0020 删除，零生产调用者；`protocol_bridge` 提交 `req == NULL` 仍必被拒绝 | 已删除热插拔死桩；残余 `protocol_bridge.c:57-66`、`:94`；`master_engine.c:199-214` | 阅读与维护成本 |
| D-24 | medium | 环境与阈值硬编码：socket 路径、GPIO sysfs、220.0/3300 | `targets/dcu/app/dcu_bus_adapter.c:28`；`dcu_north_adapter.c:106`；`dcu_node.c:296` | 现场适配要改代码 |
| D-25 | low | `bus_orchestrator` 与 `master_engine` 使用进程级单例，一个进程只能有一套总线表 | `bus_orchestrator.c:26`；`master_engine.c:18` | 多总线或多产品共存受限 |

## 7. 北向

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-41 | high | SnF 只有 IEMS 接线；DCU 传 NULL | `targets/iems/app/iems_app.c:251-253`；`targets/dcu/app/dcu_north_adapter.c:177` | 断网数据丢失 |
| D-42 | medium | 北向声明与实现不一致：DCU 下行接受为空；`app-platform` README 与 `targets/*/CONTEXT.md` 仍有旧口径（产品 CONTEXT 已按当前实现复核） | `targets/dcu/app/dcu_north_source.c:84`；`docs/design/app-platform/README.md:59` | 评审与二开基于错前提 |

## 8. 应用平台、API 与 Web

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-31 | 已修复 2026-12-04，W1-03 | 设备 REST 已删除：C 产品只暴露本地 UDS RPC（`SO_PEERCRED`），网络 HTTP/TLS/AuthN/RBAC/CSRF 全部收敛到单一 Go `edge-webd`；OpenAPI 只登记真实实现的 19 个操作 | `infra/uds_rpc/src/rest_uds_server.c`；`go/cmd/edge-webd`；`web/openapi/core.yaml`；`ci/scripts/check_management_plane.py` | 设备管理面不再裸露；前端 E2E 直连真实栈 |
| D-32 | 已修复 2026-12-04，W1-03 | 单一 canonical envelope（成功 `{data,request_id}`，错误 `{code,message,details,request_id}`）贯穿 C UDS 与 `edge-webd` | `infra/uds_rpc/src/rest_uds_server.c`；`go/cmd/edge-webd/server.go`；`web/core/src/sdk/http.ts` | 客户端只写一套适配 |
| D-33 | blocker | 【决策已定 2026-11-30：DCU 与 IEMS 都是目标产品（operator，ADR-0012 决策 1 已修订）；实现待推进】应用平台半成品：原设计只把 DCU 定为 P0，代码只在 IEMS；注册表事务非原子；ABI 无协商 | `docs/design/app-platform/README.md:3`、`:26`；`targets/iems/app/iems_app_manager_adapter.c:61`；`app_repo_sqlite.c:50-107`；`sdk/c/edge_app_sdk.h:18` | 投入方向已定（双产品）；实现仍待推进，继续建仍会放大返工 |
| D-34 | high | 【已修复 2026-12-03，W0-02：删除 `edge_stream` 重复 WASM 运行时与独立 `edge_mcp_server`】`targets/app-host` 为仓库唯一 WASM 运行时 | `targets/app-host/main.c:219` | 单 ABI 与错误模型 |
| D-35 | 已修复 2026-12-04，W1-03 | 全部遗留 Go 命令与 `p2p`/`twin`/`webrtc`/`logger`、`pkg/shm` 已删除；`go/cmd/` 只有 `edge-webd` | `go/cmd/edge-webd`；`ci/scripts/check_management_plane.py` | 单一 Go 二进制，零 SHM |
| D-36 | 已修复 2026-12-04，W1-03 | core 依赖范围已对齐 lockfile，补齐 `web/core/tsconfig.json`，`npm ci && npm run build` 通过 | `web/core/package.json`；`web/core/tsconfig.json`；`web/package-lock.json` | 构建可复现 |
| D-27 | 已修复 2026-12-04，W1-03 | `acceptance/run_webui.sh` 起真实 `iems`/`dcu` + 真实 `edge-webd`，Playwright 直连真实栈；CI 验收不再启动 `web/mock-server` | `acceptance/run_webui.sh`；`web/playwright.config.ts`；`web/tests/e2e/real_stack.spec.ts` | 设备侧 API 有真实回归 |

## 9. 质量与治理

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-26 | high | 【部分修复 2026-11-30，PLAT-04 merge `bb8f81ae`；2026-12-30 F 批（未提交文档批）继续扩面】现覆盖根 `README.md`、`QUALITY.md`、`CONTEXT.md`、`CONTEXT-MAP.md`，产品 `targets/dcu/CONTEXT.md`、`targets/iems/CONTEXT.md`，`catalog/semantic-dict/README.md`、`formal/README.md`、`sdk/README.md`、`docs/design/DCU_RELEASE_CHECKLIST.md`，以及原有 `ENDSTATE.md`、`docs/design/DCU_698_OBJECT_MODEL.md`、`docs/adr/*.md`、`docs/architecture/*.md`、`docs/design/app-platform/*.md`；`python3 ci/scripts/check_doc_references.py --root .` rc=0 | `ci/scripts/check_doc_references.py:25-43`（`TARGET_DOCS`/`TARGET_DIRS`）、`:131`（标记豁免） | 仍未覆盖：`docs/design/` 其余文件（如 `docs/design/strategy-classification.md`、`docs/design/DCU_698_COVERAGE_AUDIT.md`）、`docs/plans/`、`docs/evidence/`、`docs/EDGEOS_DEV_HANDBOOK.md`、`docs/migration/`、`tools/free/README.md`（本批已改但未入扫描）及其它分散 README |
| D-28 | medium | 【已修复 2026-12-03】行号 SHA256 基线改为符号+路径存在性校验；覆盖 ENDSTATE 与 ADR/架构/应用平台设计文档；行偏移不再误报 | `ci/scripts/check_doc_references.py`；夹具登记 `ci/scripts/run_guard_selftest.py`（4 组正反条目） | 语义错配与相对简写仍可能通过 |
| D-29 | medium | 多个基线账本可能落后于树；live 检查只靠守卫自测 | `ci/baseline/` | 门禁可能放行已漂移状态 |
| D-30 | medium | `build.sh:55` 的 tag 一致性检查依赖已不存在的生成物，空跑通过 | `scripts/check_tag_consistency.sh:22-73`；`build.sh:55` | 假绿 |
| D-37 | medium | 【已修复 2026-12-03】ADR 目录缺 0006（已在索引注明空缺），两个 0011（DataHub 归属改 0019），0002/0008 已标 Superseded→0010，0013–0017 已标 Accepted；索引见 `docs/adr/README.md` | `docs/adr/` | 决策历史不可信 |
| D-38 | high | 【部分修复 2026-12-30，F 批（未提交文档批）】已对账：`QUALITY.md:49` 改为 439 个 `test_*.c` 并标明静态注册口径（`add_edge_test` 338 处、`add_test` 78 处，非 ctest 实跑数）；`README.md:33`、`:46`、`:62`、`:131` 统一为 793 条语义字典（698 514 + 645 15 + DLMS 264；DLMS 240 按 Blue Book Ed.14、24 仓内交叉，均非真机核验）；698 计数统一 514/150（`docs/design/DCU_698_COVERAGE_AUDIT.md`、`docs/design/DCU_698_OBJECT_MODEL.md:103-104`、`docs/design/DCU_RELEASE_CHECKLIST.md:20`，由 D-43 生成的单一注册表派生）。`strategy-classification.tsv` 复核：`ci/scripts/check_iems_strategy_classification.py --root .` rc=0（13 forms/6 classes/10 families，`--selftest` 已登记 `run_guard_selftest.py`）；`kind` 是 CONTRACT §1.2 的 v3 入口名，生产代码中无这些符号（仅 `tools/migration/parity/iems_v3_target/` 对拍副本出现 `Strategy_SocKeep_Check`、`ems_anti_backflow_with_pv_handler`），`decision_owner` 中的已实现符号（如 `iems_td_evaluate`、`iems_soc_keep_evaluate`、`iems_microgrid_coordinator`）确有生产实现，`docs/design/strategy-classification.md` §2 已写明已实现/计划符号约定 | 残余未修：`docs/EDGEOS_DEV_HANDBOOK.md:13`、`:55`、`:155`、`:181`、`:332` 仍教 Go 契约编译器与 `contracts.h`/`contracts.c`（本批未改）；`docs/design/strategy-classification.tsv` 的 `kind` 名称仍无生产代码（属 c1 计划符号设计，非计数漂移，但新人须按该文档理解）；`docs/architecture/06-product-domains.md:174` 仍保留指向 D-38 的旧提示 | 新人先学错事实 |
| D-39 | high | 文档事实源分裂：316k 行文档，无单一架构权威；多份重构计划并存 | `docs/`；`CONSUMER_DRIVEN_REFACTOR_PLAN.md`；`docs/MODULAR_REFACTOR_PLAN.md`；`docs/plans/` | 每个计划都像真的 |
| D-40 | medium | `components/edge_core` 只读门禁曾冻结重构；白名单含过期路径；产品把本该共享的点模型放在 `cmd` | `AGENTS.md:66`；`contracts/schema/core_readonly_whitelist.txt`；`scripts/check_core_readonly.sh:17-31` | 共享能力落位困难 |

## 10. 外部复核补录

来源与逐条判定见 [10-external-review-adoption.md](10-external-review-adoption.md)。这里只登记已在本仓库复核并采纳的债务。

| 编号 | 严重度 | 问题 | 证据 | 影响 |
|---|---|---|---|---|
| D-49 | high | 【部分完成/风险接受 2026-11-30：工作树私钥已删，PEM 门禁已加；operator 决定不做历史重写与发布签名轮换，接受当前状态】仓库历史仍含测试/开发用 PEM 私钥 | 已删 `keys/edgec_signing_private.pem`（commit `287081fc`，merge `fce3fd65`）；`git ls-files keys` 现仅 `edgec_signing_public.pem`；历史提交 `cac62df7` 与远端历史仍含私钥；门禁见 D-50 | 信任链暴露风险仍取决于历史密钥是否用于发布签名；历史处理与轮换已由 operator 决定不做（2026-11-30，风险接受） |
| D-50 | high | 【已修复 2026-11-30，PLAT-01 merge `fce3fd65`】明文密钥门禁已扫描 PEM 等扩展并识别私钥头 | `ci/scripts/check_plaintext_secrets.py:40`（`PEM_SUFFIXES`）、`:41`（`PEM_PRIVATE`）；`run_guard_selftest.py`（`check_plaintext_secrets.py` 的 PEM 条目）坏夹具 `keys/leaked_private.pem`；commit `287081fc`；验证：`python3 ci/scripts/check_plaintext_secrets.py --root .` 扫描 661 文件 rc=0 | 私钥类文件不再绕过门禁；历史密钥问题归 D-49 |
| D-51 | high | 【部分修复 2026-12-01：tick 已接、v3 立即 trip、B1 未到、功能闭环待 B1；merge `0ec4f561`，code `f3e84f59`，evidence `f5105e9a`；fix code `d32fa079`，evidence `8a2aa102`，merge `f42626e9`】2026-11-30 修复三级倒计时空体；2026-12-01 产品 100ms timer 接线 tick，任一有效险情同拍置 `is_pcs_emergency_stop`，无险情同拍复位，不置 gas/breaker/damper/fan；tick 仅标志位、无执行器；evaluate 仍只被测试调用 | `domain/iems_ess/src/iems_fire_safety_interlock.c:81-102`；`targets/iems/app/iems_app_lifecycle.c:45-101`；`tests/test_iems_advanced_delivery.c:70`、`:79`、`:88`；`tests/test_iems_fire_interlock_tick.c` | B1 点表未到前无真实消防输入；trip 仅标志位、无执行器；无 EMS/PCS 部署也必须跑 fire tick；现场仍依赖独立消防主机 |
| D-52 | high | 【已修复 2026-11-30，IEMS 审计批 e86abf4d】IEMS MQTT 下行帧无应用层身份与命令幂等；现要求 token + 命令 ID，未配置 token 全拒；TLS/签名/轮换不在本单 | `targets/iems/app/iems_north_adapter.c:169-238` | 任意可发布到 topic 的客户端可重放或下发写命令 |
| D-54 | high | 流算子时间单位分裂；RUL 算子没有 EKF 更新，输出近似恒 100%。stage 在 `components/data_plane/stream_ring/src/`，不在 IEMS c10 observe 路径，影响取决于 pipeline 是否接线 | `components/data_plane/stream_ring/src/stage_ahrs_quaternion.c:37`、`stage_sensor_fusion.c:31`、`stage_radar_tracker.c:37` 用 `/1000`；`stage_ekf_soc.c:53`、`energy_integrator.c:36` 用 `/1e9`；`components/edge_core/include/pipe_msg.h:43` 是纳秒；`stage_rul_prediction.c:31-40` | 物理量发散或虚假预测 |
| D-55 | high | 【已修复 2026-11-30，PLAT-13 merge `c5a16cae`（code `d50b0b9a`，evidence `8eccc75d`）】`io_executor` 启动路径不再同步 `getaddrinfo`/`poll(...,1000)`：同步 TCP create 只接受数字 IPv4，非阻塞 connect + 单次 poll(0)，非瞬时连通 fail-fast 转异步端口 | `infra/platform/src/io_executor_linux.c:688-735`；`tests/test_io_executor.c:999-1056`；`docs/evidence/PLAT-13/verify.md`（baseline 1001.42ms → 0.29ms，timer 10.38ms） | 同步 create 对慢/远端对端和 hostname fail-fast（EINPROGRESS/EINVAL）；hostname 必须先解析为数字 IPv4，再走同步/异步端口；async 不解析域名 |
| D-56 | low | 【已修复 2026-12-01，DCU-D-56 merge `7636222c`（code `d3aa19f2`，evidence `docs/evidence/DCU-D-56/`）】`components/edge_io/src` 下五个一行墓碑文件已删除（含四个与 `targets/dcu/app` 同名的文件）；它们是 `/workspaces/...` 注释，不是模块；源码树中已不存在 | 守卫 `ci/scripts/check_no_edge_io_tombstones.py`（正反夹具 + live，已登记 `run_guard_selftest.py`）；`git ls-files components/edge_io/src` 不再含 `dcu_` 文件 | 死文件与绝对路径不再污染源码树 |
| D-57 | medium | 【已修复 2026-12-03，W1-02a】桥接适配器收敛为 3 个无状态文件；g_hub_notify、s_default_datahub_ad、g_fallback_inst_slots 已消除（桥接与 edge_ports 中不再存在） | `infra/datahub_bridges/src` 9 个 `.c`；`north_source_datahub_adapter.c:16`、`infra/edge_ports/src/edge_port_adapters.c:85`、`infra/drivers/io_drivers/src/driver_manager.c:53`、`infra/drivers/io_drivers/src/modbus_tcp_driver.c:50` | 多实例隔离与数据竞争风险 |
| D-58 | medium | 【部分完成 2026-11-30】构建越权副作用已修（PLAT-03）；open62541 `tests/`+`examples/` 已裁并合入（PLAT-06 merge `5545d313`，code `51ddffb5`，evidence `143cefcb`）；`.local` 低风险裁剪已合入（PLAT-11 merge `594f0666`）；`.local` J 组（libzlog.a/paho3c/libcurl.la）已裁并合入（PLAT-15 merge `f0e92fd6`）；Python bootstrap 已锁并带哈希（PLAT-16 merge `6157b735`）；SBOM 产物存在性守卫已加（PLAT-17 merge `39481a64`）；SBOM 已补到 12 组件，3 项版本漂移待 re-pin | PLAT-03（`/data/apps` 副作用已随 W0-02 删除 `--with-wasm-apps` 消失） merge `3996c78e`；审计报告 `/home/edge/migration/plat-05-d58-supply-chain-audit.md`；PLAT-06 merge `5545d313`（code `51ddffb5`，evidence `143cefcb`；1760 文件、29M→15M，doc/ 保留）；PLAT-11 merge `594f0666`（code `db0ebb7f`，evidence `07f0a1ae`；.local 49M→39M、tracked 1660→581）；PLAT-15 merge `f0e92fd6`（code `fb12dd03`，evidence `a1986fd3`；J 组 6 文件删除、tracked 581→575、39M→38M）；PLAT-16 merge `6157b735`（code `cf8f40c5`，evidence `cf8f40c5`；33 锁包、`--require-hashes`、check_python_lock 正反夹具）；PLAT-17 merge `39481a64`（code `513f76a2`，evidence `9cf36fc5`；`check_sbom_artifacts.py` 产物存在性守卫 + 正反夹具）、SBOM 已补到 12 组件（PLAT-07 merge `0d092f36`），cmocka/cyclonedds 已 re-pin（PLAT-09 `5b8658d5`），cjson/libuv/zlog 三项漂移待 re-pin、`requirements.txt` 顶层 15 包经 `requirements.lock` 全固定+sha256（PLAT-16 merge `6157b735`） | 供应链仍不可完整审计；最小构建仍被 10 个顶级 `find_package` 绑死（cmocka 已移出到默认测试分支）；剩余步骤见审计报告第 8 节 |
| D-59 | medium | `edge_core` 至少有 7 套未接主循环的调度器；`edge_stream` 里的产品专用 WASM 代码已于 W0-02 删除 | `edge_edf_scheduler.c`、`edge_rms_scheduler.c`、`edge_pcp_mutex.c`、`edge_mixed_criticality.c`、`edge_swarm_offload.c`、`edge_thermal_scheduler.c`、`edge_tmr_voter.c` | 核心包仍被未使用调度器污染 |
| D-60 | high | 【部分修复 2026-11-30，IEMS 审计批 e86abf4d】IEMS 三个阻塞或延迟点：北向 accept 路径 `poll(20ms)`；destroy 路径 `usleep(10ms)` 循环；每次 IPC 鉴权同步查 SQLite。accept 与 destroy 已修；鉴权在主循环，clean p99 0.37ms，测量后无生产改动 | `targets/iems/app/iems_north_listener.c:30-41`；`targets/iems/app/iems_app_runtime.c:621-659`；`targets/iems/app/iems_app_host_ports.c:28-35` | accept 路径卡 20 ms；teardown 延迟；每次 IPC 请求被鉴权拖慢 |
| D-61 | medium | 【已修复 2026-11-30，P5-04a-1 merge `efc4d698`（code `44d334e8`，evidence `04b440df`）】告警注册表类型不再内嵌 3 MiB 字符串区：sizeof 3,507,232→361,528 B，字符串改调用方静态 arena；IEMS 启动按 `IEMS_ALARM_LANG` 加载 `alarminfo/<lang>/alarm_def.json`，缺/坏/超限/未知语言拒启 | `targets/iems/app/iems_alarm_registry.h:83-85`；`targets/iems/app/iems_alarm_catalog.c`；`targets/iems/app/iems_app.c:313-325`；`tests/test_iems_alarm_startup.c`；`docs/evidence/P5-04a-1/verify.md`（sizeof 3,507,232→361,528；zh_CN 3,167,403 B、en_US 3,499,146 B 真文件装载） | 3.5 MiB 静态 BSS 常驻，预算已重标定；P5-04b tag 映射与告警运行时仍未接（UNCHECKED） |
| D-62 | high | 【已修复 2026-11-30，DCU-D-62 merge `352beb27`（code `1b5ca8a3`，evidence `258c19cc`）】645 地址表改为档案的投影：启动加载后由组合根登记一次，运行期每次 6000 档案方法返回前从 `meters[0..count)` 重建（含批量/落库失败的回滚路径）；总线源仍按数组下标提交，表条数与下标保持同步 | `targets/dcu/app/dcu_698_class_acq.c:427-439`；`targets/dcu/app/dcu_driver_adapter.c:48-71`；`targets/dcu/app/main.c:142`；`tests/test_dcu_698_archive.c:201-241`；`ci/mutation_guards.tsv`（`DCU-D-62-addr-refresh`）；`docs/evidence/DCU-D-62/summary.md` | 残余：已提交但尚未编码的在途请求跨档案变更时仍按旧下标取表；未改动 645 帧格式与 Modbus/698 的 `slave_id` 语义 |

## 11. 去向

- D-11 到 D-15、D-18 到 D-20 是功能与安全缺陷，按缺陷流程先修，单独 ticket 与守卫，不混入重构。
- 缺陷前置：D-49、D-51 到 D-55、D-60。私钥、消防、假数据、流单位、阻塞调用先处理。
- 阶段 0：D-02、D-26、D-37、D-38、D-39。
- 阶段 1：D-03、D-04、D-07、D-08、D-09、D-23、D-30、D-56、D-57、D-58。
- 阶段 2：D-05、D-43、D-45、D-48。
- 阶段 3：D-11 到 D-17、D-46、D-54、D-59。
- 阶段 4：D-27、D-31 到 D-36。
- 阶段 5：D-06、D-18、D-21、D-22、D-41、D-43、D-44、D-52、D-60。
- 阶段 6：D-26、D-28、D-29、D-37。

外部任务池指针，不复制条目：
- DCU AUDIT-01 解码池、AUDIT-02 Class 18、AUDIT-03 Class 23、AUDIT-04 Class 19、AUDIT-05 slot 0 在 dcu-verifier 的 `dcu/audit-2026-11-30` 计划 §12.8 与证据包；main 上没有这些文件。
- IEMS P5-03e-A1、A2、C2a、C2b、D2 在 /home/edge/migration/iems-followup-wbs-2026-11-30.md；D-61 建议 P5-04a-1，D-54 建议 STREAM-01。

## 12. 相关文档

- 重构方案：09
- 外部复核采纳记录：10
- 各子系统：01 到 08
- 质量门禁：08
