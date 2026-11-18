# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# _wide MoE host units (Qwen3.8-Flash-Next: 512 experts, 10 picks + shared,
# hidden 2560, intermediate 640). Host only; no device node is opened. Both rows
# convert .om through the pinned AArch64 omc and bridge; without OMEGA_OMC and
# OMEGA_BRIDGE tests/moe/run_wide.sh prints NOT_RUN and exits 3, never PASS.
CARRIED_HOST_TESTS += test-moe-wide
CUDAPP_TARGET_ONLY_TESTS += $(if $(CUDAPP_OMC_HOST),,test-moe-wide)
.PHONY: test-moe-wide test-moe-wide-mutants
test-moe-wide:
	@$(CUDAPP_REQUIRE_OMC)
	OMEGA_OMC="$(OMEGA_OMC)" OMEGA_BRIDGE="$(OMEGA_BRIDGE)" CC="$(CC)" QUANT_ROOT="$(CURDIR)" CACHE_ROOT="$(CURDIR)" COMPOSE_ROOT="$(CURDIR)" PIPELINE_ROOT="$(CURDIR)" sh tests/moe/run_wide.sh

# Source mutants recompile every _wide unit; kept out of the carried suite like
# test-api-plan-mutants.
test-moe-wide-mutants:
	@$(CUDAPP_REQUIRE_OMC)
	OMEGA_OMC="$(OMEGA_OMC)" OMEGA_BRIDGE="$(OMEGA_BRIDGE)" CC="$(CC)" QUANT_ROOT="$(CURDIR)" CACHE_ROOT="$(CURDIR)" COMPOSE_ROOT="$(CURDIR)" PIPELINE_ROOT="$(CURDIR)" python3 tests/moe/wide_mutants.py
