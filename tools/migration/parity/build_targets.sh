#!/bin/sh
# Build the trace v2 x86_64 targets (W2-03).
#
# iems-v3-soc: the vendored iems_v3 strategy_sockeep.c + base/function.c
#              translation units (sha256 in iems_v3_target/README.md), compiled
#              natively. The full v3 product cannot be built on x86_64 (LVT SDK
#              missing); this target exercises the real v3 SOC-keep code.
# iems-soc-keep: EdgeC domain/iems_ess iems_soc_keep.c with the v3 threshold
#              resolver, isolating the state machine from the product's
#              policy-derived thresholds.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../../.." && pwd)
out="$here/targets_bin"
mkdir -p "$out"

cc -std=gnu11 -O2 -ffunction-sections -fdata-sections \
    -I"$here/iems_v3_target/v3compat" \
    -o "$out/iems_v3_sockeep_harness" \
    "$here/iems_v3_target/iems_v3_sockeep_harness.c" \
    "$here/iems_v3_target/strategy_sockeep_v3.c" \
    "$here/iems_v3_target/function_v3.c" \
    -Wl,--gc-sections -lm

cc -std=gnu11 -O2 \
    -I"$root/domain/iems_ess/include" \
    -o "$out/iems_soc_keep_target" \
    "$here/edgec_target/iems_soc_keep_target.c" \
    "$root/domain/iems_ess/src/iems_soc_keep.c" \
    "$root/domain/iems_ess/src/iems_soc_policy.c" \
    -lm

echo "built $out/iems_v3_sockeep_harness $out/iems_soc_keep_target"
