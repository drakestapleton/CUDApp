#!/bin/bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# tests/run_nvrm_lifecycle_gates.sh -- M19R nvrm_free()/wait_marker_ge() lifecycle gates.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)
REPO_ROOT=$(cd "$SCRIPT_DIR/.." && pwd -P)
. "$SCRIPT_DIR/gb10_lock.sh"

cd "$REPO_ROOT"

echo "=== M19R NVRM Lifecycle Gates ==="
echo "Timestamp: $(date -u +"%Y-%m-%dT%H:%M:%SZ")"
echo "Host: $(uname -n) ($(uname -m))"

mkdir -p build
echo -e "\n[*] Building lifecycle_gates..."
gcc -O2 -Wall -Wextra -Werror \
  -DCUDAPP_MIGRATION_PENDING_C_NVRM="${CUDAPP_MIGRATION_PENDING_C_NVRM:-0}" \
  -DCUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC="${CUDAPP_MIGRATION_PENDING_C_NVRM_ALLOC:-0}" \
  -I./src -I./nvrm -I./m16 \
  -I./third_party/nvidia-open-580.173.02/src/common/sdk/nvidia/inc \
  -I./third_party/nvidia-open-580.173.02/kernel-open/common/inc \
  -I./third_party/nvidia-open-580.173.02/kernel-open/nvidia-uvm \
  -I./third_party/nvidia-open-580.173.02/src/nvidia/arch/nvalloc/unix/include \
  nvrm/nvrm.c m16/m16_native.c nvrm/lifecycle_gates.c \
  -I./src src/omega_ampere_qmd.c src/omega_gpu_mem_reserve.c src/omega_gpu_chip.c src/cudapp_om_amp_runtime.c src/cudapp_om_eng.c src/cudapp_om_chip_admit.c src/cudapp_om_chip_enum.c src/cudapp_om_nvrm_*.c src/cudapp_om_fixture_text.c -o build/lifecycle_gates

echo "    lifecycle_gates built cleanly."

echo -e "\n[*] Running lifecycle_gates under GPU lock ($GB10_LOCK)..."
gb10_lock_acquire
./build/lifecycle_gates
gb10_lock_release

echo -e "\n=== M19R NVRM Lifecycle Gates: done ==="
