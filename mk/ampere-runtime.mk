# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# HOST_ONLY simulated RM/UVM and session paths; no /dev/nvidia opens.
AMPERE_RUNTIME_SRCS = src/omega_ampere_qmd.c src/omega_gpu_chip.c $(NVRM_RESERVE_SRCS) $(CUDAPP_BINDING_SRCS)
AMPERE_SESSION_SIM_SRCS = src/omega_gpu_session.c src/omega_gpu_platform.c src/omega_gpu_fmt.c src/omega_blackwell_qmd.c
AMPERE_RESERVE_MUTANT_DIR = build/ampere-reserve-mutant

build/test_ampere_runtime: tests/test_ampere_runtime.c nvrm/nvrm.c nvrm/nvrm.h nvrm/native_client.h src/omega_ampere_qmd.h $(AMPERE_RUNTIME_SRCS)
	@mkdir -p build
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -DCUDAPP_NVRM_TEST_TRANSPORT=1 -pthread -Isrc $(GPU_ENGINE_PHYS_INC) -o $@ tests/test_ampere_runtime.c $(AMPERE_RUNTIME_SRCS)

.PHONY: test-ampere-runtime-reserve-mutant
test-ampere-runtime-reserve-mutant: tests/test_ampere_runtime.c nvrm/nvrm.c $(AMPERE_RUNTIME_SRCS)
	@mkdir -p $(AMPERE_RESERVE_MUTANT_DIR)
	@sed 's/if (!local && omega_gpu_mem_reserve_check(size, reserve_diag, sizeof reserve_diag) != 0)/if (0)/' \
		nvrm/nvrm.c > $(AMPERE_RESERVE_MUTANT_DIR)/nvrm.c
	@if cmp -s nvrm/nvrm.c $(AMPERE_RESERVE_MUTANT_DIR)/nvrm.c; then echo "reserve mutant: pattern not found"; exit 1; fi
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -DCUDAPP_NVRM_TEST_TRANSPORT=1 -pthread -Isrc \
		$(GPU_ENGINE_PHYS_INC) "-DNVRM_C=\"$(abspath $(AMPERE_RESERVE_MUTANT_DIR)/nvrm.c)\"" \
		-o $(AMPERE_RESERVE_MUTANT_DIR)/test tests/test_ampere_runtime.c $(AMPERE_RUNTIME_SRCS)
	@if $(AMPERE_RESERVE_MUTANT_DIR)/test >$(AMPERE_RESERVE_MUTANT_DIR)/test.log 2>&1; then \
		echo "reserve mutant survived"; exit 1; else echo "reserve mutant caught"; fi

build/test_ampere_session: tests/test_ampere_session.c $(AMPERE_SESSION_SIM_SRCS) src/omega_gpu_session.h src/omega_ampere_qmd.h $(AMPERE_RUNTIME_SRCS)
	@mkdir -p build
	$(CC) -std=gnu11 -O2 -Wall -Wextra -Werror -pthread -Isrc -o $@ tests/test_ampere_session.c $(AMPERE_SESSION_SIM_SRCS) $(AMPERE_RUNTIME_SRCS)

.PHONY: test-ampere-runtime
test-ampere-runtime: build/test_ampere_runtime build/test_ampere_session build/test_omega_gpu_platform_linux \
		test-ampere-runtime-reserve-mutant
	./build/test_ampere_runtime
	./build/test_ampere_session
	./build/test_omega_gpu_platform_linux
