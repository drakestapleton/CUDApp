/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
#include "omega_gpu_recovery.h"

#include <stdint.h>

/* One active submit-to-completion interval prevents a check/submit race between
 * runtime families. Owner latches are separate so one teardown cannot clear
 * another owner's uncertain work. Values are owner + 1; zero means idle. */
static uint32_t g_active;
static uint32_t g_latched[OMEGA_GPU_RECOVERY_OWNER_COUNT];
static uint32_t g_invalid_latched;

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

static int owner_valid(OmegaGpuRecoveryOwner owner)
{
    return (unsigned)owner < (unsigned)OMEGA_GPU_RECOVERY_OWNER_COUNT;
}

int omega_gpu_recovery_owner_is_blocked(OmegaGpuRecoveryOwner owner)
{
    return owner_valid(owner) && LOAD(g_latched[owner]) ? 1 : 0;
}

int omega_gpu_recovery_is_blocked(void)
{
    int owner;
    if (LOAD(g_invalid_latched)) return 1;
    for (owner = 0; owner < OMEGA_GPU_RECOVERY_OWNER_COUNT; owner++)
        if (LOAD(g_latched[owner])) return 1;
    return 0;
}

static int acquire(OmegaGpuRecoveryOwner owner, int allow_blocked)
{
    uint32_t expected = 0;
    const uint32_t active = owner_valid(owner) ? (uint32_t)owner + 1u : 0u;
    if (!active) return OMEGA_GPU_RECOVERY_BLOCKED;
    if (!allow_blocked && omega_gpu_recovery_is_blocked()) return OMEGA_GPU_RECOVERY_BLOCKED;
    if (!__atomic_compare_exchange_n(&g_active, &expected, active, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return OMEGA_GPU_RECOVERY_BUSY;
    /* A latch can be published between the first check and acquisition. */
    if (!allow_blocked && omega_gpu_recovery_is_blocked()) {
        STORE(g_active, 0u);
        return OMEGA_GPU_RECOVERY_BLOCKED;
    }
    return OMEGA_GPU_RECOVERY_OK; /* MUT:RECOVERY_ADMISSION_HELD */
}

int omega_gpu_recovery_begin(OmegaGpuRecoveryOwner owner)
{
    return acquire(owner, 0);
}

int omega_gpu_recovery_begin_teardown(OmegaGpuRecoveryOwner owner)
{
    return acquire(owner, 1);
}

void omega_gpu_recovery_end(OmegaGpuRecoveryOwner owner)
{
    const uint32_t active = owner_valid(owner) ? (uint32_t)owner + 1u : 0u;
    if (active && LOAD(g_active) == active) STORE(g_active, 0u);
}

void omega_gpu_recovery_latch(OmegaGpuRecoveryOwner owner)
{
    if (owner_valid(owner)) STORE(g_latched[owner], 1u);
    else STORE(g_invalid_latched, 1u);
}

void omega_gpu_recovery_acknowledge(OmegaGpuRecoveryOwner owner)
{
    if (owner_valid(owner)) STORE(g_latched[owner], 0u); /* MUT:RECOVERY_OWNER_ACK */
}

