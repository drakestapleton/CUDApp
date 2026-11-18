#!/bin/sh
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Host only. One routed expert of one layer of the Qwen3.8-Flash-Next FP8 checkpoint on disk, read by an independent Python float64
# reference and run through the FP8 GEMV builders on the host warp simulator (tests/flash_expert_real_test.c). No device is opened.
#   sh tests/flash_expert/run.sh [MODEL_DIR] [LAYER] [EXPERT]       NOT_RUN (exit 3) when the checkpoint shards are not there
# Run from the repository root after `make build/flash_expert_real_test` (through the device-free wrapper, see AGENTS.md).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
MODEL=${1:-${FLASH_NEXT_MODEL_DIR:-$HOME/models/qwen3.8-flash-next-fp8-7fb48d70}}
LAYER=${2:-0}
EXPERT=${3:-3}
OUT=${FLASH_EXPERT_OUT:-$(mktemp -d)}
[ -f "$MODEL/config.json" ] || { echo "NOT_RUN: no checkpoint at $MODEL"; exit 3; }
[ -x "$ROOT/build/flash_expert_real_test" ] || { echo "NOT_RUN: build build/flash_expert_real_test first"; exit 3; }
python3 "$ROOT/tests/flash_expert/reference.py" "$MODEL" "$OUT" "$LAYER" "$EXPERT" || { echo "NOT_RUN: reference extraction failed (shard missing or still downloading)"; exit 3; }
"$ROOT/build/flash_expert_real_test" "$OUT"
