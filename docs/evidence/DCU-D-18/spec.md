# DCU-D-18 五栏规格：OI 8000 控制帧经驱动与响应校验

基线：`feat/dcu` `e1038b9d`；分支 `dcu/D-18-control`。
任务：`docs/plans/2026-11-30-dcu-audit-task-pool.md:109-119`（D-18）。
来源：`docs/architecture/00-debt-register.md:22,66`、
`docs/architecture/09-architecture-refactor-proposal.md:79-86`、
`docs/architecture/04-southbound.md:71-81`。

决策（2026-11-30）：coordinator 拍板 **Option A**。控制是显式动作，不是写重载；
DLT645 驱动没有控制 API 的分叉按第 3 节实现。2026-12-01 重活轮已执行全仓构建、
ctest、acceptance、ASAN 与 mutation。

本轮范围：先规格与红色测试，随后按批准实现 Option A 的代码与测试。DLT645 驱动
原先没有控制请求/应答 API，本规格把契约分叉列在第 4 节，批准结论写在第 8 节。

## 1. 五栏

| 业务规则 | 不变量 | 可观测输出 | 验收判据 | 非目标 |
| --- | --- | --- | --- | --- |
| S1 前置检查保留：表存在且在线，`control_oi` 必须是 `OI_REMOTE_CONTROL`（0x8000）。不满足返回负值，不提交报文。 | 前置检查失败时总线上没有 1CH 帧，完成回调不触发。 | 返回 -1/-2/-3；PTY 侧无帧。 | 既有 `tests/test_dcu_node.c` 的离线与非法 OI 用例保持；新增路径不改变这些返回码。 | 不改在线判定、五防、白名单。 |
| S2 命令统一走 `command -> aggregate -> driver -> response verification`：cmd 只构造语义描述（命令类型、截止时间、密码、操作者代码），请求层以控制动作创建驱动请求，驱动组 1CH 帧。 | `cmd/dcu` 不再出现 645 控制帧字节、CS/0x33/帧长计算；表地址来自 `edge_api_set_protocol_meta` 登记的地址表，控制不允许回退广播 0x99。 | 线上帧 `FE×4 68 addr 68 1C 10 (pwd\|op\|N1\|N2\|deadline)+33 CS 16`；L=0x10；N1=0x1A 跳闸或 0x1B 合闸允许。 | PTY 假表收到 ctrl=0x1C、L=0x10、N1=0x1A、6 字节地址与登记值一致、CS 正确。 | 不改读/写请求的 `req_prepare` 语义；不新增第二种控制帧构造。 |
| S3 成功只以设备应答为准：驱动校验匹配地址的 9C 正常应答 `68 addr 68 9C 00 CS 16`（L=0，CS 与结束符正确），`req_decode` 返回 0，请求层结算成功，完成回调 `status=0`。 | `status=0` 蕴含上述 9C 帧已被完整校验；提交成功不蕴含执行成功；没有任何其它路径产生 `status=0`。 | 完成回调恰好一次；成功日志只在 9C 校验通过后出现。 | 正例：假表回 9C，回调 `status=0`，raw_io 计数为 0。 | 不把 9C 的 L>0 当作成功；不解析 9C 数据域。 |
| S4 失败必须报错：DC 异常应答（L=1，错误码）、控制码不符、地址不符、CS 错、帧长/结束符错、2000 ms 内无应答，全部结算为失败；完成回调 `status != 0`，日志记录原因，DC 错误码按数据域规则减 0x33 后记录。 | 任何失败都不产生 `status=0`；失败后总线按 arbiter 现有语义释放并派发下一条。 | 回调非 0（解码失败沿用引擎 `CMD_STATUS_PROTO_ERROR=-2`，超时沿用 `CMD_STATUS_TIMEOUT=-3`）；日志含 DC 错误码、校验失败或超时。 | 负例（DC）、坏帧（CS 错）、缺失（不回）三用例回调非 0。 | 不新增重试/退避（D-22）；不改 arbiter 超时恢复窗口。 |
| S5 `raw_io` 退出控制路径：控制请求不调用 `edge_api_raw_io`，不经 `req_raw_io`。 | 控制用例的 `__wrap_edge_api_raw_io` 计数为 0；`dcu_node_execute_control` 函数体无 `edge_api_raw_io` 调用。 | 计数器 0；生产控制函数最终 diff 不含 raw_io。 | 测试断言计数 0；`grep -n "edge_api_raw_io" cmd/dcu/dcu_node.c` 无命中。 | 不删除 `edge_api_raw_io`（REST 透传仍用）；不改 `req_raw_io.c`。 |
| S6 OI 8000 标准方法保持 fail-closed：方法 129-131 在继电器映射未命中时回 DAR 2，映射命中但真实 DO 未接线时回 DAR 5，不因本单变成成功。 | `dcu_698_control_execute` 的控制方法分支与继电器映射表不变；对象模型计数不变。 | 698 ACTION 仍回 DAR 2/5；`dcu_698_object_count()` 不变。 | 既有 `tests/test_dcu_698_object_model.c`、`tests/test_dcu_node.c` 相关用例绿。 | 不接真实继电器 DO；不填继电器映射表；不改 698 对象表/ACL。 |
| S7 测试先行：红色测试锁定 S1-S5 的用户可见行为；实现阶段不得改测试期望，除非评审要求调整契约名。 | 测试期望值来自本规格的帧布局与状态语义，不从实现输出反推。 | `docs/evidence/DCU-D-18/red.log` 记录编译红；实现后同一测试转绿。 | 红日志存在且失败点是指向缺失 API 的编译错误；实现后 focused ctest 绿。 | 本轮不构建全仓、不跑 ctest。 |

## 2. 现状证据（基线 e1038b9d，改动前）

1. `cmd/dcu/dcu_node.c:696-760` 的 `dcu_node_execute_control` 在 cmd 内预拼控制帧：
   `dlt645_build_ctrl_request` 组帧（`:743`），`edge_api_raw_io(..., NULL)` 下发（`:749`）。
   返回 0 仅表示帧提交成功，设备是否执行没有校验。
2. `modules/edge_io/src/requests/req_raw_io.c:26-37` 的 `raw_decode` 收到第一块 RX 就
   `REQ_STATUS_DONE`，不解释控制码，不做响应语义校验；`:40-45` 的回调传 `rx_buf`，
   而控制调用方传 `cb=NULL`，结果被丢弃。
3. `adapters/io_drivers/src/driver_dlt645.c:252-318` 的 request-native 接口只有读/写：
   `dlt645_req_prepare` 用 `is_write` 二选一，`dlt645_req_encode` 只发 0x11/0x14，
   `dlt645_req_decode` 只解 0x91/0x94/0xD1。`:357-365` 的 `dlt645_driver` 没有控制槽位。
4. `foundation/include/dlt645_codec.h:20-32` 已定义 1CH/9CH/DCH 控制码与命令类型，
   `:95-97` 有 `dlt645_build_ctrl_request`；仓库没有 9C/DC 应答的驱动解码。
5. `modules/edge_api/include/edge_api.h:41-74` 只有读、写、raw 三个入口，没有控制入口；
   `foundation/include/arbiter_types.h:40-46` 的 `cmd_action_t` 没有控制动作。
6. `foundation/include/edge_driver.h:136-195` 的 request-native 契约只有
   `req_prepare/req_encode/req_decode`，`req_prepare` 的 `is_write` 无法表达第三种操作。

结论：D-18 不是"换个调用"就能修，DLT645 驱动确实没有控制请求/应答 API。
先报告契约选项，不静默发明（见第 4 节）。

## 3. 推荐契约：Option A，请求层新增控制动作与可选驱动槽位

### 3.1 数据流

```
698 ACTION / 私有入口
  -> dcu_node_execute_control (前置检查，构造语义描述)
  -> edge_api_control (CMD_ACTION_CONTROL，优先级 HIGH，超时 2000 ms)
  -> req_driver_legacy (setup 调 req_prepare_control；encode/decode 复用)
  -> dlt645_driver (组 1CH，校验 9C/DC)
  -> master_engine / arbiter (超时、串行、迟到应答丢弃)
  -> 完成回调 status (唯一成功信号)
```

### 3.2 新增/变更的契约面

```c
/* foundation/include/arbiter_types.h，枚举末尾追加，既有值不变 */
CMD_ACTION_CONTROL,

/* foundation/include/edge_driver.h，edge_driver_s 末尾追加一个可选槽位 */
int (*req_prepare_control)(void *priv, uint32_t slave_id, const void *meta_list,
                           uint32_t meta_list_len, const void *control_desc,
                           size_t control_desc_len);
/* NULL = 驱动不支持控制。请求层对 CONTROL 请求直接拒绝，不降级成读/写/raw。 */

/* foundation/include/dlt645_codec.h，与 dlt645_write_desc_t 并列 */
typedef struct {
    uint8_t cmd_type;        /* DLT645_CMD_TRIP(1AH) / DLT645_CMD_ALLOW_CLOSE(1BH) */
    uint8_t deadline_bcd[6]; /* N3..N8：ss mm hh DD MM YY，BCD，由产品策略给 */
    uint8_t password[4];     /* 首字节是密级；02H = 明文 */
    uint8_t operator_code[4];/* 操作者代码，标准要求从站记录 */
} dlt645_ctrl_desc_t;

/* modules/edge_api/include/edge_api.h */
typedef void (*edge_control_on_complete_cb)(int status, void *user_data);
int edge_api_control(int bus_id, const char *protocol, uint32_t slave_id,
                     const void *control_desc, size_t control_desc_len,
                     edge_control_on_complete_cb cb, void *user_data);
```

请求层行为：CONTROL 请求只调用 `req_prepare_control`，要求驱动同时实现
`req_encode`/`req_decode`；不产生 `pipe_msg_t`，完成回调只回 `status`。
`edge_api_control` 固定 `priority=ARBITER_PRIO_HIGH`、`timeout_ms=2000`，
与现有读/写入口一致。

### 3.3 DLT645 驱动控制契约

1. `req_prepare_control` 校验 `control_desc_len == sizeof(dlt645_ctrl_desc_t)`；
   表地址只从 `meta_list[slave_id]` 取，缺失即拒绝。**控制禁止回退广播地址 0x99**，
   否则一条误操作会同时跳多只表。
2. `req_encode` 对控制模式调用既有 `dlt645_build_ctrl_request`，不复制帧构造逻辑。
3. `req_decode` 对控制模式校验：
   - 正常应答：`68 | addr(6) | 68 | 9C | 00 | CS | 16`，共 12 字节；地址必须等于请求地址；
     校验和、结束符、控制码、L 任一不符即失败。9C 没有结果字段，正常应答本身即成功。
   - 异常应答：`68 | addr(6) | 68 | DC | 01 | ERR | CS | 16`；错误码是数据域字节减 0x33。
     失败并记录错误码。
   - 其它控制码（例如把 0x94 写应答错当控制应答）一律失败。
4. 帧未收全返回 `EDGE_ERR_INCOMPLETE`，由引擎继续累积；超时由引擎负责。

### 3.4 产品侧异步契约

```c
typedef void (*dcu_control_done_cb)(int status, void *user_data);
int dcu_node_execute_control(dcu_node_t *node, const char *meter_addr, uint16_t control_oi,
                             bool trip, dcu_control_done_cb done, void *user_data);
```

- 返回 0 只表示前置检查通过且请求已提交，**不表示执行成功**；返回负值表示拒绝或提交失败，
  此时不调用完成回调。
- 提交成功后 `done(status, user_data)` 恰好调用一次。`status=0` 当且仅当收到并校验通过
  9C 正常应答；DC、坏帧、超时均为非 0。
- `done` 可为 NULL，表示不报告结果。NULL 时没有任何成功信号，调用方不得把返回 0 当成功。
- `REMOTE_TRIP` 领域事件保持在提交时发出，语义是"命令尝试"审计，不是执行成功证据。
- 表地址下标使用档案数组下标，与读路径 `edge_api_read_tag(..., meter_idx, ...)` 和
  `dcu_driver_adapter_set_meters` 的 meta 索引一致。
- 请求层在提交时复制 `dlt645_ctrl_desc_t`，暂存在请求上下文的 `drv_priv` scratch，
  不新增堆分配；异步 setup 读的是副本，`dcu_node` 的栈上描述在函数返回后失效也不会
  造成悬垂指针。

## 4. 契约选项（已拍板 Option A）

### Option A（推荐）请求层控制动作 + 可选驱动槽位

- 变更面：`arbiter_types.h` 加一个枚举值；`edge_driver.h` 加一个可选函数指针；
  `dlt645_codec.h` 加控制描述；`edge_api` 加控制入口；`req_driver_legacy` 加控制分支；
  `driver_dlt645.c` 加控制编解码；cmd 改为语义描述 + 回调。
- 优点：控制是显式的第三种操作，驱动不支持控制时立即失败，不会静默变成读/写；
  与现有 request-native 请求层、arbiter 超时、驱动编码边界一致。
- 代价：改 `foundation/include/edge_driver.h` 与 `foundation/include/arbiter_types.h`。
  两者都不在 `scripts/check_core_readonly.sh` 的保护清单内，不需要
  `contracts/schema/core_readonly_whitelist.txt` 条目，但它们是公开驱动契约，
  按任务要求仍需 verifier 明确签核。

### Option B 复用写路径，用 `point_desc` 区分控制

- 变更面：不改 `arbiter_types.h` 与 `edge_driver.h`；`dlt645_req_prepare` 按
  `point_desc_len` 区分 `dlt645_ctrl_desc_t` 与 `dlt645_write_desc_t`，请求层用
  `edge_api_write_tag_ex` 下发，`CMD_ACTION_WRITE` 同时表示"写"和"控制"。
- 优点：不改驱动结构体，头文件变更最小。
- 缺点：控制被伪装成写，所有驱动都会收到控制描述，但只有 645 认识；
  调用错协议时会静默走写路径，违反"驱动不支持时立即失败"；
  "写成功"与"控制成功"的语义混在一起。不推荐。
- 若选 B，仍需在 `foundation/include/dlt645_codec.h` 加描述，并改驱动写分支。

### Option C cmd 自定义 request ops，用 foundation codec 组帧

- 变更面：在 `cmd/dcu` 新建 request ops，自己调 `dlt645_build_ctrl_request` 和应答解码，
  再提交给总线。
- 优点：不动 foundation 驱动契约。
- 缺点：仍然是 cmd 预拼协议帧，只是从 raw_io 换成了 request ops；绕过驱动编码与
  响应校验的债务原样保留，直接违反 §2.4 "禁止在 cmd 内预拼协议帧绕过驱动与响应校验"。
  拒绝。

### Option D 同步阻塞等待应答

- 变更面：在 `dcu_node_execute_control` 内提交后运行 uv loop 直到回调或超时。
- 缺点：在单线程事件循环里重入，可能与其他回调互相等待；控制超时会卡住整个进程。
  拒绝。

## 5. 红色测试与映射

文件：`tests/test_dcu_control_path.c`，已在 `tests/CMakeLists.txt` 注册为
`test_dcu_control_path`，并加 `-Wl,--wrap=edge_api_raw_io`。

| 用例 | 假表行为 | 期望 |
| --- | --- | --- |
| `test_verified_9c_is_success` | 回 `68 addr 68 9C 00 CS 16` | 提交返回 0；完成回调 1 次且 `status=0`；线上帧 ctrl=0x1C、L=0x10、N1=0x1A、地址匹配、CS 正确；raw_io 计数 0 |
| `test_dc_is_error` | 回 `68 addr 68 DC 01 (02+33) CS 16` | 回调 1 次且 `status!=0`；raw_io 计数 0 |
| `test_bad_cs_is_error` | 回 9C 帧但 CS 取反 | 回调 1 次且 `status!=0`；raw_io 计数 0 |
| `test_missing_response_is_error` | 不回 | 回调在 watchdog 之前到达且 `status!=0`；raw_io 计数 0 |

独立预期推导（verifier 可直接复核）：

1. 表地址 `"563412"` 经 `dcu_driver_adapter_set_meters` 的 6 字节 BCD 规则得到
   `{12 34 56 00 00 00}`（低字节先）。
2. 1CH 请求数据域 16 字节：密码 `02 00 00 00`、操作者 `00 00 00 00`、N1=`1A`、
   N2=`00`、N3..N8 为未来时刻 BCD；每字节 +0x33 上线，L=`10`，整帧 28 字节，
   前面 4 个 `FE` 唤醒符。
3. 9C 正常应答按 DL/T 645-2007 7.13 和本仓台架模型为无数据域，L=`00`，整帧 12 字节。
4. 完成回调 `status` 来自引擎结算：成功 `0`，解码失败 `-2`，超时 `-3`。

红色证据：实现前 `tests/test_dcu_control_path.c` 无法编译，因为
`dcu_node_execute_control` 现有声明只有 4 个参数，且 `edge_api.h` 没有控制入口。
原始编译输出见 `docs/evidence/DCU-D-18/red.log`。

## 6. 实现后的验收判据

1. `ctest -R 'test_dcu_control_path|test_dlt645_control|test_dcu_node'` 全绿。
2. 正例线上帧断言全部成立；四个用例的 raw_io 计数都为 0。
3. `grep -n "edge_api_raw_io" cmd/dcu/dcu_node.c` 无命中；控制函数不再包含
   `dlt645_build_ctrl_request`、`net_buf_alloc`、CS/0x33 逻辑。
4. OI 8000 标准方法的 DAR 2/5 行为与对象计数不变。
5. `tests/test_dlt645_control.c` 的字节级帧测试保持绿，证明组帧仍在协议层。
6. 不新增 `contracts/schema/core_readonly_whitelist.txt` 条目；不碰 `modules/edge_core`。

## 7. 非目标

- 不接真实继电器 DO；不填继电器 OAD 映射；OI 8000 标准方法保持 fail-closed。
- 不扩展跳合闸之外的报警/保电产品路径；这些控制码只留在 codec。
- 不新增重试、退避、命令队列或去重（D-22 另立）。
- 不改读/写路径的缩放、元数据、超时语义。
- 不改 698 对象表、Class 20 ACL、DAR 映射。
- 不做同步阻塞等待，不在事件循环里重入。
- 本轮不构建全仓、不跑全量 ctest。

## 8. 决定与遗留分叉

1. **契约选项**：已拍板 **Option A**。控制是显式动作，不是写重载。
2. **foundation 公开契约签核**：`foundation/include/edge_driver.h`、
   `foundation/include/arbiter_types.h`、`foundation/include/dlt645_codec.h` 都已按
   Option A 修改。三者不在自动保护清单内，不需要 whitelist 条目；合并请求携带本次
   契约变更与签核。
3. **异步签名**：已按批准把 `dcu_node_execute_control` 改为 6 参异步，
   `dcu_control_sink_t` 同步改签名；`tests/test_dcu_node.c` 的 4 参调用已更新。
4. **领域事件时机**：`REMOTE_TRIP` 保持在提交时发出，作为尝试审计；已验证执行语义
   属于事件消费方的后续工作。
5. **地址表覆盖**：控制与读路径共用 `edge_api_set_protocol_meta` 的地址表。
   `dcu_driver_adapter_set_meters` 当前只取地址末 6 位；若现场使用 12 位 TSA，
   地址表本身需要单独修，不混入 D-18。
6. **9C 严格 L=0**：已按批准保持严格；现场表计若在 9C 带回数据域，需设备实测证据后
   再放宽。
7. **驱动不支持控制时的行为**：`req_prepare_control == NULL` 时请求层直接失败，
   不排队、不降级，无配置开关。

## 9. 实现状态与证据（2026-11-30）

已实现的契约与代码：

1. `foundation/include/arbiter_types.h` 追加 `CMD_ACTION_CONTROL`。
2. `foundation/include/edge_driver.h` 末尾追加可选 `req_prepare_control`，NULL 即拒绝。
3. `foundation/include/dlt645_codec.h` 增加 `dlt645_ctrl_desc_t`。
4. `modules/edge_api/include/edge_api.h` 与 `src/edge_api.c` 增加 `edge_api_control`，
   HIGH 优先级、2000 ms 超时。
5. `modules/edge_io/src/requests/req_driver_legacy.{h,c}` 增加控制请求分支：
   只走 `req_prepare_control`，复用 `req_encode`/`req_decode`，完成回调只回 status；
   控制描述在提交时复制到请求的 `drv_priv` scratch，异步 setup 不依赖调用方栈帧，
   也不新增堆分配。
6. `adapters/io_drivers/src/driver_dlt645.{h,c}` 实现控制准备、1CH 组帧与 9C/DC 校验：
   地址必须匹配，9C 必须 L=0，DC 必须 L=1 并记录错误码，CS 与 0x16 结束符都要验。
7. `cmd/dcu/dcu_node.c` 改为构造 `dlt645_ctrl_desc_t` 并调用 `edge_api_control`；
   删除 cmd 内的 `dlt645_build_ctrl_request`、`net_buf_alloc` 与 `edge_api_raw_io`。
8. `cmd/dcu/dcu_router.h`、`dcu_698_class_control.c`、`tests/test_dcu_node.c` 跟进异步签名。
9. `tests/test_dcu_control_path.c` 的红色用例在签名落地后应转绿，等待重活轮执行。

守卫：`ci/mutation_guards.tsv` 新增 `DCU-D18-control-response-verified`，把 9C/DC
判别变异成"DC 也算成功"，要求 `test_dcu_control_path` 变红。find 串在文件中恰好
出现一次；runner 的 `--selftest` 已通过。

证据：

- `docs/evidence/DCU-D-18/red.log`：实现前的编译红，`dcu_node_execute_control`
  参数数量不符。
- `docs/evidence/DCU-D-18/compile.log`：实现后 10 个相关 C 文件按项目完整告警集
  （`-Wall -Wextra -Wconversion -Wmissing-prototypes` 等）`-fsyntax-only` 全部 rc=0，
  无 warning/error。
- `docs/evidence/DCU-D-18/mutation.log`：manifest 行解析、find 唯一性、runner
  `--selftest`，以及真实变异运行的 red/green 原始输出。
- `docs/evidence/DCU-D-18/guards.log`：协议 ID 隔离、动态内存、strncpy 边界、分配判空、
  资源纪律（heap_calls=176 未升）、栈用量、平面隔离、组合根、组件边界九个守卫的
  live 输出，全部 rc=0。

重活轮结果（2026-12-01）：

- `build.log`：`cmake --build build -j4` 1026/1026，exit 0，第一方 warning 0
  （唯一 warning 在 third-party open62541）。
- `focused.log`：`test_dcu_control_path`、`test_dlt645_control`、`test_dcu_node`、
  `test_dcu_runtime_health` 4/4 通过。
- `tests.log`：`ctest -j4 -E '^app_platform_e2e$'` 443/443 通过（新增 D-18 用例使总数
  从 442 变 443），103.79 s。
- `runtime.log`：`acceptance/run.sh dcu` 2/2 任务退出 0（dcu_acceptance 3 passed、
  dcu_northbound 35 passed）。
- `asan-build.log` / `asan.log`：`build-asan` 的 `test_dcu_control_path` 构建 exit 0，
  `ASAN_OPTIONS=detect_leaks=1:halt_on_error=1` 直跑 4/4 通过，无 sanitizer/leak 报告。
- `mutation.log`：`run_mutation_guards.py --build build --only
  DCU-D18-control-response-verified` 变异后 test rc=8（红），恢复后 rc=0（绿），
  driver 源文件按字节恢复。
- `static.log`：build warnings、SRP、doc references、public structs、
  caller-allocated storage、component boundary、protocol ID isolation 全部 rc=0。

## 10. 审计补测五栏（2026-12-01，D-18-tests 轮）

审计结论：`D-18-tests NOT VERIFIED`（缺无 `req_prepare_control` 驱动的拒绝/不降级测试，
缺错地址/错控制码/坏结束符/9C L>0 负例）、`D-18-trace NOT VERIFIED`（00:66 仍引
branch tip）。本轮只补测试、守卫与 trace，不改生产控制路径。

| 业务规则 | 不变量 | 可观测输出 | 验收判据 | 非目标 |
| --- | --- | --- | --- | --- |
| T1 驱动能力门控：驱动未实现 `req_prepare_control`（NULL）时，`CMD_ACTION_CONTROL` 必须以失败结算（完成回调 `status != 0`），不得降级到 `req_prepare`/`req_encode`/`encode_request`/`encode_write`/`raw_io`。 | 控制请求提交后完成回调恰好一次；能力缺失路径不产生 `status=0`；mock 驱动的 prepare/encode/decode 计数恒为 0。 | 完成回调 `status`；`g_mock_prepare_calls` / `g_mock_encode_calls` / `g_mock_decode_calls`；`g_raw_io_calls`。 | 新增 `test_control_without_prepare_control_is_rejected`：回调非 0，三个 mock 计数与 raw_io 计数均为 0。 | 不改生产代码；不为 mock 协议新增注册入口。 |
| T2 应答负例：表地址不符的 9C、控制码 0x94（写应答冒充控制应答）、末字节非 0x16、9C 且 L=1，全部结算失败；成功只属于地址匹配、控制码 9C、L=0、CS 与 0x16 都正确的应答。 | 任一负例都不产生 `status=0`；负例的失败来自应答校验（不是 2000 ms 超时）；每个负例线上请求帧恰好一帧且 raw_io 计数为 0。 | 完成回调 `status`；`g_raw_io_calls`；PTY 侧请求帧计数与 N1=0x1A。 | 新增四个用例各回调一次且 `status != 0`，raw_io 计数 0，请求帧计数 1；既有 9C/DC/坏 CS/超时四例保持绿。 | 不改 DLT645 帧格式；不放宽 9C 严格 L=0；不覆盖其它控制码族。 |
| T3 回归：既有 9C 成功、DC 失败、坏 CS、无应答四例的行为与断言不变。 | 成功仍只由 9C 校验通过产生；`raw_io` 始终不承载控制。 | 同既有用例。 | `test_dcu_control_path` 9 例全绿。 | 不改变既有用例期望。 |
| T4 守卫：变异“缺 `req_prepare_control` 即拒绝”分支，使控制落入读/写路径。 | 变异只中和门控，不引入崩溃；恢复前后源文件按字节还原。 | mutation runner 的 test rc。 | `DCU-D18-control-capability-gate` 变异后能力门控用例 rc=8（红），恢复后 rc=0（绿）。 | 不新增其它 mutation 行。 |
| T5 证据：测试与 trace 可复核。 | 证据文件记录原始命令与输出；trace 指向实际合并点。 | `docs/evidence/DCU-D-18/tests.md`；`00-debt-register.md` D-18 行。 | `tests.md` 含 focused、mutation 红/绿、ASAN（或未跑原因）；D-18 行改为 merge `2ddf00af`（code `6590afe8`，evidence `docs/evidence/DCU-D-18/`）。 | 不跑全量 ctest；不改其它债务行。 |

独立预期：负例帧由 `_reply` 按 DL/T 645-2007 7.13 手工组帧（地址、控制码、L、CS、
结束符逐项可复核），期望值来自本规格而非实现输出。能力门控用例的红由 mutation
证明：现状门控直接拒绝，用例必须绿；变异后请求落入 mock 的 `req_prepare`/`req_encode`，
计数断言变红。

