# D-56 注释审计

- 删除的五个文件本身只有一行 `/workspaces/...` 注释，删除后无注释遗留。
- 新增 `ci/scripts/check_no_edge_io_tombstones.py` 只保留一段 why 文档字符串：说明这些文件是迁移墓碑、构建不引用、绝对路径使树不可重定位；无叙述性注释。
- `run_guard_selftest.py` 与夹具无新增注释。
- 文档改动是状态与路径更新，不是注释叙述。
