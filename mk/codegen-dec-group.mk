# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# GROUP (OMEGA_DEC_GROUP) on the host warp simulator at S = 9 (Qwen3.6-35B) and S = 11 with 512 experts (Qwen3.8-Flash-Next).
CARRIED_HOST_TESTS += test-codegen-dec-group-sim
.PHONY: test-codegen-dec-group-sim
$(OUT_DIR)/codegen_dec_group_sim_test: tests/codegen_dec_group_sim_test.c tests/bw_warp_sim_k.h src/omega_blackwell_codegen_dec.h $(OUT_DIR)/libomega_gpu.a | $(OUT_DIR)
	$(CC) $(CFLAGS) -Itests -o $@ tests/codegen_dec_group_sim_test.c $(OUT_DIR)/libomega_gpu.a -lpthread -lm
test-codegen-dec-group-sim: $(OUT_DIR)/codegen_dec_group_sim_test
	./$(OUT_DIR)/codegen_dec_group_sim_test
