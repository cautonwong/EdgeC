# DCU-AUDIT-02 comments review

按 /no-comments 口径逐条审阅本次 diff 的注释（手工，无该 skill 时按同一规则）：

## 保留（解释 why，代码无法自证）

- `foundation/include/edge_slave_plane.h` 的 `action_result` 文档注释：说明两段式时序耦合、
  `*len == 0` 与失败语义；这是契约的一部分，保留。
- `driver_dlt698.c`「应答数据取不出来就不能回成功」：防空心成功的关键 why，保留。
- `dcu_698_file_axdr.c` `_take_bit_string` 上方：BIT STRING 长度以比特计、字节数 ceil，保留。
- `dcu_698_file_axdr.c` `_take_bytes` 上方：`dst == NULL` 只校验并跳过，保留。
- `dcu_698_file_axdr.c` `_stage_m9_response` 上方：M9 应答结构，保留。
- `dcu_698_file_axdr.c` `dcu_698_axdr_action_result` 上方：端口形状与直接注册的原因，保留。
- `dcu_698_file_axdr.c` 文件头：说明从 `dcu_698_axdr.c` 拆出的原因（SRP 1500 行），保留。
- `dcu_698_file.c` A4 编码上方：MSB-first 与内部 LSB-first 的差异，保留。
- `dcu_698_object_model.c` F001 行上方：内存会话与无 ESAM/软件镜像的来源边界，保留。
- 白名单 AUDIT-02 注释：契约变更的签核线索，保留。

## 修改

- `dcu_698_file.c` A2 文件属性注释 `read | write | exec = 0xE0` 与代码 `0xC0` 不符，
  改为 `bit0 读、bit1 写 = 0xC0（高位在前）`。这是本次 A4 位序推导的直接依据，必须准确。

## 删除

- `DCU_FILE_TAG_BIT_STRING` 宏：A3/A4 改用 `DLT698_TAG_BIT_STRING` 后无引用，按孤儿规则删除。

## HOLD

- 无。未删除任何既有 why 注释；未保留 phase 叙述式注释。
