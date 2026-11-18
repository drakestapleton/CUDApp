#!/bin/sh
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Host only. No GPU library or device node is opened.
# The _wide MoE units (Qwen3.8-Flash-Next: 512 experts, 10 picks + shared, hidden 2560,
# intermediate 640) against the unchanged legacy units, a C reference and moe_verify_wide.
# MOE_WIDE_OM / MOE_WIDE_VERIFY override the source locations (tests/moe/wide_mutants.py).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
# Same contract as om/units.sh: without the pinned toolchain this is NOT_RUN (exit 3), never PASS.
[ -n "${OMEGA_OMC:-}" ] && [ -n "${OMEGA_BRIDGE:-}" ] || { echo "MOE-WIDE NOT_RUN: set OMEGA_OMC and OMEGA_BRIDGE to the om/units.sh pins" >&2; exit 3; }
: "${QUANT_ROOT:?Set canonical QuantSchema checkout}"
: "${CACHE_ROOT:?Set canonical KernelCache checkout}"
: "${COMPOSE_ROOT:?Set canonical KernelCompose checkout}"
: "${PIPELINE_ROOT:?Set canonical PipelineSelect checkout}"
W=${MOE_WIDE_OM:-$ROOT/om/moe}
V=${MOE_WIDE_VERIFY:-$ROOT/tests/moe/moe_verify_wide.om}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT HUP INT TERM
OMEGA_UNITS="om/moe/moe_plan.om om/moe/moe_group.om om/moe/moe_ids32.om om/moe/moe_maps32.om om/moe/moe_segs32.om om/moe/moe_windows.om moe_plan_wide=$W/moe_plan_wide.om moe_group_wide=$W/moe_group_wide.om moe_ids32_wide=$W/moe_ids32_wide.om moe_maps32_wide=$W/moe_maps32_wide.om moe_segs32_wide=$W/moe_segs32_wide.om moe_windows_wide=$W/moe_windows_wide.om moe_verify_wide=$V" OMEGA_UNITS_DEST="$T" sh "$ROOT/om/units.sh"
${CC:-cc} -std=c11 -O2 -Wall -Wextra -Werror -I"$T" "$ROOT/tests/moe/caller_wide.c" "$T"/cudapp_om_*.c -Wl,--gc-sections -o "$T/moe-wide-test"
"$T/moe-wide-test"
cat "$QUANT_ROOT/om/quant/quant.om" "$COMPOSE_ROOT/om/components/realize.om" "$CACHE_ROOT/om/cache/digest.om" "$CACHE_ROOT/om/cache/residency.om" "$PIPELINE_ROOT/om/pipeline/select.om" "$PIPELINE_ROOT/om/pipeline/graph.om" "$W/moe_group_wide.om" "$W/moe_admit_wide.om" "$PIPELINE_ROOT/tests/pipeline/fixture.om" "$ROOT/tests/moe/admit-caller-wide.om" > "$T/admit.om"
"$OMEGA_OMC" < "$T/admit.om" > "$T/admit"; chmod +x "$T/admit"
"$T/admit"
echo "MOE-WIDE-ADMIT HOST PASS: actual selector/cache at 9 and 11 contributions, pin/acquire/retire/unpin, cross-profile/short-table/stride/stale/wrong-family refusals"
sha256sum "$OMEGA_OMC" "$W"/moe_*_wide.om "$V" "$ROOT/tests/moe/caller_wide.c" "$ROOT/tests/moe/admit-caller-wide.om" "$T/moe-wide-test" "$T/admit"
sha256sum "$T"/cudapp_om_moe_*_wide.c
