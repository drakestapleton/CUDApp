# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# ERC1, the lossless row-addressable coder for E4M3 expert weights (om/coder/erc.om, om/coder/FORMAT.md).
# Host only, no GPU. These targets run the pinned omc (OMEGA_OMC, checked against PIN by the scripts) and
# are not part of `make test`: test-expert-coder-real reads the Qwen3.8-Flash-Next checkpoint.
#   make test-expert-coder        generated matrices: round trips, every negative control, row independence
#   make test-expert-coder-mutants  each check deliberately broken once; the suite must fail each time
#   make test-expert-coder-real   real routed-expert matrices; EXPERT_CODER_CKPT, EXPERT_CODER_OUT choose paths
EXPERT_CODER_CKPT ?= $(HOME)/models/qwen3.8-flash-next-fp8-7fb48d70
EXPERT_CODER_OUT ?= $(OUT_DIR)/expert-coder-real
.PHONY: test-expert-coder test-expert-coder-mutants test-expert-coder-real
test-expert-coder:
	@$(CUDAPP_REQUIRE_OMC)
	bash tests/coder/synthetic.sh "$(OMEGA_OMC)" "$(OUT_DIR)/expert-coder"
test-expert-coder-mutants:
	@$(CUDAPP_REQUIRE_OMC)
	bash tests/coder/mutants.sh "$(OMEGA_OMC)" "$(OUT_DIR)/expert-coder-mutants"
test-expert-coder-real:
	@$(CUDAPP_REQUIRE_OMC)
	bash tests/coder/real.sh "$(OMEGA_OMC)" "$(EXPERT_CODER_OUT)" "$(EXPERT_CODER_CKPT)"
