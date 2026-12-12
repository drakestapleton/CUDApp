# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# API shells and generated units are collected by existing Makefile wildcards.
CARRIED_HOST_TESTS += test-gpu-gated-residual test-gpu-gated-residual-mutants
.PHONY: test-gpu-gated-residual test-gpu-gated-residual-mutants
GATED_RESIDUAL_WRAP = -Wl,--wrap=omega_gpu_session_open -Wl,--wrap=omega_gpu_session_lock -Wl,--wrap=omega_gpu_session_unlock -Wl,--wrap=omega_gpu_session_free -Wl,--wrap=omega_gpu_session_alloc
$(OUT_DIR)/gpu_gated_residual_test: tests/gpu_gated_residual_test.c tests/gpu_gated_residual_ref.h tests/bw_warp_sim_k.h src/omega_gpu_gated_residual_api.h src/omega_bw_hazard.c src/omega_bw_hazard.h $(OUT_DIR)/libomega_gpu.a
	$(CC) $(CFLAGS) -ffp-contract=off -Itests $(GATED_RESIDUAL_WRAP) -o $@ $< src/omega_bw_hazard.c $(OUT_DIR)/libomega_gpu.a -lpthread -lm
test-gpu-gated-residual: $(OUT_DIR)/gpu_gated_residual_test
	./$(OUT_DIR)/gpu_gated_residual_test --sim
	./$(OUT_DIR)/gpu_gated_residual_test --shell-contract
# Converts .om through the bridge's seeded converter, which executes the pinned AArch64 omc.
CUDAPP_TARGET_ONLY_TESTS += $(if $(CUDAPP_OMC_HOST),,test-gpu-gated-residual-mutants)
test-gpu-gated-residual-mutants: $(OUT_DIR)/gpu_gated_residual_test
	@$(CUDAPP_REQUIRE_OMC)
	OMEGA_OMC="$(OMEGA_OMC)" OMEGA_BRIDGE="$(OMEGA_BRIDGE)" OUT_DIR="$(OUT_DIR)" CC="$(CC)" sh tests/gpu_gated_residual_mutants.sh

# Build only; deliberately not a CARRIED_HOST_TESTS target and never run by make.
$(OUT_DIR)/gpu_gated_residual_chip_test: tests/gpu_gated_residual_test.c tests/gpu_gated_residual_ref.h tests/bw_warp_sim_k.h src/omega_gpu_gated_residual_api.h src/omega_bw_hazard.c src/omega_bw_hazard.h $(OUT_DIR)/libomega_gpu.a
	$(CC) $(CFLAGS) -ffp-contract=off -DGR_CHIP_RUNNER -Itests $(GATED_RESIDUAL_WRAP) -o $@ $< src/omega_bw_hazard.c $(OUT_DIR)/libomega_gpu.a -lpthread -lm
