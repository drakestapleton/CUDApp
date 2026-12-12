/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
#ifndef OMEGA_GPU_GATED_RESIDUAL_API_H
#define OMEGA_GPU_GATED_RESIDUAL_API_H
#include <stddef.h>
#include <stdint.h>
#include "omega_blackwell_codegen.h"
#ifdef __cplusplus
extern "C" {
#endif
/* The elementwise glue of the Qwen3.8-Flash-Next "Gated Residual" (hyper-connection), one token, f32 only.
 * H = hidden, S = streams, state h[S][H]. Seeded Omega owns admission, geometry and every instruction
 * (om/gated-residual/plan.om, kernel.om); this C file pair is the memory and session shell.
 *
 *   HCNORM   n[s][i] = h[s][i] * rsqrt(mean_i(h[s][i]^2) + epsilon) * w[s][i]     group = one stream of H
 *   HCSILU   t[r]    = silu(d[r] / S)                                             r < elements
 *   HCMIX    x[i]    = (1/S) * sum_s sigmoid(u[s][i]) * n[s][i]
 *   HCWRITE  h[s][i] = h[s][i] + y[i] * 2 * sigmoid(j[s] / S)                     in place on h
 *
 * HCNORM weights follow the Q38 graph convention (src/omega_gpu_q38_graph.h): the caller passes them already
 * folded to (1 + w), the model's zero-centred RMSNorm. The kernel multiplies by the buffer as given.
 * The down, inject and up products between these steps are GEMV kernels of other families.
 * dnn-activations SiLU is not reused for HCSILU: it has no input scale, and d / S is part of this kernel.
 *
 * Admission (refused before any session access): 1 <= S <= 16. HCSILU: hidden 0, 1 <= elements <= 2^30,
 * epsilon 0. The other three: hidden a nonzero multiple of 256 up to 8192, elements 0. HCNORM: epsilon a
 * positive normal finite f32; HCMIX and HCWRITE: epsilon 0. Inputs must be finite; values are not scanned.
 *
 * Launch geometry and the argument words at constant bank 0 byte 896 (pointers are two u32 words each):
 *   HCNORM   grid S x 1, 256 threads, 128 shared bytes, barrier 0. h, w, n, epsilon f32.   7 words
 *   HCSILU   grid ceil(elements/32) x 1, 32 threads.               d, t, elements u32.    5 words
 *   HCMIX    grid H/32 x 1, 32 threads.                            u, n, x.               6 words
 *   HCWRITE  grid H/32 x S, 32 threads.                            h, y, j.               6 words
 * Buffers in that order are buffer0..buffer2 of the execution entry (buffer2 is NULL for HCSILU). Sizes in
 * f32: h, w, n, u are S*H; x, y are H; j is S; d, t are elements. The written buffer is n, t, x or h. */
#define OMEGA_GPU_GATED_RESIDUAL_HCNORM 0u
#define OMEGA_GPU_GATED_RESIDUAL_HCSILU 1u
#define OMEGA_GPU_GATED_RESIDUAL_HCMIX 2u
#define OMEGA_GPU_GATED_RESIDUAL_HCWRITE 3u
typedef struct { uint64_t hidden, streams, elements; uint32_t kernel; float epsilon; } OmegaGpuGatedResidualShape;
enum { OMEGA_GPU_GATED_RESIDUAL_OK=0, OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS=1,
       OMEGA_GPU_GATED_RESIDUAL_REFUSED=2, OMEGA_GPU_GATED_RESIDUAL_CODEGEN=3,
       OMEGA_GPU_GATED_RESIDUAL_CHIP=4 };
/* Codegen is host-only; the execution entry requires an authorized GPU window. */
int omega_gpu_gated_residual_codegen(const OmegaGpuGatedResidualShape *shape, BlackwellIRProgram *program, uint8_t *code, size_t capacity, OmegaBlackwellKernel *kernel);
int omega_gpu_gated_residual(const OmegaGpuGatedResidualShape *shape, void *buffer0, void *buffer1, void *buffer2);
#ifdef __cplusplus
}
#endif
#endif
