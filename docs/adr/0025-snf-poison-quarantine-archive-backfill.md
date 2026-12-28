# ADR-0025: `edge_north` Store-and-Forward 毒丸死信隔离区（Quarantine）与补传通道隔离

**状态**：已通过 (Accepted，2026-12-28，按 #645 v2 总规划第七部分 7.2/7.4/7.5
草案落盘，Stage 1 Sprint 1 实施；扩展
`components/edge_north/include/snf_manager.h` 与
`infra/storage/sqlite_adapters/src/snf_sqlite_adapter.c`）

一条云端永远拒收的脏数据（非法 Schema、NaN、越界时间戳）不许卡死整机
补传：毒丸必须被隔离，健康遥测零阻塞继续上传，隔离数据可查、可重试、
可清除，补发不许挤占实时通道。

## 背景

1. `snf_sqlite_adapter.c` 仅按 `WHERE synced = 0 ORDER BY wall_ts_us ASC,
   tag_id ASC LIMIT ?` 顺序读取；`snf_manager` 发布失败即整批停下等下一
   周期，队头一条毒丸（HTTP 400/422、Schema 拒收）会无限期阻塞其后
   全部健康遥测。
2. `snf_manager.h` 尚无单条重试计数与永久失败死信表，重启后失败历史
   丢失，毒丸判定无据。
3. 外部参考：Ignition 8.3 Store-and-Forward Quarantine 与 S&F 架构
   （临时故障留主队列退避、永久故障进隔离区人工处置）。

## 决策

1. **区分临时故障与永久性毒丸。**
   - 临时传输故障（断网、超时、HTTP 5xx/429）：留在主队列退避重试，
     发布回调返回一般失败（非 0 且非 `SNF_PUBLISH_ERR_PERMANENT`）。
   - 永久性毒丸（HTTP 400/422、JSON/Schema 拒收、非法 NaN/越界时间戳）：
     发布回调返回 `SNF_PUBLISH_ERR_PERMANENT` 立即隔离。
   - 传输层无法分类的一般失败走嫌疑计数：失败记录先记嫌疑、继续发本批
     其余记录；周期内至少一条成功（证明链路活着、失败是该记录自己的
     问题）嫌疑才持久化计数，连续达 `SNF_MAX_POISON_RETRIES = 3` 次
     隔离。整批全失败判定为链路故障，不计数不隔离——断网期间数据留在
     主队列，恢复后按序排空，不因毒丸机制丢数据。
2. **死信表与持久化失败计数（schema 迁移 v24）。**
   - 新增 snf_quarantine 死信表（wall_ts_us, tag_id, ts, val, q,
     fail_count, err_code, err_detail, quarantined_at_ms），
     主键 `(wall_ts_us, tag_id)` 与 `telemetry` 身份一致。
   - `telemetry` 增加 `fail_count` 列持久化单条连续失败次数，重启不丢，
     毒丸判定跨重启成立；送达确认后该行即 synced，计数自然失效。
   - `snf_store_port_t` 增加可选端口：`note_failure()`（持久化计数并
     返回新值）、`quarantine_move()`、`quarantine_list()`、
     `quarantine_retry()`（移回主队列、计数清零）、`quarantine_purge()`。
     端口为空时退化为旧行为（整批重试），既有注入方不破。
3. **隔离不阻塞健康数据。**
   - 失败记录不阻塞本批其余记录发布（毒丸嫌疑跳过、健康数据先行）；
     达隔离条件时迁入死信表。代价是嫌疑记录与后续记录的送达顺序可
     交换；全失败（链路故障）时无记录被跳过送达，恢复后仍按序排空，
     at-least-once 语义不变。无隔离端口的注入方退化为旧的整批停下。
4. **补发走独立限速通道 `_archive_backfill`。**
   - 隔离区重试（及历史补发）经独立路由 `SNF_ARCHIVE_BACKFILL_ROUTE`
     （`"_archive_backfill"`）回主队列，受令牌桶限速
     （默认 `SNF_ARCHIVE_BACKFILL_PER_SEC` 条/秒，突发上限同值），
     严禁挤占实时遥测与遥控下行。ADR-0023 的 70% 链路配额与 Retry
     Budget 落地后，本令牌桶与之叠加取严。
   - 管理器入口 `snf_manager_archive_backfill()`：在令牌额度内把隔离
     记录逐条移回主队列，返回实际移回条数；额度不足时少移或不移，
     不阻塞调用方。

## 后果

- 毒丸最多消耗 3 个同步周期（或永久错误 1 次）即离开主队列；其后健康
  数据在同一周期内继续送达。
- 隔离数据不自动删除：运维经 `quarantine_list` 查看、修复云端 Schema
  后 `quarantine_retry` 或经 `_archive_backfill` 限速补发，确认无用后
  `quarantine_purge`。隔离区膨胀本身是告警信号，不做静默清理。
- 验收门禁：向 `telemetry` 注入 1 条毒丸 + 1,000 条正常遥测，3 次
  失败后毒丸迁入 `snf_quarantine`，1,000 条正常数据 100% 送达
  （本地模拟发布回调验证，见 `tests/test_snf_quarantine.c`）。
