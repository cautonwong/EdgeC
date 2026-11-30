# DCU-D-62 comments

## 新增注释（3 条，均为代码无法表达的 why）

1. `tests/test_dcu_698_archive.c`（`__wrap_edge_api_set_protocol_meta` 前）：说明捕获点是 edge_api
   交给驱动的登记边界，快照等同驱动 `req_prepare` 实际拿到的表。没有这条，读者会以为在测内部数组。
2. `tests/test_dcu_698_archive.c`（`test_645_addr_table_follows_archive_delete` 前）：说明删除用末元素
   覆盖删除位导致下标变化，以及父提交因此把帧发给已删表。这是缺陷机理，不是步骤叙述。
3. `cmd/dcu/dcu_698_class_acq.c`（刷新调用上一行）：说明地址表是档案投影、变更后重建，避免后来者
   在别处再补一份映射。

## 删除的注释

无。既有 why 注释（`s_meter_addr_bcd` 的物理寻址说明、`dcu_bus_source.c` 的 revision 说明等）
全部保留。

## 未新增的注释

- 没有给 6000 各方法逐个加"这里会刷新"的注释：刷新只发生在包装函数一处，逐方法注释会重复同一个事实。
- 没有在 `dcu_driver_adapter_set_meters` 里补新注释：函数行为未变，仍是"从档案重建并登记"。
