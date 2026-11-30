# DCU-FORMAL-04b 五栏规格：GET-NormalList 多条目成功编码的有界证明

## 1. 业务规则（Business Rules）

- 新建独立 CBMC 工程 `formal/cbmc/dlt698_encode_get_list_multi.c`，直接包含生产
  `foundation/src/protocol/dlt698_codec.c` 与 `foundation/src/net_buf.c`（NDEBUG 模拟 Release），
  只证明**多条目成功编码**，不改生产代码。
- 有界域：固定 `n = 2` 与 `n = 3` 两个入口（`get_list_two` / `get_list_three`），每项
  `dar = 0`、`dlen = 1`、`data` 指向 1 字节符号缓冲；地址长度 `sa.len ∈ [1, 16]` 符号，
  目标缓冲容量 `cap ∈ [0, FORMAL_MULTI_LEN]` 符号。
- 每入口断言（不得放宽）：
  - `rc == 0` 当且仅当 `need + 11 + sa.len <= tailroom`，其中 `need = 6 + n * 6` 由规格
    独立重算（帧头 6 字节 APDU + 每项 OAD 4 + 数据标签 1 + 1 字节数据）；
  - 成功时 `out.b.len <= cap` 且 `data - __buf + len <= FORMAL_MULTI_LEN`（不越出存储）；
  - `__CPROVER_cover(rc == 0)`（成功路径可达，防 vacuous）。
- 既有 `dlt698_encode_get_list.c` 的 `FORMAL_MAX_LEN=24`（n=1 域）与全部断言保持不变。
- manifest 新增 proof/cover 行（`formal/manifest/dcu.tsv`），并新增负例脚本
  `formal/cbmc/negative/dlt698_encode_get_list_multi_mutation.sh`：删掉编码器里的
  `if (!_fits(b, sa, need, 0u)) return -1;`，新工程必须报出越界/断言的 FAILURE。
- 单次 CBMC 运行预算 300 秒；超时则继续缩小有界域（先固定 dlen=0，再降到 n=2 单入口），
  不得放宽断言、不得把超时当作通过。

## 2. 不变量（Invariants）

- 证明对象是生产编码器本体（`#include DLT698_CODEC_SOURCE`），不是复制出来的模型。
- 每条属性都有对应负例；负例脚本在变异副本上运行，检出 FAILURE 才算通过。
- 新 manifest 行与现有行同格式，`check_formal_sync.py` / `check_formal_isolation.py` 通过。

## 3. 可观测输出（Observable Outputs）

- `FORMAL_OUT_DIR=<tmp> ./ci/scripts/check_formal.sh --strict --owner dcu` 输出包含新工程的
  proof `VERIFICATION SUCCESSFUL`（0 failed）与 cover `SATISFIED`，且负例脚本绿。
- 原始日志路径写进 `docs/evidence/DCU-FORMAL-04b/verify.md`。

## 4. 验收判据（Acceptance Criteria）

- `./ci/scripts/check_formal.sh --strict --owner dcu` 与
  `./ci/scripts/check_formal_negative.sh --strict` 在本机通过；总 property 数上升，不减少。
- `check_formal_sync.py`、`check_formal_isolation.py` 通过。
- 现有 5 个 DCU CBMC 工程结果不变（18437 属性基线不下降）。
- 若 300 秒内仍不收敛，记录实测（变量/子句数、超时）到 `docs/evidence/DCU-FORMAL-04b/`，
  状态记 `BLOCKED（有界域仍不收敛）`，不得删断言过关。

## 5. 非目标（Non-Goals）

- 不证明 n=4..8 的任意多条目域；本单交付“n=2/3 成功路径 + 任意 n 拒绝路径”的组合覆盖。
- 不重构生产编码器。
