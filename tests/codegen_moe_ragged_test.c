/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/*
 * Ragged-K FP8 GEMV (omega_blackwell_codegen_fp8_gemv_ragged_prog): k a multiple of 128 but not of 32 * lane_bytes, for example Qwen3.8-Flash-Next's
 * expert down_proj, k = 640 (n = 2560). The K loop runs floor(k / (32 * lane_bytes)) + 1 steps; in the last one a BSSY region is
 * entered only by the first (k mod 32 * lane_bytes) / lane_bytes lanes, which alone load, decode and accumulate.
 *
 * This test runs the generated program on the host warp simulator (functional, NOT scoreboard timing, NOT the chip) and
 * compares y with omega_fp8_gemv_oracle (double precision, independent of the kernel arithmetic). Host only.
 *
 * Every refusal row has a passing twin built in the same run. Every mutant must be caught by the oracle comparison.
 */
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bw_warp_sim.h"
#include "omega_blackwell_codegen_moe.h"
#include "omega_blackwell_codegen_moe2.h"
#include "omega_gpu_fp8_api.h"
#include "omega_sm121_disasm.h"

static int g_checks, g_failed;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_failed++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

#include "fp8_sim_gemv.h"

/* one parity point: 0 = parity holds, 1 = rejected or wrong (caught) */
static int point(const OmegaFp8GemvSpec *sp, uint32_t experts, uint32_t n, uint32_t groups, uint32_t x_rows, uint32_t seed, int slack, double *worst_out, size_t *bad_out, char *msg, size_t ml) {
    Weights W; weights_make(&W, experts, n, sp->k, seed);
    uint32_t ids[4], st = seed ^ 0x5bd1e995u;
    for (uint32_t g = 0; g < groups; g++) ids[g] = lcg(&st) % experts;
    float *x = malloc((size_t)x_rows * sp->k * 4), *y = malloc((size_t)groups * n * 4);
    for (size_t j = 0; j < (size_t)x_rows * sp->k; j++) x[j] = frand(&st, -1.0f, 1.0f);
    msg[0] = 0;
    const int rc = sim_gemv(sp, &W, groups, ids, x, x_rows, y, 3, slack, msg, ml);
    size_t bad = 0; const double worst = rc == 0 ? parity(&W, groups, ids, x, x_rows, y, &bad) : 1.0;
    if (worst_out) *worst_out = worst;
    if (bad_out) *bad_out = bad;
    free(x); free(y); weights_free(&W);
    return rc != 0 || bad != 0;
}

static int same_program(const BlackwellIRProgram *a, const BlackwellIRProgram *b) {
    return a->count == b->count && !memcmp(a->insns, b->insns, a->count * sizeof a->insns[0]) && !memcmp(&a->regalloc, &b->regalloc, sizeof a->regalloc);
}

/* Independent stall-distance walk (the same rule as tests/gpu_fp8_api_test.c fp8_stall_violations, restated here): every fixed-latency write must be
 * OMEGA_FP8_FIXED_LAT cycles behind each user and each control instruction or branch target. Not scoreboard timing, but the rule the repo keeps. */
static int chk_fixed(BlackwellIROpcode op) {
    return op == BW_IR_IMAD || op == BW_IR_IMAD_WIDE || op == BW_IR_SHF_R || op == BW_IR_LOP3_AND || op == BW_IR_LOP3_XOR ||
           op == BW_IR_MOV_IMM || op == BW_IR_MOV_RZ || op == BW_IR_FFMA || op == BW_IR_FADD;
}
static int chk_overlap(const BlackwellIRProgram *p, int a, int b) {
    if (a < 0 || b < 0) return 0;
    const int pa = p->regalloc.vreg_to_phys[a], pb = p->regalloc.vreg_to_phys[b];
    if (pa < 0 || pb < 0) return 0;
    const int na = (int)(p->regalloc.intervals[a].bundle_size ? p->regalloc.intervals[a].bundle_size : 1u);
    const int nb = (int)(p->regalloc.intervals[b].bundle_size ? p->regalloc.intervals[b].bundle_size : 1u);
    return pa < pb + nb && pb < pa + na;
}
static long stall_violations(const BlackwellIRProgram *p) {
    static uint8_t tgt[BW_MAX_IR_INSNS + 1];
    memset(tgt, 0, sizeof tgt);
    long bad = 0;
    for (size_t i = 0; i < p->count; i++) {
        const BlackwellIRInsn *in = &p->insns[i];
        if (in->op == BW_IR_BRA || in->op == BW_IR_BSSY) { long t = (long)i + (long)(int32_t)in->imm; if (t >= 0 && t <= (long)p->count) tgt[t] = 1; }
    }
    for (size_t i = 0; i < p->count; i++) {
        const BlackwellIRInsn *in = &p->insns[i];
        if (!chk_fixed(in->op) || in->dst_vreg < 0) continue;
        uint32_t dist = 0;
        for (size_t j = i + 1; j < p->count; j++) {
            dist += (p->insns[j - 1].control >> 9) & 0xfu;
            if (dist >= OMEGA_FP8_FIXED_LAT) break;
            const BlackwellIRInsn *u = &p->insns[j];
            const BlackwellIROpcode o = u->op;
            if (o == BW_IR_BRA || o == BW_IR_EXIT || o == BW_IR_BSSY || o == BW_IR_BSYNC || o == BW_IR_BAR_SYNC || tgt[j]) { bad++; break; }
            if (chk_overlap(p, in->dst_vreg, u->dst_vreg) || chk_overlap(p, in->dst_vreg, u->src1_vreg) ||
                chk_overlap(p, in->dst_vreg, u->src2_vreg) || chk_overlap(p, in->dst_vreg, u->src3_vreg)) { bad++; break; }
        }
    }
    return bad;
}
/* Encode the ragged program and list it with the repository's own sm121 disassembler (an independent decoder of the encoder's words):
 * every line must decode, and the BSSY / BSYNC / BRA counts must match the structure the builder claims. Returns -1 on a failure. */
static int listing_counts(const OmegaFp8GemvSpec *spec, unsigned *lines, unsigned *undecodable, unsigned *bssy, unsigned *bsync) {
    static BlackwellIRProgram prog;
    if (omega_blackwell_codegen_fp8_gemv_ragged_prog(spec, &prog) != 0) return -1;
    const size_t need = omega_bw_program_code_bytes(&prog);
    uint8_t *buf = malloc(need);
    OmegaBlackwellKernel k; memset(&k, 0, sizeof k);
    if (!buf || omega_blackwell_kernel_encode_into(&prog, buf, need, &k) != 0) { free(buf); return -1; }
    FILE *f = tmpfile();
    if (!f || omega_sm121_listing(k.code, k.code_size, f) != 0) { if (f) fclose(f); free(buf); return -1; }
    fflush(f); fseek(f, 0, SEEK_SET);
    char line[512]; *lines = *undecodable = *bssy = *bsync = 0;
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, "/*") || !strstr(line, "*/")) continue;
        (*lines)++;
        if (strstr(line, "?") || strstr(line, "error")) (*undecodable)++;
        if (strstr(line, "BSSY")) (*bssy)++;
        if (strstr(line, "BSYNC")) (*bsync)++;
    }
    fclose(f); free(buf);
    return 0;
}

int main(void) {
    char msg[240];
    /* 1. parity on the simulator: every ragged shape, row count, warp count, group layout and kernel option */
    static const struct { uint32_t k, lb; } shapes[] = {
        { 128, 8 }, { 128, 16 }, { 384, 8 }, { 384, 16 }, { 640, 8 }, { 640, 16 }, { 896, 8 }, { 1152, 16 }, { 2688, 16 }, { 1664, 8 },
    };
    unsigned points = 0; double worst_all = 0.0;
    for (size_t a = 0; a < sizeof shapes / sizeof shapes[0]; a++)
        for (uint32_t rows = 1; rows <= 8; rows *= 2)
            for (uint32_t warps = 1; warps <= 8; warps += (warps == 1 ? 2 : 5))
                for (unsigned opt = 0; opt < 8; opt++) {
                    OmegaFp8GemvSpec sp = { .k = shapes[a].k, .lane_bytes = shapes[a].lb, .rows = rows, .warps = warps,
                                            .sched = opt & 1, .coal = (opt >> 1) & 1, .wfirst = (opt >> 2) & 1 };
                    if (sp.coal && warps * rows > 32) continue;
                    /* thin the grid: the full product is run for k = 640 lb 8, every other shape runs rows 1 and 8 */
                    if (!(shapes[a].k == 640 && shapes[a].lb == 8) && rows != 1 && rows != 8) continue;
                    double w = 0; size_t bad = 0;
                    const int groups = (opt & 2) ? 3 : 1, x_rows = (opt & 4) ? groups : 1;
                    const int caught = point(&sp, 4, 256, (uint32_t)groups, (uint32_t)x_rows, 100u + (uint32_t)points, points & 1, &w, &bad, msg, sizeof msg);
                    CHECK(!caught, "ragged k=%u lb=%u rows=%u warps=%u sched=%u coal=%u wfirst=%u groups=%d: bad=%zu worst_rel=%.3e %s",
                          sp.k, sp.lane_bytes, rows, warps, sp.sched, sp.coal, sp.wfirst, groups, bad, w, msg);
                    if (w > worst_all) worst_all = w;
                    points++;
                }
    printf("ragged parity: %u simulator points, worst relative error %.3e\n", points, worst_all);

    /* 2. negative controls: each mutant must fail for its own reason on the point where the passing twin (mutant 0) passes.
     *    1, 2, 3 and 7 give wrong values (scale dropped, scale pointer stuck, group table swapped, tail step never run);
     *    6 = tail not masked: lanes past the tail columns also load. With the buffers ending at the tensor it faults (MEM),
     *    with junk declared behind the tensor (slack) it computes wrong values. The correct kernel passes both ways, so it
     *    reads nothing past its row, its scale blocks or x'. */
    {
        OmegaFp8GemvSpec twin = { .k = 640, .lane_bytes = 8, .rows = 1, .warps = 3 };
        double w = 0; size_t bad = 0;
        CHECK(!point(&twin, 4, 256, 2, 2, 777, 0, &w, &bad, msg, sizeof msg), "mutant twin (mutant 0, strict buffers) passes: bad=%zu worst=%.3e %s", bad, w, msg);
        CHECK(!point(&twin, 4, 256, 2, 2, 777, 1, &w, &bad, msg, sizeof msg), "mutant twin (mutant 0, junk behind the tensor) passes: bad=%zu worst=%.3e %s", bad, w, msg);
        static const int wrong[] = { 1, 2, 3, 7 };
        for (size_t m = 0; m < sizeof wrong / sizeof wrong[0]; m++) {
            OmegaFp8GemvSpec ms = twin; ms.mutant = wrong[m];
            const int caught = point(&ms, 4, 256, 2, 2, 777, 0, &w, &bad, msg, sizeof msg);
            CHECK(caught && bad > 0 && msg[0] == 0, "ragged mutant %d must give wrong values (caught %d, bad=%zu, sim: '%s')", wrong[m], caught, bad, msg);
            printf("ragged mutant %d: wrong values (bad=%zu worst_rel=%.3e)\n", wrong[m], bad, w);
        }
        OmegaFp8GemvSpec m6 = twin; m6.mutant = 6;
        int c6 = point(&m6, 4, 256, 2, 2, 777, 0, &w, &bad, msg, sizeof msg);
        CHECK(c6 && strstr(msg, "MEM"), "ragged mutant 6 (strict buffers) must fault outside the declared buffers (caught %d, sim: '%s')", c6, msg);
        printf("ragged mutant 6 strict: %s\n", msg);
        c6 = point(&m6, 4, 256, 2, 2, 777, 1, &w, &bad, msg, sizeof msg);
        CHECK(c6 && bad > 0 && msg[0] == 0, "ragged mutant 6 (junk behind the tensor) must give wrong values (caught %d, bad=%zu, sim: '%s')", c6, bad, msg);
        printf("ragged mutant 6 slack: wrong values (bad=%zu worst_rel=%.3e)\n", bad, w);
        /* the same on a lb 16 shape (a different tail width: 8 lanes) */
        OmegaFp8GemvSpec t16 = { .k = 640, .lane_bytes = 16, .rows = 2, .warps = 2 };
        CHECK(!point(&t16, 4, 256, 2, 1, 778, 0, &w, &bad, msg, sizeof msg) && !point(&t16, 4, 256, 2, 1, 778, 1, &w, &bad, msg, sizeof msg), "lb16 twin passes strict and with junk");
        static const int all[] = { 1, 2, 3, 6, 7 };
        for (size_t m = 0; m < sizeof all / sizeof all[0]; m++) {
            OmegaFp8GemvSpec ms = t16; ms.mutant = all[m];
            CHECK(point(&ms, 4, 256, 2, 1, 778, all[m] == 6, &w, &bad, msg, sizeof msg), "lb16 ragged mutant %d NOT caught", all[m]);
        }
    }

    /* 3. the tail contributes exactly: weights non-zero only in the tail columns (512..639), x = 1, all scales 1 */
    {
        const uint32_t n = 128, k = 640;
        Weights W; W.experts = 1; W.n = n; W.k = k;
        W.w = aligned_alloc(64, n * k); memset(W.w, 0, (size_t)n * k); W.s = malloc((n / 128) * (k / 128) * 2);
        for (uint32_t b = 0; b < (n / 128) * (k / 128); b++) W.s[b] = bf16_of(1.0f);
        for (uint32_t r = 0; r < n; r++) for (uint32_t c = 512; c < 640; c++) W.w[(size_t)r * k + c] = 0x38; /* e4m3 1.0 */
        float x[640]; for (int i = 0; i < 640; i++) x[i] = 1.0f;
        uint32_t id = 0; float y[128];
        OmegaFp8GemvSpec sp = { .k = k, .lane_bytes = 8, .rows = 1, .warps = 2 };
        const int rc = sim_gemv(&sp, &W, 1, &id, x, 1, y, 3, 0, msg, sizeof msg);
        unsigned exact = 0; if (rc == 0) for (uint32_t r = 0; r < n; r++) exact += y[r] == 128.0f;
        CHECK(rc == 0 && exact == n, "tail-only weights: %u/%u rows equal 128 (%s)", exact, n, msg);
        /* weights non-zero only in the full steps: the tail must add nothing (a stale or unmasked tail would) */
        for (uint32_t r = 0; r < n; r++) for (uint32_t c = 0; c < 640; c++) W.w[(size_t)r * k + c] = c < 512 ? 0x38 : 0;
        const int rc2 = sim_gemv(&sp, &W, 1, &id, x, 1, y, 3, 0, msg, sizeof msg);
        exact = 0; if (rc2 == 0) for (uint32_t r = 0; r < n; r++) exact += y[r] == 512.0f;
        CHECK(rc2 == 0 && exact == n, "full-step-only weights: %u/%u rows equal 512 (%s)", exact, n, msg);
        free(W.w); free(W.s);
    }

    /* 4. refusals, each beside a passing twin built in this run; the plain entry points keep refusing a ragged k; a ragged-capable
     *    call on an exact multiple builds the same program as the plain one */
    {
        static BlackwellIRProgram p, q;
        const OmegaFp8GemvSpec ok = { .k = 640, .lane_bytes = 8, .rows = 1, .warps = 8 };
#define RAGGED_REFUSED(spec_, why_) CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&(spec_), &q) != 0, why_)
        CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&ok, &p) == 0, "twin: ragged k=640 lb8 builds");
        CHECK(omega_blackwell_codegen_fp8_gemv_prog(&ok, &q) != 0, "the plain entry point still refuses k=640 lb8 (the existing contract)");
        CHECK(omega_fp8_gemv_steps(&ok) == 0 && omega_fp8_gemv_shared_bytes(&ok) == 0 && omega_fp8_gemv_prog_stats(&ok, NULL, NULL) != 0, "plain steps, shared bytes and stats refuse k=640 lb8");
        OmegaFp8GemvSpec b = ok; b.depth = 2;
        RAGGED_REFUSED(b, "ragged with a deep kernel is refused");
        b = ok; b.k = 640 + 64;
        RAGGED_REFUSED(b, "ragged k not a multiple of 128 is refused");
        b = ok; b.k = 128;
        CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&b, &q) == 0 && omega_fp8_gemv_ragged_steps(&b) == 1, "ragged k = 128 lb8 (no full step, one masked step) builds");
        b.lane_bytes = 16; b.k = 384;
        CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&b, &q) == 0 && omega_fp8_gemv_ragged_steps(&b) == 1, "ragged k = 384 lb16 (one masked step of 24 lanes) builds");
        b = ok; b.lane_bytes = 4;
        RAGGED_REFUSED(b, "ragged lane_bytes 4 is refused");
        b = ok; b.mutant = 8;
        RAGGED_REFUSED(b, "mutant 8 is refused on a ragged k");
        b = ok; b.mutant = 6;
        CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&b, &q) == 0, "twin: mutant 6 builds on a ragged k");
        b = (OmegaFp8GemvSpec){ .k = 2048, .lane_bytes = 16, .rows = 1, .warps = 8, .mutant = 6 };
        RAGGED_REFUSED(b, "mutant 6 on an exact multiple is refused (the existing selector range 0..5)");
        b.mutant = 5;
        RAGGED_REFUSED(b, "mutant 5 without coal is refused on an exact multiple (the existing rule)");
        b = (OmegaFp8GemvSpec){ .k = 2048, .lane_bytes = 16, .rows = 1, .warps = 8 };
        CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&b, &q) == 0, "twin: the exact multiple builds");
        CHECK(omega_blackwell_codegen_fp8_gemv2_prog(&ok, &q) != 0, "variant 2 refuses a ragged k");
        OmegaFp8GemvSpec v2 = { .k = 512, .lane_bytes = 8, .rows = 1, .warps = 3, .depth = 2 };
        CHECK(omega_blackwell_codegen_fp8_gemv2_prog(&v2, &q) == 0, "twin: variant 2 builds a normal spec");
        /* steps and shared bytes of a ragged spec */
        CHECK(omega_fp8_gemv_ragged_steps(&ok) == 3, "k=640 lb8 runs 3 steps (2 full + tail), got %u", omega_fp8_gemv_ragged_steps(&ok));
        OmegaFp8GemvSpec l16 = ok; l16.lane_bytes = 16;
        CHECK(omega_fp8_gemv_ragged_steps(&l16) == 2, "k=640 lb16 runs 2 steps (1 full + tail), got %u", omega_fp8_gemv_ragged_steps(&l16));
        CHECK(omega_fp8_gemv_ragged_shared_bytes(&ok) == 0, "ragged step kernel declares no shared memory");
        OmegaFp8GemvSpec cl = ok; cl.coal = 1; cl.warps = 4;
        CHECK(omega_fp8_gemv_ragged_shared_bytes(&cl) == 2u * 4u * 1u * 4u, "ragged coal kernel declares its two slot sets, got %u", omega_fp8_gemv_ragged_shared_bytes(&cl));
        /* the ragged-capable entry points and the plain ones agree on every exact multiple (same program, steps, shared bytes) */
        unsigned agree = 0;
        for (unsigned lb = 8; lb <= 16; lb *= 2)
            for (unsigned sched = 0; sched < 2; sched++)
                for (unsigned coal = 0; coal < 2; coal++)
                    for (unsigned k = 256; k <= 2048; k += 256) {
                        if (k % (32 * lb)) continue;
                        OmegaFp8GemvSpec e = { .k = k, .lane_bytes = lb, .rows = 1, .warps = 4, .sched = sched, .coal = coal };
                        static BlackwellIRProgram pa, pb;
                        const int ra = omega_blackwell_codegen_fp8_gemv_prog(&e, &pa), rb = omega_blackwell_codegen_fp8_gemv_ragged_prog(&e, &pb);
                        CHECK(ra == 0 && rb == 0 && same_program(&pa, &pb) && omega_fp8_gemv_steps(&e) == omega_fp8_gemv_ragged_steps(&e) &&
                              omega_fp8_gemv_shared_bytes(&e) == omega_fp8_gemv_ragged_shared_bytes(&e),
                              "k=%u lb%u sched%u coal%u: ragged-capable entry equals the plain entry on an exact multiple", k, lb, sched, coal);
                        agree++;
                    }
        printf("ragged-capable entry equals the plain entry on %u exact-multiple specs\n", agree);
    }

    /* 5. Stall distances and the independent decoder, on the ragged kernels the Flash-Next shapes use and the shapes around them */
    {
        long viol = 0; unsigned built = 0;
        for (unsigned lb = 8; lb <= 16; lb *= 2)
            for (unsigned rows = 1; rows <= 8; rows *= 2)
                for (unsigned sched = 0; sched < 2; sched++)
                    for (unsigned coal = 0; coal < 2; coal++)
                        for (unsigned k = 128; k <= 2688; k += 128) {
                            if (k % (32 * lb) == 0 || (coal && rows * 4 > 32)) continue;
                            OmegaFp8GemvSpec e = { .k = k, .lane_bytes = lb, .rows = rows, .warps = 4, .sched = sched, .coal = coal };
                            static BlackwellIRProgram pr;
                            const int rc = omega_blackwell_codegen_fp8_gemv_ragged_prog(&e, &pr);
                            CHECK(rc == 0 && pr.count <= BW_MAX_IR_INSNS, "k=%u lb%u rows%u sched%u coal%u builds", k, lb, rows, sched, coal);
                            if (rc != 0) continue;
                            const long v = stall_violations(&pr);
                            viol += v; built++;
                            CHECK(v == 0, "ragged k=%u lb%u rows%u sched%u coal%u: %ld stall-distance violations", k, lb, rows, sched, coal, v);
                        }
        printf("ragged stall distances: %u kernels, %ld violations\n", built, viol);
        /* the checker says no on a shortened stall (a control: the walk is not vacuous) */
        static BlackwellIRProgram pc;
        OmegaFp8GemvSpec cs = { .k = 640, .lane_bytes = 8, .rows = 1, .warps = 8, .sched = 1 };
        CHECK(omega_blackwell_codegen_fp8_gemv_ragged_prog(&cs, &pc) == 0 && stall_violations(&pc) == 0, "twin: sched 1 ragged k=640 has no violation");
        size_t at = pc.count;
        for (size_t i = 0; i < pc.count; i++) if (chk_fixed(pc.insns[i].op) && ((pc.insns[i].control >> 9) & 0xfu) > 1u) { at = i; break; }
        if (at < pc.count) pc.insns[at].control = (pc.insns[at].control & ~(0xfu << 9)) | (1u << 9);
        CHECK(at < pc.count && stall_violations(&pc) > 0, "the stall walk catches one shortened stall");
        /* decoder: the ragged kernel has the tail region (one BSSY / BSYNC pair) besides the lane-0 store region; an exact multiple has one pair */
        unsigned lines, bad, bssy, bsync;
        OmegaFp8GemvSpec r1 = { .k = 640, .lane_bytes = 8, .rows = 1, .warps = 8 }, r0 = { .k = 512, .lane_bytes = 8, .rows = 1, .warps = 8 };
        CHECK(listing_counts(&r1, &lines, &bad, &bssy, &bsync) == 0 && bad == 0 && bssy == 2 && bsync == 2, "ragged k=640 listing: %u lines, %u undecodable, BSSY %u BSYNC %u (want 2 / 2)", lines, bad, bssy, bsync);
        printf("ragged k=640 decoded by the sm121 disassembler: %u lines, %u undecodable, BSSY %u, BSYNC %u\n", lines, bad, bssy, bsync);
        CHECK(listing_counts(&r0, &lines, &bad, &bssy, &bsync) == 0 && bad == 0 && bssy == 1 && bsync == 1, "exact-multiple k=512 listing: %u lines, %u undecodable, BSSY %u BSYNC %u (want 1 / 1)", lines, bad, bssy, bsync);
    }

    printf("%s: %d checks, %d failed\n", g_failed ? "CODEGEN MOE RAGGED FAIL" : "CODEGEN MOE RAGGED PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
