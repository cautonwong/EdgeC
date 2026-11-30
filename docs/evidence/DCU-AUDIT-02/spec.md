# DCU-AUDIT-02 五栏规格：Class 18 F001 文件分块传输标准一致性

标准依据：`docs/698_parsed.md` 表 176/表 177（`:4825-4905`）、表 A.11（`:8977-9022`）。
拍板：2026-11-30 operator「跟标准修，缺源回 DAR 5」（`docs/plans/2026-11-30-dcu-audit-task-pool.md` AUDIT-02）。

## 1. 业务规则

1. **对象与集合**：OI `0xF001`（IC 18 文件分块传输管理）按表 A.11 定义 A3 命令结果、A4 传输块状态字，
   方法 7 启动传输、8 写文件、9 读文件、10 软件比对。A1 逻辑名与 A2 文件信息沿用现状。
   F000/F002 的属性/方法可达性、DAR 与对象行保持不变。

2. **A3 命令结果 ∷= enum**（表 176 属性 3，`:4851`）。GET A3 编码为
   `0x16 <1 字节枚举值>`。枚举值只取标准集合：0…99 为传输进度百分比，100 传输或执行成功，
   101…103 正在建立连接/远程登录/执行，104 文件或目录不存在，105 操作不允许，106 传输中断，
   107 校验失败，108 转发失败，109 代收失败，110 建立连接失败，111 远程登录失败，112 存储空间不足，
   255 复位后默认值。复位/无会话为 255；M7 启动后为 0；M8 每写一块按
   `floor(已写块数 * 99 / 总块数)` 更新；最后一块写完后为 100。产品不伪造 107（见非目标）。

3. **A4 传输块状态字 ∷= bit-string，只读**（表 A.11，`:8977`）。GET A4 编码为
   `0x04 <比特数> <ceil(比特数/8) 字节>`。`bitN=1` 表示第 N 块传输成功（N 从 0 起，范围 0…总块数-1）。
   比特按 A-XDR BIT STRING 规则高位在前：bitN 位于第 N/8 字节的掩码 `0x80 >> (N%8)`。
   依据：A-XDR 遵循 ASN.1 BIT STRING（DL/T 790.6-2010，`docs/698_parsed.md:3691`）；
   本仓库 A2 文件属性的 `0xC0 = 读|写` 已按此约定编码（`cmd/dcu/dcu_698_file.c:200`）。
   无会话时比特数为 0（空 bit-string），不伪造块状态。A4 的状态只由 M8 写块推进；M9 读块不改变 A4。

4. **M7 启动传输（表 A.11，`:8981-8989`）**。参数严格为
   `structure(3)`：
   1. 文件信息 `structure(6)`：源文件 visible-string、目标文件 visible-string、
      文件大小 double-long-unsigned、文件属性 bit-string(SIZE(3))、文件版本 visible-string、
      文件类别 enum（表 176 属性 2，`:4831-4850`）；
   2. 传输块大小 long-unsigned；
   3. 校验 `structure(2)`：校验类型 enum、校验值 octet-string（表 177 方法 4，`:4887-4898`）。
   任何标签/个数/尾随字节不符返回 DAR 7。解码成功后用文件大小、传输块大小建立内存会话；
   文件路径只用于 A2 回读（目标文件非空取目标文件，否则取源文件，都为空则 DAR 5，无文件标识），
   不打开也不落盘任何文件。校验类型 0（CRC）要求校验值 4 字节，保存为会话期望值；
   类型 1/2/255 无实现来源，返回 DAR 5。文件大小/块大小超出会话上限（16384 B / 256 B / 64 块）
   沿用现状返回 DAR 7（参数超出产品支持范围，非本单审计项）。

5. **M8 写文件（表 A.11，`:8990-9000`）**。参数已是标准
   `structure(2){块序号 long-unsigned, 块数据 octet-string}`，解码不变。写块成功时置 A4 对应位、
   更新 A3；重复写同一块幂等覆盖。无会话返回 DAR 2，越界块号/块长不符返回 DAR 7（沿用现状）。

6. **M9 读文件（表 A.11，`:9001-9007`）**。参数严格为
   `structure(1){块序号 long-unsigned}`；应答为 `structure(1){块数据 octet-string}`。
   参数形状错误返回 DAR 7。无会话（源文件不存在）返回 DAR 5；块未写入返回 DAR 2；
   块号越界返回 DAR 7。命中块时 ACTION 应答 Data 必须为 `0x02 0x01 0x09 <长度> <块字节>`
   （structure(1) 包一个 octet-string），DAR 0。应答数据经第 6 节 option B 的 `action_result`
   端口回填；端口失败时驱动回失败 DAR，不空 Data 假成功。

7. **M10 软件比对（表 A.11，`:9008-9020`）**。参数严格为
   `structure(5){CPU 编号 unsigned, 密钥索引 unsigned, 因子起始地址 double-long-unsigned,
   数据起始地址 double-long-unsigned, 待加密数据长度 long-unsigned}`。
   形状错误返回 DAR 7；形状正确但产品没有 ESAM/密钥/待比对软件镜像来源，返回 DAR 5。
   M10 不再执行 CRC 校验，也不得回 DAR 0。

8. **缺源 DAR 口径**：`EDGE_SLAVE_SRC_CLASS_MISMATCH`（-21）→ DAR 5（类/OI 已定义但产品无来源）；
   `EDGE_SLAVE_SRC_TYPE_MISMATCH`（-22）→ DAR 7（A-XDR 形状错误）；
   `EDGE_SLAVE_SRC_TEMPORARY`（-24）→ DAR 2；`EDGE_SLAVE_SRC_NOT_FOUND`（-20）→ DAR 6。
   M9 无会话由 DAR 6 改为 DAR 5；M10 由 CRC 校验的 DAR 0/2/6/7 改为恒 DAR 5（形状错误仍 DAR 7）。

9. **广告一致性**：F001 对象 `attr_mask` 增加 A4（A2|A3|A4）；ACL 已广告 A1..A4、方法 1..10，
   `k_oi_max_attr` 已登记 F001 最大属性 4，方法掩码已含 M7/M8/M9/M10，均不变。
   SET 路径仍由 ACL 只读广告拒为 DAR 3，不变。

## 2. 不变量

1. 零动态内存：会话仍是文件作用域 `static` 存储，缓冲上界 16384 B、位图 8 B、块 256 B。
2. 线上形状严格：F001 A3 只编 enum，A4 只编 bit-string；M7/M8/M9/M10 的 structure 个数与字段标签
   精确匹配，截断、错标签、错个数、尾随字节（TimeTag 除外）一律 DAR 7。
3. 状态一致：A3 枚举值恒在标准集合内；A4 比特数恒等于会话总块数（无会话为 0），
   最后字节超出总块数的位恒为 0；A4 已置位与 A3 进度不矛盾。
4. 诚实 DAR：没有 ESAM/密钥/软件镜像来源时 M10 恒 DAR 5；没有会话时 M9 恒 DAR 5；
   不出现「DAR 0 但应答 Data 为空」的 M9 空心成功。
5. F000/F002 可见行为不变：GET 仍 DAR 5（ACL 广告、对象空掩码），ACTION 1..8 仍 DAR 5，
   SET 仍 DAR 3。
6. 对象表、ACL 表、附录 A 上限三处对 F001 的属性/方法集合判断一致。

## 3. 可观测输出

1. GET `0xF001 A3`（无会话）：Data = `16 FF`。
2. GET `0xF001 A3`（M7 启动后）：Data = `16 00`；写完全部块后 Data = `16 64`。
3. GET `0xF001 A4`（无会话）：Data = `04 00`。
4. GET `0xF001 A4`（总块数 2，已写第 0、1 块）：Data = `04 02 C0`
   （bit0/bit1 置位，高位在前）；先写第 1 块再写第 0 块结果相同。
5. ACTION `0xF001 M7` 标准帧：`02 03` + `02 06` + `0A <源文件>` + `0A <目标文件>`
   + `06 <4 字节文件大小>` + `04 03 <1 字节属性>` + `0A <版本>` + `16 <文件类别>`
   + `12 <2 字节块大小>` + `02 02` + `16 <校验类型>` + `09 <长度><校验值>`
   → DAR 0。旧 `structure(4)` 帧 → DAR 7。
6. ACTION `0xF001 M8`：`02 02 12 <块序号> 09 <长度><块数据>` → DAR 0。
7. ACTION `0xF001 M9`：`02 01 12 <块序号>` → DAR 0，应答 Data = `02 01 09 <长度><块数据>`；
   无会话 → DAR 5；未写块 → DAR 2；裸 long-unsigned 旧帧 → DAR 7。
8. ACTION `0xF001 M10` 标准帧：`02 05 11 <CPU> 11 <密钥索引> 06 <因子地址4> 06 <数据地址4>
   12 <长度2>` → DAR 5；NULL 或旧帧 → DAR 7。
9. ACL GET：F001 A4 不再 DAR 3/5，返回第 3/4 条 Data；F000/F002 A4 仍 DAR 5。

## 4. 验收判据

1. 新增标准帧测试：A3 enum、A4 bit-string（含高位在前与无会话空串）、M7 `structure(3)`、
   M9 `structure(1)` 及应答块数据、M10 `structure(5)` → DAR 5；**在旧实现上必红**，
   原始红输出存 `docs/evidence/DCU-AUDIT-02/red.log`。
2. 修复后同一组测试全绿；`ctest --test-dir build -R 'dcu|dlt698' --output-on-failure` 全绿；
   原始输出存 `tests.log`。
3. 回归测试锁住旧非标帧（M7 `structure(4)`、M9 裸 long-unsigned、M10 NULL）仍回 DAR 7，
   防止退回非标解码。
4. 变异守卫：把 A3/A4 编码换回旧布局（A3 编位图、A4 回 DAR 5）或把 M10 改回 CRC 校验后，
   上述测试必须变红；登记 `ci/mutation_guards.tsv`，先证红后证绿。
5. Clean Release 构建（`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release`）无新增第一方告警。
6. 独立预期：verifier 从 `docs/698_parsed.md:4816-4905,8974-9022` 独立推导至少一个 A3/A4/M7
   wire 期望值并写入 `verify.md`。

## 5. 非目标

- 不实现持久文件存储、真实文件系统、DFU 激活/回滚、M4 校验、M10 加密或软件镜像来源。
- 不改变 F000/F002 的可见行为与对象行；不新增 OI；不改变 F001 的 ACL 属性/方法广告集合。
- 不实现断点续传（A5 当前指针属 F000 表 A.11，不在 F001）。
- 不扩大 64 块 / 256 B / 16384 B 会话上限，不引入动态内存。
- 不改 `accept_action` 签名；只新增可选 `action_result` 端口（第 6 节 option B，verifier 已签核，
  白名单条目见 `contracts/schema/core_readonly_whitelist.txt`）。
- 模块拆分：F001 的 M7/M8/M9/M10 解码、BIT STRING 辅助、`read_file`/`action_file` 与 M9 应答暂存
  放在 `cmd/dcu/dcu_698_file_axdr.c`；公开原型仍在 `cmd/dcu/dcu_698_axdr.h`，对象模型与北向适配器
  调用点不变，`dcu_698_axdr.c` 保持 < 1500 行（SRP 门禁）。拆分不改行为。

## 6. M9 ACTION 应答数据通道（决策：option B，已实现）

**决策（2026-11-30，verifier）**：选 **option B**。新增可选端口
`int (*action_result)(ctx, omd, uint8_t *buf, size_t cap, size_t *len)`；`accept_action`
签名与 106 处测试调用不变。`edge_slave_plane.h` 已有白名单条目，在其上方加 AUDIT-02 注释，
合入请求携带架构签核。

**事实（base `9127375d` 核验；行号是改动前的）**

1. 从站端口契约 `edge_slave_source_ops_t.accept_action` 只返回 `int`
   （`foundation/include/edge_slave_plane.h:141`），没有应答数据出参。
2. 驱动收到 `accept_action` 的返回值后，只把 DAR 写入 ACTION-Response，Data 恒为 `NULL, 0`
   （`adapters/io_drivers/src/driver_dlt698.c:893-906`）。因此 M9 的块数据无法到达线上。
3. `dcu_698_object_t.action_axdr` 也只返回 `int`
   （`cmd/dcu/dcu_698_object_model.h:48-49`）；`dcu_698_axdr_action_file` 以
   `dcu_698_call(omd, &file_op, NULL)` 丢弃 result（`cmd/dcu/dcu_698_axdr.c:687-693`），
   `_file_method` 的 M9 分支只在 `result != NULL` 时才写块数据
   （`cmd/dcu/dcu_698_object_model.c:33-38`）。
4. 编解码层已经支持带 Data 的 ACTION-Response：`dlt698_encode_action_response` 有 `data/dlen`
   参数（`foundation/include/dlt698_codec.h:340-342`），测试也验证过带返回数据的帧
   （`tests/test_dlt698_conformance_suite.c:637`）。缺口只在「产品 → 驱动」的出参通道。

**实现（option B）**

1. `foundation/include/edge_slave_plane.h`：新增 `EDGE_SLAVE_ACTION_RESULT_MAX = 512` 与
   `action_result` 可选端口；`accept_action` 不变。
2. `adapters/io_drivers/src/driver_dlt698.c`：`accept_action` 返回 0 后调用一次
   `action_result`；`*len > 0` 时把 Data 编进 ACTION-Response，端口返回非 0 时改回失败 DAR。
3. `cmd/dcu/dcu_698_file_axdr.c`：F001 M9 成功后把 `structure(1){octet-string}` 暂存为应答 Data；
   `dcu_698_axdr_take_action_result` 校验 OMD 后取走，容量不够返回 DAR 7 而不是静默丢数据。
4. `cmd/dcu/dcu_north_adapter.c`：把 `dcu_698_axdr_action_result` 直接注册到生产
   `edge_slave_source_ops_t`（组合根不包一层，保持 205 行预算内）。
5. `contracts/schema/core_readonly_whitelist.txt`：`foundation/include/edge_slave_plane.h`
   条目上方加 AUDIT-02 注释（option B，签名不变）。

**备选（未采用，留档）**：A 扩展现有 `accept_action` 出参（106 处测试调用要改）；
C 回调式（同 A 的签名破坏面）；D 不扩展契约、M9 回 DAR 5（不满足标准应答块数据）。
