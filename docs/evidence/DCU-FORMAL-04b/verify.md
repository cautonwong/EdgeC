# DCU-FORMAL-04b 验证记录：GET-NormalList 多条目成功编码有界证明

规格：`docs/evidence/DCU-FORMAL-04b/spec.md`（实现、测试、本文件引用同一份规格）。

## 变更工件

- `formal/cbmc/dlt698_encode_get_list_multi.c`：直接 `#include` 生产
  `foundation/src/protocol/dlt698_codec.c` 与 `foundation/src/net_buf.c`，`NDEBUG` 模拟 Release。
  两个入口 `get_list_two` / `get_list_three`，`main()` 依次调用。
- `formal/manifest/dcu.tsv`：新增 proof + cover 两行（property_count 3383，sync `6dcebff3`）。
- `formal/cbmc/negative/dlt698_encode_get_list_multi_mutation.sh`：删掉临时副本里的
  `if (!_fits(b, sa, need, 0u)) return -1;` 后要求新工程报 FAILURE。
- 未改生产代码；既有 `dlt698_encode_get_list.c` 工件与断言未动。

## 有界域声明

- 固定 `n = 2` 与 `n = 3`；每项 `dar = 0`、`dlen = 1`、`data` 指向 1 字节符号缓冲。
- 地址长度 `sa.len ∈ [1,16]` 符号；容量 `cap ∈ [0,51]` 符号，`FORMAL_MULTI_LEN = 51`。
- `51 = need(6 + 3*6 = 24) + 11 + sa.len(16)`，即 n=3、最长地址下的精确帧长。
- 存储尾对齐：`__buf = storage + (51 - cap)`，`tailroom == cap`；越出 cap 即越出 `storage` 对象。
- CBMC `--unwind 52 --unwinding-assertions`（FCS `while(len--)` 最长 51 字节）。
- 每入口三条断言：`(rc == 0) == (need + 11 + sa.len <= tailroom)`；成功时
  `out.b.len <= cap`；`(data - __buf) + len <= FORMAL_MULTI_LEN`。`__CPROVER_cover(rc == 0)`。

## 命令与结果

本机（WSL2，8 核，负载约 1-4），CBMC 5.12 (`/usr/bin/cbmc`)。

1. 正例门禁
   `FORMAL_OUT_DIR=/tmp/formal-04b-r2 ./ci/scripts/check_formal.sh --strict --owner dcu`
   - 20 行全部 `PASS`；新 proof `** 0 of 3383 failed (1 iterations)` / `VERIFICATION SUCCESSFUL`；
     cover `[get_list_two.coverage.1] ... SATISFIED` 与 `[get_list_three.coverage.1] ... SATISFIED`。
   - 实测：proof 38s（另一轮 58s），cover 20s（另一轮 26s）；单次预算 300s 内收敛。
   - 日志：`/tmp/formal-04b-r2/dcu/dlt698_encode_get_list_multi.proof.log`、
     `/tmp/formal-04b-r2/dcu/dlt698_encode_get_list_multi.cover.log`、
     `/tmp/formal-04b-r2/dcu/run-manifest.tsv`。
   - **聚合预算失败（既有问题）**：门禁结尾 `❌ [FORMAL] gate took 377s > 300s`（另一轮 402s）。
     同一次运行的 18 个既有行本身合计 318s > 300s，与本次新增无关；新增两行仅 58s。

2. 负例
   `./ci/scripts/check_formal_negative.sh --strict` 预处理即失败：
   `❌ [FORMAL-NEGATIVE] Java major is '21', pinned 17`。本机只装了 OpenJDK 21，
   而 iems 分片的 TLA 负例要求 Java 17，属既有环境缺口（基分支同样失败）。
   直接按 runner 契约运行本单元脚本：
   `ROOT_DIR=/tmp/dcu-FORMAL-04b FORMAL_OUT_DIR=/tmp/formal-04b/dcu CBMC_BIN=/usr/bin/cbmc ARTIFACT=formal/cbmc/dlt698_encode_get_list_multi.c bash formal/cbmc/negative/dlt698_encode_get_list_multi_mutation.sh`
   → 退出 0（66s）；变异日志含
   `dlt698_get_list_multi: n=2 rc==0 iff capacity demand fits: FAILURE`、
   `n=2 encoded length within cap: FAILURE`、`VERIFICATION FAILED`。
   日志：`/tmp/formal-04b/dcu/negative/dlt698_encode_get_list_multi_mutation.log`。

3. Manifest 门禁
   - `python3 ci/scripts/check_formal_sync.py --root .` → `✅ 24 row(s) in 2 shard(s)`；
     13 条 warning 全部来自既有行的旧 sync，新行无 warning。
   - `python3 ci/scripts/check_formal_isolation.py --root .` → `✅ product build graph and sources are clean.`
   - `python3 ci/scripts/test_formal_manifests.py` → 10/10 通过。

## Property 计数

- 既有 6 个 DCU proof 行合计 `18437` 不变；新增 `3383`，总计 `21820`（上升，不下降）。
- `dlt698_encode_get_list.c` 仍为 `3394` / `3394`（proof / responses）。

## 残余风险

- 只证明 `n=2/3`、`dlen=1` 的成功路径；`n=0/1/4..8`、其他 `dlen` 不在本单元域内，
  任意 n 的拒绝路径仍由既有 `dlt698_encode_get_list.c` 覆盖。
- 符号数据只影响 FCS 取值，不影响控制流与边界。
- 本机聚合 300s 预算与 Java 17 pin 的失败均为既有环境问题；本单元单次运行远低于 300s。
