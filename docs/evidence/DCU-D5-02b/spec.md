# DCU-D5-02b 五栏规格：Class 3 谐波对象（0x200D/0x200E）表驱动接线

## 1. 业务规则（Business Rules）

- 新建内聚静态存储适配器 `cmd/dcu/dcu_698_harmonic.{h,c}`（并在 `cmd/dcu/CMakeLists.txt` 注册）：
  - 静态保存 `0x200D`（电压谐波含有率）与 `0x200E`（电流谐波含有率）三相（A=0, B=1, C=2）`dcu_harmonic_analysis_t` 快照及 `sampled[2][3]` 标志位。
  - `void dcu_698_harmonic_reset(void);`：清零全部快照与标志。
  - `int dcu_698_harmonic_update(uint16_t oi, uint8_t phase_idx, double fundamental, const double *components);`：校验 `oi` 为 `0x200D` 或 `0x200E`、`phase_idx < 3`，调用 `dcu_analyze_harmonics_thd(fundamental, components, &slot)` 并将 `sampled` 置 `true`。
  - `int dcu_698_harmonic_read_axdr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap, size_t *len);`：
    - `attr_id` 对应 A2（A 相，phase 0）、A3（B 相，phase 1）、A4（C 相，phase 2）。
    - 非 `0x200D`/`0x200E` 返回 `EDGE_SLAVE_SRC_NOT_FOUND`；未定义的属性号返回 `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）；未实现的已定义属性（如 A1/A5/A6）或对应相尚未采样（`!sampled`）返回 `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5），绝不伪造 0 值谐波。
    - 已采样时按 A-XDR 编码 `array[30]`（`0x01 0x1E`）共 30 个 `long`（tag `0x10`，2 字节有符号大端，单位 `0.01%`，对应 2..31 次谐波含有率 `harmonic_pct[2..31] * 100.0` 四舍五入并限幅至 `[INT16_MIN, INT16_MAX]`）。
- 在 `cmd/dcu/dcu_698_object_model.c` 中：
  - 将 `0x200D` 与 `0x200E` 行配置 `.read_axdr = dcu_698_harmonic_read_axdr` 与 `.attr_mask = {[BYTE(2)] = BIT(2) | BIT(3) | BIT(4)}`。
  - 在 `dcu_698_object_model_init` 与 `dcu_698_object_model_reset` 中调用 `dcu_698_harmonic_reset()`。
- **严禁**修改 `cmd/dcu/dcu_698_axdr.c`。

## 2. 不变量（Invariants）

- 零动态内存分配（`check_no_dynamic_memory.py` 绿）。
- 协议 OI/OAD 常量仅存在于 `cmd/` 下（`check_protocol_id_isolation.py` 绿）。
- 对象表总行数（143）与 ACL 条目数（138）保持不变（`0x200D`/`0x200E` 已在 `dcu_698_appconn.c` 广告 A1..A6）。
- 未采样时只返回 DAR 5，不伪造全零谐波数组。

## 3. 可观测输出（Observable Outputs）

- 未调用 `dcu_698_harmonic_update` 时，`dcu_north_resolve_axdr(ctx, 0x200D0200, ...)` 返回 `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5）。
- 调用 `dcu_698_harmonic_update(0x200D, 0, 220.0, components)` 后，`0x200D0200` 返回 `01 1E` + 30 个 `10 <hi> <lo>`（92 字节载荷）。
- `0x200D0500` 返回 DAR 5，`0x200D0900` 返回 DAR 4。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- 新增 `tests/test_dcu_698_harmonic.c`（并在 `tests/CMakeLists.txt` 注册），覆盖未采样 DAR 5、2..31 次编码精度、A2/A3/A4 分相隔离与 DAR 4/5 边界，测试全过且 ASAN 绿。
- `ci/mutation_guards.tsv` 新增一条针对 `0x200D` `read_axdr` 接线的变异守卫（先证红、恢复后证绿）。

## 5. 非目标（Non-Goals）

- 不在 `dcu_698_axdr.c` 中新增任何函数。
- 不接入真实硬件采样 ADC 驱动（通过 `dcu_698_harmonic_update` 端口驱动）。
