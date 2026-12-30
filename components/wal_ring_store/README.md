# wal-ring-store (`components/wal_ring_store`)

Power-loss-safe circular store for freeze-curve and event records.
Fixed-capacity ring of 96-byte frames (64-byte payload) over a
consumer-owned block port (`edge_wal_block_port_t`: read/write/sync at byte
offsets). Caller-allocated, zero heap, component opens no files.

- **Provides:** `wal_ring_store` — append with monotonic seq, recovery scan,
  read-by-seq, oldest→newest iteration, observable gap/corruption stats.
- **Requires:** `wal_block` port from the composition root (file, raw
  partition, or test double). Port contract: write+sync durable and
  ordered; a torn write may leave any old/new byte mixture in the slot.

## Extracted from (verified in-tree code)

| Behaviour | Source |
|---|---|
| Magic header, IEEE CRC32 over header+record, frame write+fsync, torn tail tolerated, CRC mismatch never applied | `infra/storage/edge_infra_storage/point_store_persist.c` |
| Persist epoch: foreign-generation frames are stale, not applied | same file (`persist_epoch`) |
| Monotonic seq, drops counted never silent | `components/event` `edge_event_ring` |
| Caller-allocated, consumer port, no file IO in component | both of the above |

New here is only the ring geometry: wrap overwrites the oldest slot, so a
power loss tears at most one slot; recovery keeps every CRC-valid frame in
the newest frame's window and reports empty/corrupted/stale/gap counts.

## Gaps (labelled, not stubbed)

- No file/partition adapter yet: binding the port to a real file with
  `pwrite`+`fsync` (or a raw MTD/UBI volume) is composition-root work.
- No product consumes it yet (not in any `product.yaml` closure), so it
  adds zero bytes to iems/DCU images until a product opts in.
- Payload is capped at 64 bytes per record; larger freeze payloads need a
  chunking layer above, not a bigger frame here.
- Single writer assumed (same as point_store WAL append).

## Fault-injection evidence

`tests/test_wal_ring_store.c`: torn write at every byte offset of a frame,
bit flips in header/payload/CRC, corrupt middle slot, wrap-around,
epoch bump (logical format), erased media (0x00/0xFF), port read/write/sync
failures, append-before-recover refusal.
