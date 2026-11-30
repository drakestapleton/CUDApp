/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
#ifndef OMEGA_GPU_RECOVERY_H
#define OMEGA_GPU_RECOVERY_H

/* Internal process-wide submission and uncertain-completion coordinator. */
typedef enum {
    OMEGA_GPU_RECOVERY_SESSION = 0,
    OMEGA_GPU_RECOVERY_ENGINE,
    OMEGA_GPU_RECOVERY_DIRECT,
    OMEGA_GPU_RECOVERY_OWNER_COUNT
} OmegaGpuRecoveryOwner;

enum {
    OMEGA_GPU_RECOVERY_OK = 0,
    OMEGA_GPU_RECOVERY_BUSY,
    OMEGA_GPU_RECOVERY_BLOCKED
};

/* Admission covers the interval from submit through positively observed completion. */
int omega_gpu_recovery_begin(OmegaGpuRecoveryOwner owner);
void omega_gpu_recovery_end(OmegaGpuRecoveryOwner owner);

/* Recovery admission ignores the latch but still excludes every submission. */
int omega_gpu_recovery_begin_teardown(OmegaGpuRecoveryOwner owner);

/* Acknowledgement clears only this owner; another uncertain owner keeps the process blocked. */
void omega_gpu_recovery_latch(OmegaGpuRecoveryOwner owner);
void omega_gpu_recovery_acknowledge(OmegaGpuRecoveryOwner owner);
int omega_gpu_recovery_owner_is_blocked(OmegaGpuRecoveryOwner owner);
int omega_gpu_recovery_is_blocked(void);

#endif /* OMEGA_GPU_RECOVERY_H */
