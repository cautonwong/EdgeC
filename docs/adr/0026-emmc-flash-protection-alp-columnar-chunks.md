# ADR-0026: 10 年 4 GB eMMC 闪存护盘——ALP-RLE 真压缩、列式 BLOB 批写与硬件磨损遥测

**状态**：已通过 (Accepted，2026-12-28，按 #645 v2 总规划第七部分 7.2/7.4/7.5
草案落盘，Stage 1 Sprint 1 实施；演进 `docs/adr/0007-storage-subsystem-hardening.md`)

现场网关的 4 GB eMMC 是整机寿命的短板：遥测逐行写 SQLite、伪压缩把每点
写成 16 B、定时全库 `VACUUM` 反复重写整库，都会把闪存提前写穿。本 ADR
锁定三件事：时序批真压缩到 ≤3.0 B/pt、列式 BLOB 批写、磨损状态可遥测；
寿命结论只认真机实测，不认估算。

## 背景

1. `infra/storage/edge_infra_storage/timeseries_compressor.c` 的
   `ts_compress_batch()` 虽计算了 Delta-of-Delta 与 XOR，却直接 `memcpy`
   原始 8 B `dod` + 8 B `xor_val`，未做任何位压缩或变长编码，每点仍占
   16 B 另加文件头，实际压缩比 < 1.0（负压缩）。
2. `sqlite_service.c` 已正确设置 `PRAGMA journal_mode=WAL;
   synchronous=NORMAL; temp_store=MEMORY; wal_autocheckpoint=1000;`，但
   `telemetry` 仍是逐样本插行，`sqlite_storage_driver.c` 的 compact 操作
   仍暴露整库 `VACUUM;`，且未接入 `/sys/block/mmcblk*/device/life_time`
   与 `pre_eol_info` 硬件磨损遥测。
3. 外部参考：CWI ALP（SIGMOD 2024）的十进制缩放 + FFOR 位打包、MSST 2026
   微块压缩反模式（<2,800 行微块膨胀）、USENIX FAST '14 写放大研究、
   Robustel Flash Manager、Linux sysfs eMMC `life_time` / `pre_eol_info`。

## 决策

1. **替换伪压缩实现，`TSDB_MAGIC` 升级 v2，保留 v1 解码兼容。**
   - v1 魔数 `0x54534442` 的存量 BLOB 必须仍可解码；新写入一律 v2 魔数
     `0x54534443`。解码器按魔数分流，未知魔数拒绝。
   - 时间戳：首点绝对值 + 首个 delta，其后 Delta-of-Delta + ZigZag Varint。
   - 浮点值：ALP 十进制缩放（选使全部可缩放值精确还原的指数）+ FFOR
     （Frame-of-Reference 位打包）与 RLE 两种编码按实际字节数择优；
     无法精确十进制缩放的异常值（NaN/Inf、-0.0、超范围）走 Exception
     侧表存原始 64 位位模式，保证任意 double 逐位无损往返。
   - 目标：工业仪表典型负载（1 Hz、2 位小数）平均 ≤ 3.0 B/pt，由压缩率
     门禁测试守住；超标即红，不靠口头承诺。
2. **列式 BLOB 批写。**
   - 内存中按 `tag_id` 聚合 100–1,000 个采样点（规避 <2,800 行微块膨胀，
     同时掉电丢失窗口可控），经 `ts_compress_batch()` 打包成 1 个 BLOB
     写入分片表 `telemetry_chunks(tag_id, start_ts_ms, end_ts_ms, count,
     codec, payload)`（schema 迁移 v23）。
   - 过期清理按时间范围删 chunk 行（配合 incremental auto_vacuum 回收），
     不再逐行删遥测。Sprint 1 先落 schema + 写入/读回最小闭环；把现有
     逐行 `telemetry` 写路径整体切换到 chunk 聚合是后续增量，不在本
     Sprint 冒充完成。
3. **废除定时/在线全库 `VACUUM`。**
   - `sqlite_storage_driver.c` 的 compact 改为 `PRAGMA incremental_vacuum`
     + WAL passive checkpoint，不再整库重写。启用 incremental
     auto_vacuum 时的一次性 `VACUUM`（`sqlite_service.c`）保留，那是
     模式切换的必需动作，不是周期维护。
   - 保留 `journal_mode=WAL; synchronous=NORMAL; wal_autocheckpoint`；
     ext4 `noatime,commit=60` 与 tmpfs 高频日志隔离属部署脚本事项，
     不在本 ADR 代码范围。
4. **硬件磨损遥测。**
   - `infra/platform/` 新增 `edge_flash_health_read()`：读取
     `/sys/block/mmcblk*/device/life_time`
     （`EXT_CSD_DEVICE_LIFE_TIME_EST_TYP_A/B`，每级 10%）与
     `pre_eol_info`（`0x01` 正常 / `0x02` 80% 预警 / `0x03` 紧急），
     并统计 `/proc/self/io` 的 `write_bytes`，供车队心跳上报。
   - 无 eMMC 的机器（开发机、SD 卡、NVMe）返回「不存在」而非错误，
     解析逻辑可独立单测（fixture 目录注入）。

## 后果

- 存量 v1 BLOB 只读兼容，新数据 v2；混读由解码器魔数分流保证。
- 压缩率门禁进入 CTest：典型负载 >3.0 B/pt 即失败，防止伪压缩回潮。
- `telemetry` 逐行路径与 chunk 路径并存期间，写入放大收益只体现在走
  chunk 的调用方；全量切换前不得宣称整机 WAF 已达标。
- 验收门禁（目标假设，以真机实测为准）：500 点 1 Hz 模拟工业负载在目标
  板卡持续写入 24 小时，目标平均每点落盘字节 ≤ 3.0 B/pt、系统级
  WAF ≤ 2.0×，以 `/proc/self/io` 与 `mmc extcsd` 实测按 TBW 公式折算
  4 GB 工业 TLC 寿命；实测未达标则禁止宣称 10 年。
