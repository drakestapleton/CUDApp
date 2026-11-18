/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/*
 * Ragged-K FP8 GEMV, API selection (host only, no device opened): which calls of the Qwen3.8-Flash-Next expert shapes run the ragged kernel.
 *   gate_proj / up_proj  n = 640,  k = 2560  (a multiple of 512: the plain kernel)
 *   down_proj            n = 2560, k = 640   (not a multiple of 256: the ragged kernel in the device-table and record forms)
 * Also the seeded Omega host-policy unit op 25 against its frozen C oracle (CUDAPP_API_HOSTREST_DIFF aborts on any difference) and
 * against a truth table written here from the rule, not from the unit.
 */
#define CUDAPP_API_HOSTREST_DIFF 1
#include "omega_gpu_api_hostrest.h"
#include "omega_gpu_fp8_api.h"
#include "omega_blackwell_codegen_moe.h"
#include <stdio.h>
#include <string.h>

static int g_checks, g_failed;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* the rule, from the ragged contract in omega_blackwell_codegen_moe.h */
static int expected(uint64_t k, uint64_t lb, uint64_t ok, uint64_t variant, uint64_t depth) {
    return ok && variant == 1 && depth == 0 && lb != 0 && k % (32 * lb) != 0 && k % 128 == 0;
}

int main(void) {
    /* 1. Flash-Next shapes */
    OmegaFp8GemvSpec gu, gu_n, dn, dn1;
    omega_gpu_fp8_spec_for(2560, 1280, 10, &gu);   /* gate and up as one 1280-row projection, 10 routed experts */
    omega_gpu_fp8_spec_for(2560, 640, 10, &gu_n);  /* one of them */
    omega_gpu_fp8_spec_for(640, 2560, 10, &dn);
    omega_gpu_fp8_spec_for(640, 2560, 1, &dn1);
    CHECK(gu.lane_bytes == 16 && omega_fp8_gemv_steps(&gu) == 5 && !omega_gpu_fp8_ragged_for(&gu, 1) && !omega_gpu_fp8_ragged_for(&gu, 0),
          "gate/up k=2560: plain kernel (lb %u, steps %u), ragged not used in either form", gu.lane_bytes, omega_fp8_gemv_steps(&gu));
    CHECK(gu_n.lane_bytes == 16 && omega_fp8_gemv_steps(&gu_n) == 5 && !omega_gpu_fp8_ragged_for(&gu_n, 1), "gate/up n=640: plain kernel");
    CHECK(dn.lane_bytes == 8 && omega_fp8_gemv_steps(&dn) == 0 && omega_fp8_gemv_ragged_steps(&dn) == 3,
          "down k=640: no plain kernel (plain steps %u), ragged steps %u", omega_fp8_gemv_steps(&dn), omega_fp8_gemv_ragged_steps(&dn));
    CHECK(omega_gpu_fp8_ragged_for(&dn, 1) == 1, "down k=640: the device-table and record forms run the ragged kernel");
    CHECK(omega_gpu_fp8_ragged_for(&dn, 0) == 0, "down k=640: the host-staged form keeps the general fallback (its results do not change)");
    uint32_t declared = 0;
    CHECK(omega_gpu_fp8_kernel_fits(&dn, &declared) == OMEGA_GPU_FP8_OK, "down k=640 ragged kernel fits the register file at %u warps (declared %u)", dn.warps, declared);
    CHECK(dn.depth == 0 && dn1.depth == 0 && omega_gpu_fp8_ragged_for(&dn1, 1) == 1, "a ragged single projection never selects the deep kernel (depth %u)", dn1.depth);
    CHECK(dn.warps == 32 && dn.rows == 1, "down k=640 grouped launch: %u warps, %u rows per warp", dn.warps, dn.rows);
    /* the knob */
    omega_gpu_fp8_set_ragged(1);
    CHECK(omega_gpu_fp8_ragged_for(&dn, 0) == 1 && omega_gpu_fp8_ragged_for(&dn, 1) == 1, "set_ragged(1): every form runs the ragged kernel");
    omega_gpu_fp8_set_ragged(0);
    CHECK(omega_gpu_fp8_ragged_for(&dn, 0) == 0 && omega_gpu_fp8_ragged_for(&dn, 1) == 0, "set_ragged(0): no form runs it (the device and record forms refuse)");
    omega_gpu_fp8_set_ragged(-1);
    CHECK(omega_gpu_fp8_ragged_for(&dn, 1) == 1 && omega_gpu_fp8_ragged_for(&dn, 0) == 0, "set_ragged(-1): automatic again");
    OmegaFp8GemvSpec dd = dn1; dd.depth = 2;
    CHECK(!omega_gpu_fp8_ragged_for(&dd, 1), "a spec with a deep kernel is never ragged");

    /* 2. op 25 differential and truth table */
    static const uint64_t ks[] = { 0, 1, 64, 127, 128, 129, 192, 255, 256, 257, 320, 384, 512, 640, 768, 896, 1024, 1152, 2048, 2560, 2688, 4096, 17408, 32768, UINT32_MAX };
    static const uint64_t lbs[] = { 0, 4, 8, 16, 32 };
    unsigned points = 0, yes = 0;
    for (unsigned i = 0; i < sizeof ks / sizeof ks[0]; i++)
        for (unsigned j = 0; j < sizeof lbs / sizeof lbs[0]; j++)
            for (uint64_t ok = 0; ok < 2; ok++)
                for (uint64_t variant = 1; variant <= 3; variant++)
                    for (uint64_t depth = 0; depth < 3; depth++) {
                        const uint64_t p[16] = { ks[i], lbs[j], ok, variant, depth };
                        const uint64_t got = omega_ah_call(25, p);   /* aborts if the Omega unit differs from the frozen C oracle */
                        const int want = expected(ks[i], lbs[j], ok, variant, depth);
                        CHECK(got == (uint64_t)want, "op25(k=%llu lb=%llu ok=%llu variant=%llu depth=%llu) = %llu, rule says %d",
                              (unsigned long long)ks[i], (unsigned long long)lbs[j], (unsigned long long)ok, (unsigned long long)variant, (unsigned long long)depth, (unsigned long long)got, want);
                        points++; yes += want;
                    }
    CHECK(yes > 0 && yes < points, "the grid has both answers (%u yes of %u)", yes, points);
    printf("op 25: %u points, %u answer 1\n", points, yes);
    printf("%s: %d checks, %d failed\n", g_failed ? "FP8 RAGGED API FAIL" : "FP8 RAGGED API PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
