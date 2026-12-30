# ota-state-machine (`components/ota_state_machine`)

A/B image upgrade decision logic: stage into the inactive slot, digest
verification gate, trial-boot counting, watchdog confirm window, rollback
judgement with bad-version quarantine. Pure logic, no IO, caller-allocated,
zero heap. The caller writes slots, computes the digest, persists the
128-byte CRC-sealed state blob (two copies, `edge_ota_pick_newer`), and
boots the slot the machine names — persisting *before* booting a trial so
the attempt is counted even if power dies.

- **Provides:** `ota_state_machine` — transitions, boot decisions,
  serialize/deserialize, SHA-256 hex validation + constant-time compare.
- **Requires:** `ota_state_store` from the composition root: durable
  two-copy blob storage, a slot writer, a digest producer (infra
  `edge_digest` already exists), a monotonic clock, and a bootloader/agent
  that honours `persist_first` decisions.

## Extracted from (verified in-tree code)

| Behaviour | Source |
|---|---|
| Stage/commit/abort/restore, previous version retained for rollback | `infra/platform` `edge_app_package_store` (`.prev`/`.noprev`) |
| Verify before commit, keep old version on failure | `components/paramset` activation |
| SHA-256 hex descriptor discipline | `edge_mgmt` `app_manifest_sha256_hex_valid`, infra `edge_digest` |
| Generation + CRC-sealed persisted state, corrupt copy rejected | `infra/storage` `point_store_persist` epoch/CRC32 |
| Clock rollback fails safe, never extends a window | `targets/iems` `iems_pf_gate` |

## Gaps (labelled, not stubbed)

- No bootloader integration and no slot writer: nothing boots a trial slot
  yet. This CBB is the decision core those will call.
- Digest only, no signature verification: signing keys/trust root are a
  product decision, deliberately not pre-built here.
- No download transport, no product consumes it yet (not in any
  `product.yaml` closure), so iems/DCU images are unaffected until opt-in.
- Both state copies corrupt → `ERR_CORRUPT`; the recovery path from there
  is a product decision, not guessed by this component.

## Failure-path evidence

`tests/test_ota_state_machine.c`: every state×event rejection leaves state
unchanged; digest mismatch, downgrade, quarantine re-stage, stage onto
active slot, oversize/zero image; boot-attempt exhaustion, watchdog
expiry, clock rollback, health failure, abort in each state; blob
corruption in every region, torn-copy fallback, generation tie ambiguity.
