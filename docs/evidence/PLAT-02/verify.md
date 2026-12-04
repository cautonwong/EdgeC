# PLAT-02 / D-10 验证证据：Go SHM 读端对齐 C 写端 ABI 2

- 基线：`main@fce3fd65`
- 分支：`plat/plat-02-shm-abi`（worktree `/tmp/edgec-plat-02/wt`）
- 结论：Go 读端改为 ABI 2 / 头 40 / generation；C 真实头文件的跨语言正反向用例通过；ABI 2 坏头明确拒绝且不回退 legacy；ABI 1 与 headerless 旧读路径保留；消费者改用 capacity=0 按段内真实容量读取（IEMS 为 135168）。
- C 写端未改动：`git status` 仅 3 个 `go/pkg/shm/` 文件。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | Go `Attach` 只接受 C 写端 ABI 2 段；`Create` 写合法 ABI 2 头；校验条件与 `datahub_attach` 相同：magic、abi_version、header_size、record_size、capacity 非零、data_offset、generation 非零、段大小等式；失败返回带字段名的错误。 |
| 不变量 | `shmHeader` 40 字节、`PipeMsg` 64 字节；段大小 = `data_offset + capacity * record_size`；generation 非零；ABI 2 段不得被当作 headerless legacy 解析。 |
| 可观测输出 | C helper 的 `verify` stdout（ABI/头长/容量/generation/tag/值/ts）；Go 读到的 `PipeMsg` 字段；坏头的 Go 错误串；`go test` 退出码。 |
| 验收判据 | `go test ./...`（go/ 下）全绿；C→Go、Go→C 两个方向通过；ABI/头长/capacity/generation/record_size 五类坏头全部报错且错误含对应字段名；legacy 两条用例仍绿。 |
| 非目标 | 不改 `modules/edge_core` 与 C 写端；不引入生成头；不启动真实 C DataHub 进程（helper 使用真实头文件与 `pipe_msg_t`，未链接 libedge_core）。 |

## 2. 独立期望值推导（来自 C 头文件，不来自 Go 实现）

- `modules/edge_core/include/datahub_shm.h:8-9`：`DATAHUB_SHM_ABI_VERSION 2u`、`DATAHUB_SHM_HEADER_SIZE 40u`。
- 同文件 `:17-26`：头字段 4+2+2+4+4+8+8+8 = 40；`:28-29` 有 `_Static_assert(sizeof(datahub_shm_header_t) == DATAHUB_SHM_HEADER_SIZE)`。
- `modules/edge_core/include/pipe_msg.h:78`：`_Static_assert(sizeof(PipeMsg) == 64)`。
- `modules/edge_core/src/datahub_shm.c:75`：`total_size = data_offset + capacity * sizeof(pipe_msg_t)`；capacity=8 → 40 + 8×64 = 552 字节。
- `modules/edge_core/src/datahub_shm.c:239-243`：attach 的完整接受条件（含 `generation == 0` 拒绝与大小等式）。
- `cmd/iems/iems_app.h:174-177`：`IEMS_APP_BASE 131072u`、`IEMS_APP_SLOT_TOTAL (16u * 256u)`、`IEMS_DATAHUB_CAPACITY = 135168`；消费者按 1024 打开必然容量不匹配。

因此期望：Go 能附加 C 创建的 capacity=8 段（552 字节、generation 非零）；C 能附加 Go 创建的段并读到 Go 写入的 `payload.val.f`/`ts`；任何一项头字段被破坏时 Go 返回错误；capacity=0 时 Go 应接受段内记录容量（含 4096 与 IEMS 的 135168），而不是要求调用方猜容量。

## 3. 变更（file:line）

- `go/pkg/shm/shm.go:14-16`：`ShmABIVersion=2`、`ShmHeaderSize=40`。
- `go/pkg/shm/shm.go:19-30`：`shmHeader` 增加 `Generation uint64`（共 40 字节）。
- `go/pkg/shm/shm.go:32-45`：新增只读 `legacyHeaderV1`（32 字节旧头）。
- `go/pkg/shm/shm.go:85`：`attachMapped` 按 magic+ABI 分派；ABI 2 走严格校验，ABI 1 走旧头路径，无头段仅在大小是 64 的倍数时按 headerless 读；声称 ABI 2 的坏头直接报错。
- `go/pkg/shm/shm.go:123`：`validateABI2`，逐项对应 `datahub_shm.c:239-243`，并保留 Go API 的请求 capacity 匹配检查。
- `go/pkg/shm/shm.go:147`：`attachLegacyV1`，保留旧 ABI 1 接受规则。
- `go/pkg/shm/shm.go:237-255`：Create 写 ABI 2 头；`:249-254` 写非零 generation；容量为 0 时拒绝创建。
- `go/pkg/shm/shm.go:266-277`：启动时断言 `PipeMsg`/`shmHeader`/`legacyHeaderV1` 尺寸。
- `go/pkg/shm/cross_language_test.go:17`：C helper 源码，包含真实 `datahub_shm.h`（因此使用 `DATAHUB_SHM_*`、`datahub_shm_header_t`、`pipe_msg_t`），不再复制 ABI 数字。
- `go/pkg/shm/cross_language_test.go:272`：helper 编译；`:331` Go 读 C 创建段；`:362` C 读 Go 创建段；`:381` 五类坏头拒绝；`:417` 并发 seqlock 回归。
- `go/pkg/shm/cross_language_test.go:331-375`：Go 读 C 段改为表驱动，capacity 8 与 4096，统一以 `OpenShadowMatrix(name, 0)` 打开并断言段内容量。
- `go/pkg/shm/legacy_test.go:42`：新增 ABI 1 旧头读路径用例；原有 headerless 用例 `:10` 未改。
- `go/cmd/edge-api-core/main.go:628-629`：打开 IEMS 段从固定 capacity=1024 改为 0。
- `go/cmd/demo_shm/main.go:18-19`：同样改为 0（读取 C 测试创建的段）。
- `go/cmd/smart-box-gateway/main_test.go:557`：不改。该用例用 `CreateOrOpenShadowMatrix("smart_box", 16384)` 创建自己的段，是写端意图，不是 C DataHub 消费者；写端必须给出容量。

## 4. 命令与原始输出

### 4.1 C helper 编译命令与依赖

由 `buildCrossLanguageHelper`（`cross_language_test.go:272-308`）执行，测试日志原样记录：

```text
helper built: cc -O2 -std=gnu11 -Wall -Wextra -Werror \
  -I /tmp/edgec-plat-02/wt/modules/edge_core/include \
  -I /tmp/edgec-plat-02/wt/foundation/include \
  -I /tmp/edgec-plat-02/wt/.local/linux-x86_64/include \
  -o <tmp>/shm_peer <tmp>/shm_peer.c
```

依赖：真实头文件 `modules/edge_core/include/datahub_shm.h`（含 `datahub.h`→`uv.h`）；`<uv.h>` 来自仓库内已跟踪的 `.local/linux-x86_64/include`（构建系统同款前缀，`CMakeLists.txt:22`）。helper 只做类型/常量编译，不链接 libuv 或 libedge_core。

### 4.2 Go 以 capacity=0 读 C 创建/写入的段（8 与 4096）

```text
=== RUN   TestGoReadsCWrittenSegment
=== RUN   TestGoReadsCWrittenSegment/capacity_8
    cross_language_test.go:340: C create: CREATED abi=2 header_size=40 capacity=8 generation=1796005750
=== RUN   TestGoReadsCWrittenSegment/capacity_4096
    cross_language_test.go:340: C create: CREATED abi=2 header_size=40 capacity=4096 generation=1796005750
--- PASS: TestGoReadsCWrittenSegment (0.24s)
    --- PASS: TestGoReadsCWrittenSegment/capacity_8 (0.01s)
    --- PASS: TestGoReadsCWrittenSegment/capacity_4096 (0.00s)
```

断言（`cross_language_test.go:331-370`）：`OpenShadowMatrix(name, 0)` 附加后 `header.Capacity` 与映射槽数都等于 C 写入值（8 / 4096）；`ReadTag(0)` 读到 tag=7、device=9、quality=2、ts=424242、payload f=42.5、i=-7；附加头 `ABIVersion==2` 且 `Generation!=0`。

### 4.3 C 读 Go 创建的段

```text
=== RUN   TestCReadsGoCreatedSegment
    cross_language_test.go:363: helper built: ...
    cross_language_test.go:376: C verify: OK abi=2 header_size=40 capacity=8 generation=1796005503914967893 tag=0 value=42.500 ts=4242
--- PASS: TestCReadsGoCreatedSegment (0.22s)
```

`verify` 使用 `datahub_shm.c:239-243` 的同一组条件（helper 中的 `header_valid`），失败会以非零退出码结束测试。

### 4.4 负数用例（Go 拒绝坏头，且不回退 legacy）

由 C helper 用真实常量破坏一个字段，再由 `OpenShadowMatrix` 打开；原始错误：

```text
rejected corrupt abi: shm header abi_version 3 is unsupported (want 2)
rejected corrupt header_size: shm header_size 48 does not match ABI 2 header size 40
rejected corrupt capacity: shm size 552 does not match data_offset 40 + capacity 9 * record_size 64
rejected corrupt generation: shm generation is zero; segment was not created by an ABI 2 writer
rejected corrupt record_size: shm record_size 72 does not match pipe_msg_t size 64
```

用例同时断言错误串不含 `legacy`，证明 ABI 2 段没有被静默降级为 headerless。

### 4.5 旧读路径

```text
--- PASS: TestOpenLegacyHeaderlessShadow (0.00s)
--- PASS: TestOpenLegacyV1HeaderShadow (0.00s)
```

### 4.6 并发 seqlock（回归）

```text
--- PASS: TestCrossLanguageConcurrentSeqlock (1.32s)
```

### 4.7 全量与静态检查

```text
$ cd /tmp/edgec-plat-02/wt/go && gofmt -l pkg/shm/ cmd/edge-api-core/ cmd/demo_shm/   # 无输出
$ go vet ./...                                        # exit 0，无输出
$ go test -count=1 ./...
ok  	edgeos.go/cmd/edge-api-core	0.984s
ok  	edgeos.go/cmd/smart-box-gateway	6.054s
ok  	edgeos.go/internal/apptask	0.302s
ok  	edgeos.go/internal/logger	0.013s
ok  	edgeos.go/internal/p2p	3.292s
ok  	edgeos.go/internal/platformbackup	2.070s
ok  	edgeos.go/internal/prescription	0.111s
ok  	edgeos.go/internal/twin	0.007s
ok  	edgeos.go/internal/voice	0.003s
ok  	edgeos.go/internal/webrtc	0.002s
ok  	edgeos.go/pkg/shm	1.800s
```

退出码 0。

## 5. 复核补轮：消费者按段内真实容量读取

复核发现：ABI 对齐后仍有产品级缺口。IEMS 的 C DataHub 容量是
`IEMS_DATAHUB_CAPACITY = IEMS_APP_BASE + IEMS_APP_SLOT_TOTAL = 131072 + 4096 = 135168`
（`cmd/iems/iems_app.h:174-177`），而 `edge-api-core` 仍以 1024 打开
（`go/cmd/edge-api-core/main.go:628`，改前）。`validateABI2` 的请求容量检查会因此报
`capacity 135168 does not match requested 1024`，D-10 的“edge-api-core 读不到 DataHub”没有真正闭合。

修复：消费者一律以 `capacity=0` 打开，表示接受段头记录的容量。

- `go/cmd/edge-api-core/main.go:628-629`：1024 → 0（IEMS 消费者）。
- `go/cmd/demo_shm/main.go:18-19`：1024 → 0（读取 C 测试创建的段）。
- `go/cmd/smart-box-gateway/main_test.go:557`：保持 16384。该用例自己创建段，属于写端，必须显式给容量；不是 C DataHub 消费者。
- `go/pkg/shm/cross_language_test.go:331-370`：正例改为 C 创建 capacity=8 与 4096 两段，Go 均以 0 打开，断言 `header.Capacity` 与槽数等于段内值并读到槽 0 数据。

独立期望：135168 = 131072（产品 tag 区）+ 16×256（应用槽）；旧常数 1024 小于该值，改前必然失败；4096 也大于 1024，证明修复不是只对 8 槽小段成立。写端容量定义（`cmd/iems/iems_app.h`）与 C 侧均未改。

## 6. 只读边界确认

`git status --short`：

```text
 M go/cmd/demo_shm/main.go
 M go/cmd/edge-api-core/main.go
 M go/pkg/shm/cross_language_test.go
 M go/pkg/shm/legacy_test.go
 M go/pkg/shm/shm.go
```

`modules/edge_core`、`foundation`、`contracts`、`cmd/iems` 均未改。

## 7. 已知边界与风险

1. helper 复刻的是 `datahub_shm_init` 的写头顺序（`datahub_shm.c:139-149`），并直接包含真实头文件；它没有链接 libedge_core 去调用真实 `datahub_shm_init`。链接需要 libuv/shmring/日志等整套依赖，超出本任务范围。
2. generation：C 用 `uv_hrtime()`，Go 用 `time.Now().UnixNano()`；ABI 只要求非零且每次重建变化，二者都满足。
3. 消费者把 mmap 长期缓存；按 `datahub_shm.h:11-16` 的语义，写端重建段（generation 变化）后长连接消费者需重新打开。本次不改重挂逻辑，需在进程重启或上层重连时完成。
4. helper 的 include 路径依赖仓库内跟踪的 `.local/linux-<arch>/include/uv.h`；缺失时用例显式 `t.Skip`，不会假绿（本机证据中已实际编译运行）。

## 8. 复现

```bash
cd /tmp/edgec-plat-02/wt/go
go test -count=1 -v ./pkg/shm/
go test -count=1 ./...
```
