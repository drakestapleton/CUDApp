# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Ragged-K FP8 GEMV (omega_blackwell_codegen_fp8_gemv_ragged_prog, Qwen3.8-Flash-Next down_proj k = 640).
# test-codegen-moe-ragged: builder-level warp-simulator test. It links the builder sources of mk/codegen-moe.mk (CG_MOE_SRCS) first, so
# CG_MOE_SRC=<mutant.c> replaces the Omega unit (om/codegen/moe_ragged_mutants.py); the library only supplies the pack helpers.
# test-fp8-ragged-api: API selection of the Flash-Next shapes and the seeded host-policy op 25 against its frozen C oracle.
CARRIED_HOST_TESTS += test-codegen-moe-ragged test-fp8-ragged-api
.PHONY: test-codegen-moe-ragged test-fp8-ragged-api
$(OUT_DIR)/codegen_moe_ragged_test: tests/codegen_moe_ragged_test.c tests/bw_warp_sim.h $(CG_MOE_SRCS) $(OUT_DIR)/libomega_gpu.a | $(OUT_DIR)
	$(CC) $(CFLAGS) -ffp-contract=off -Itests -ffunction-sections -fdata-sections -Wl,--gc-sections -o $@ tests/codegen_moe_ragged_test.c $(CG_MOE_SRCS) $(OUT_DIR)/libomega_gpu.a -lpthread -lm
test-codegen-moe-ragged: $(OUT_DIR)/codegen_moe_ragged_test
	./$(OUT_DIR)/codegen_moe_ragged_test
RAGGED_API_OVERRIDE ?=
$(OUT_DIR)/fp8_ragged_api_test: tests/fp8_ragged_api_test.c src/omega_gpu_api_hostrest.h src/omega_gpu_fp8_api.h $(RAGGED_API_OVERRIDE) $(OUT_DIR)/libomega_gpu.a | $(OUT_DIR)
	$(CC) $(CFLAGS) -o $@ tests/fp8_ragged_api_test.c $(RAGGED_API_OVERRIDE) $(OUT_DIR)/libomega_gpu.a -lpthread -lm
test-fp8-ragged-api: $(OUT_DIR)/fp8_ragged_api_test
	./$(OUT_DIR)/fp8_ragged_api_test
# Source mutants (not in make test, like test-api-plan-mutants): each must be killed by the test's own failure.
.PHONY: test-codegen-moe-ragged-mutants
test-codegen-moe-ragged-mutants: $(OUT_DIR)/libomega_gpu.a
	bwrap --dev-bind / / --dev /dev --proc /proc -- taskset -c 10-14 nice -n 10 python3 om/codegen/moe_ragged_mutants.py
# One real expert of the Flash-Next checkpoint (needs the checkpoint on disk and python3; NOT_RUN without them, so not in make test).
.PHONY: test-flash-expert-real
$(OUT_DIR)/flash_expert_real_test: tests/flash_expert_real_test.c tests/fp8_sim_gemv.h tests/bw_warp_sim.h $(OUT_DIR)/libomega_gpu.a | $(OUT_DIR)
	$(CC) $(CFLAGS) -ffp-contract=off -Itests -o $@ tests/flash_expert_real_test.c $(OUT_DIR)/libomega_gpu.a -lpthread -lm
test-flash-expert-real: $(OUT_DIR)/flash_expert_real_test
	sh tests/flash_expert/run.sh
