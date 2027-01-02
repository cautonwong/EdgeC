# calibration (`components/calibration`)

Per-point calibration pipeline as a pure C engine shared by industry packages
and products: polynomial scaling, clamp, deadband filter, and hysteresis alarm
state machine with debounce. Caller-allocated opaque state (`edge_calib_t`
sized by `edge_calib_storage_size`), zero heap, no globals.

## Interface

`components/calibration/include/edge_calibration.h`:

- `edge_calib_validate_cfg(cfg)` — fail-closed validation (`0` ok, `-1` invalid).
- `edge_calib_storage_size()` / `edge_calib_init_in(storage, size, cfg)` — placement
  construction into caller storage; `NULL` on invalid storage or config.
- `edge_calib_calibrate(cfg, raw_x, out_y, out_clamped)` — pure Horner evaluation
  `((a*x+b)*x+c)*x+d`, `-1` on invalid cfg, non-finite raw, or NULL out.
- `edge_calib_push(st, raw_x, now_ms, out)` — one sample through calibration,
  clamp, deadband, and alarms.
- `edge_calib_reset(st)` — clear runtime state (last published, alarm, pending,
  last time), keep the config; `reset(NULL)` is a no-op.

## Semantics

- **Config validation (fail-closed):** all numeric fields finite; `deadband_abs >= 0`;
  `0 <= deadband_ratio <= 1`; `hysteresis_band >= 0`; `min_clamp < max_clamp`.
  For each enabled alarm the threshold must lie inside the clamp and its
  hysteresis release band must stay inside the clamp (`high - hysteresis >= min`,
  `low + hysteresis <= max`). With both enabled: `low < high` and
  `hysteresis_band < high - low`.
- **Calibration:** Horner polynomial; non-finite `raw_x` returns `-1` without
  touching outputs. Results above/below the clamp saturate and set `clamped`;
  exactly equal to a bound is not clamped. `+Inf` saturates high, `-Inf` low.
- **Deadband:** first sample is always published. Afterwards
  `threshold = max(deadband_abs, deadband_ratio * |last_published|)` and a
  sample publishes iff `|y - last_published| > threshold` (strictly greater;
  equality is suppressed). Only publishing updates `last_published`, so drift
  accumulates relative to the last published value. Both gains zero is
  straight-through: every sample publishes.
- **Alarms:** evaluated on every sample even when deadband suppresses publish.
  Boundary comparisons are inclusive. HIGH clears at `y <= high - hysteresis`;
  LOW clears at `y >= low + hysteresis`; crossing to the opposite alarm region
  jumps directly (`HIGH_RAISED` / `LOW_RAISED`).
- **Debounce:** a pending target must hold continuously for `debounce_ms`
  (measured from the first supporting sample); interruption or a target change
  resets the timer. `debounce_ms == 0` transitions on the same sample.
- **Time/input rejection:** `now_ms` must be non-decreasing; a sample with
  `now_ms < last_now`, non-finite `raw_x`, or NULL `st`/`out` returns `-1` and
  leaves all state (including `last_now`) and `*out` untouched. Rejected inputs
  do not advance time.
- **Threading:** one instance per measurement point; `push` on a single instance
  is not thread-safe and must be externally serialized. Distinct instances are
  fully isolated.

## Boundaries

- Shared supporting component, not a catalog seed and not a stream_ring stage.
- No heap, no writable globals; storage is caller-owned.
- Only the pure C engine is provided here.

## Non-goals (not in this change)

- YAML configuration, DAG wiring, and DataHub/SOE integration are not connected
  yet.
- Issue #166 is not closed by this engine alone; product wiring and integration
  follow separately.
