/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/*
 * m16_native.c -- M16 libcuda-free native accelerator implementation.
 *
 * Implements clean, reusable submission wrappers around nvrm/ without
 * any closed NVIDIA userspace libraries or hardcoded addresses.
 */
#include "m16_native.h"
#include "cpu_barrier.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(CUDAPP_MIGRATION_PENDING_C_M16NATIVE)
#define ENG_C_PART 1
#endif
#include "omega_eng_dec.h"
#include "omega_fixture_rest.h"

int m16_native_open(M16NativeContext *ctx) {
    if (!ctx) return -1;
    memset(ctx, 0, sizeof(*ctx));
    if (nvrm_open(&ctx->rm) == 0) return 0;
    nvrm_close(&ctx->rm);
    return -1;
}

int m16_native_alloc_memory(M16NativeContext *ctx, size_t size, void **cpu_addr, uint64_t *gpu_va) {
    if (!ctx || !cpu_addr || !gpu_va) return -1;
    for (size_t i = 0; i < sizeof ctx->legacy_allocs / sizeof ctx->legacy_allocs[0]; i++) {
        NvrmMem *mem = &ctx->legacy_allocs[i];
        if (mem->handle) continue;
        if (nvrm_alloc(&ctx->rm, size, mem) != 0) return -1;
        *cpu_addr = mem->cpu;
        *gpu_va = mem->va;
        return 0;
    }
    return -1;
}

int m16_native_free_memory(M16NativeContext *ctx, void *cpu_addr) {
    if (!ctx || !cpu_addr) return -1;
    for (size_t i = 0; i < sizeof ctx->legacy_allocs / sizeof ctx->legacy_allocs[0]; i++) {
        if (ctx->legacy_allocs[i].cpu == cpu_addr && ctx->legacy_allocs[i].handle)
            return nvrm_free(&ctx->rm, &ctx->legacy_allocs[i]);
    }
    return -1;
}

int m16_native_create_channel(M16NativeContext *ctx) {
    if (!ctx) return -1;
    if (nvrm_channel(&ctx->rm) != 0) return -1;
    /* The CPU rewrites this command buffer between retired submissions.
     * Bypass the GPU cache so the next submission reads the new commands. */
    if (nvrm_alloc_gpu_uncached(&ctx->rm, 0x1000, &ctx->pb_mem) != 0) return -1;
    return 0;
}

int m16_native_build_release(uint32_t *words, uint64_t marker_va, uint32_t payload, uint32_t compute_class) {
    if (eng_on()) {
        uint64_t in[4], w[16];
        int i;
        in[0] = words ? 1u : 0u;
        in[1] = marker_va;
        in[2] = payload;
        in[3] = compute_class;
        if (eng_ask(ENG_OP_M16REL, in, 4, w) != 0 || w[0] == 0) return -1;
        for (i = 0; i < 8; i++) words[i] = (uint32_t)w[1 + i];
        return (int)w[0];
    }
    if (!words) return -1;
    uint32_t n = 0;
    /* Bind compute class to subchannel 1 */
    words[n++] = nvrm_mthd(1, 0x0000, 1);
    words[n++] = compute_class;

    /* Semaphore release method packet on subchannel 0 */
    words[n++] = nvrm_mthd(0, 0x005c, 5);
    words[n++] = (uint32_t)marker_va;
    words[n++] = (uint32_t)(marker_va >> 32);
    words[n++] = payload;
    words[n++] = 0;
    words[n++] = 0x1 | (1u << 20); /* RELEASE | WFI */
    return (int)n;
}

int m16_native_enqueue_methods(M16NativeContext *ctx, const uint32_t *methods, size_t count) {
    if (!ctx || !methods || count == 0) return -1;
    if (count > UINT32_MAX || count > ctx->pb_mem.size / sizeof(uint32_t)) return -1;
    memcpy(ctx->pb_mem.cpu, methods, count * sizeof(uint32_t));
    nvrm_cpu_barrier();
    return nvrm_enqueue(&ctx->rm, &ctx->pb_mem, 0, (uint32_t)count);
}

void m16_native_ring_doorbell(M16NativeContext *ctx) {
    if (ctx) nvrm_ring(&ctx->rm);
}

int m16_native_submit_methods(M16NativeContext *ctx, const uint32_t *methods, size_t count) {
    if (m16_native_enqueue_methods(ctx, methods, count) != 0) return -1;
    m16_native_ring_doorbell(ctx);
    return 0;
}

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return omega_fixture_calc(FR_NS, (uint64_t)t.tv_sec, (uint64_t)t.tv_nsec, 0);
}

int m16_native_wait_marker(volatile uint32_t *marker, uint32_t expected, uint64_t timeout_ms) {
    return m16_native_wait_marker_ge(marker, expected, timeout_ms);
}

static int marker_reached(uint32_t observed, uint32_t target) {
    if (eng_on()) {
        uint64_t in[2] = {observed, target}, w[16];
        if (eng_ask(ENG_OP_SEQGE, in, 2, w) != 0) return -1;
        return w[0] == 1;
    }
    return (int32_t)(observed - target) >= 0;
}

int m16_native_wait_marker_ge(volatile uint32_t *marker, uint32_t target, uint64_t timeout_ms) {
    if (!marker) return -1;
    uint64_t duration, end;
    if (__builtin_mul_overflow(timeout_ms, 1000000ull, &duration) ||
        __builtin_add_overflow(now_ns(), duration, &end)) end = UINT64_MAX;
    while (now_ns() < end) {
        int reached = marker_reached(*marker, target);
        if (reached != 0) return reached == 1 ? 0 : -1;
        usleep(50);
        nvrm_cpu_relax();
    }
    return marker_reached(*marker, target) == 1 ? 0 : -1;
}

int m16_native_close(M16NativeContext *ctx) {
    return ctx ? nvrm_close(&ctx->rm) : -1;
}
