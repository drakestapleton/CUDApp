/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/* Memory/session shell. Admission, launch geometry and all arithmetic are .om. */
#include "omega_gpu_gated_residual_api.h"
#include "omega_gpu_om_ir.h"
#include "omega_gpu_session.h"
#include "cudapp_native.h"
#include <stdlib.h>
#include <string.h>
static int plan(const OmegaGpuGatedResidualShape *s,uint64_t words[8],uint64_t p[16]) {
    uint32_t bits;uint64_t result=0;memcpy(&bits,&s->epsilon,4);
    memset(words,0,8*sizeof *words);
    words[0]=s->kernel;words[1]=s->hidden;words[2]=s->streams;words[3]=s->elements;words[4]=bits;
    if(omega_gr_plan(&result,words,8,p,16)) return OMEGA_GPU_GATED_RESIDUAL_CODEGEN;
    return result ? OMEGA_GPU_GATED_RESIDUAL_REFUSED : OMEGA_GPU_GATED_RESIDUAL_OK;
}
int omega_gpu_gated_residual_codegen(const OmegaGpuGatedResidualShape *s,BlackwellIRProgram *program,uint8_t *code,size_t capacity,OmegaBlackwellKernel *kernel) {
    uint64_t words[8],p[16];
    if(!s||!program||!code||!kernel) return OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS;
    memset(kernel,0,sizeof *kernel);
    int rc=plan(s,words,p);if(rc) return rc;
    if(omega_gpu_om_ir_replay(omega_gated_residual,words[0],words[1],words[2],0,program,NULL) ||
       omega_blackwell_kernel_encode_into(program,code,capacity,kernel)) return OMEGA_GPU_GATED_RESIDUAL_CODEGEN;
    return OMEGA_GPU_GATED_RESIDUAL_OK;
}
int omega_gpu_gated_residual(const OmegaGpuGatedResidualShape *s,void *buffer0,void *buffer1,void *buffer2) {
    uint64_t words[8],p[16];void *host[3]={buffer0,buffer1,buffer2};
    if(!s||!buffer0||!buffer1) return OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS;
    int rc=plan(s,words,p);if(rc) return rc; /* Refusal must precede session/device access. */
    const unsigned n=(unsigned)p[8],out=(unsigned)p[6];
    if(n==3&&!buffer2) return OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS;
    BlackwellIRProgram *program=malloc(sizeof *program);uint8_t *code=malloc(65536);
    OmegaBlackwellKernel kernel={0};
    if(!program||!code) {free(program);free(code);return OMEGA_GPU_GATED_RESIDUAL_CODEGEN;}
    rc=omega_gpu_gated_residual_codegen(s,program,code,65536,&kernel);
    if(rc) {free(program);free(code);return rc;}
    OmegaGpuMem buffers[4]={0};uint32_t args[7];
    omega_gpu_session_lock();
    if(!omega_gpu_session_open()) {rc=OMEGA_GPU_GATED_RESIDUAL_CHIP;goto cleanup;}
    for(unsigned i=0;i<n;++i) if(omega_gpu_session_alloc(p[i],&buffers[i])) {rc=OMEGA_GPU_GATED_RESIDUAL_CHIP;goto cleanup;}
    if(omega_gpu_session_alloc_code(kernel.code_size,&buffers[3])) {rc=OMEGA_GPU_GATED_RESIDUAL_CHIP;goto cleanup;}
    for(unsigned i=0;i<n;++i) {
        if(i==out&&!p[11]) memset(buffers[i].cpu,0,p[i]); else memcpy(buffers[i].cpu,host[i],p[i]);
        if(omega_gpu_session_sync_to_gpu(&buffers[i])) {rc=OMEGA_GPU_GATED_RESIDUAL_CHIP;goto cleanup;}
        args[2*i]=(uint32_t)buffers[i].va;args[2*i+1]=(uint32_t)(buffers[i].va>>32);
    }
    memcpy(buffers[3].cpu,code,kernel.code_size);
    if(omega_gpu_session_sync_to_gpu(&buffers[3])) {rc=OMEGA_GPU_GATED_RESIDUAL_CHIP;goto cleanup;}
    if(p[9]) args[2*n]=(uint32_t)p[10];
    OmegaGpuLaunch launch={.code_va=buffers[3].va,.gpr_count=omega_bw_gpr_declared(program->regalloc.peak_gpr_usage),
        .threads_x=(uint32_t)p[5],.threads_y=1,.grid_x=(uint32_t)p[3],.grid_y=(uint32_t)p[4],.num_elements=p[out]/4,
        .args=args,.n_args=2*n+(uint32_t)p[9],.timeout_ms=30000,.shared_bytes=(uint32_t)p[7]};
    if(omega_gpu_session_launch(&launch,NULL,NULL) || omega_gpu_session_sync_to_cpu(&buffers[out])) {
        rc=OMEGA_GPU_GATED_RESIDUAL_CHIP;goto cleanup;
    }
    memcpy(host[out],buffers[out].cpu,p[out]);
cleanup:
    for(unsigned i=0;i<4;++i) omega_gpu_session_free(&buffers[i]);
    omega_gpu_session_unlock();free(program);free(code);return rc;
}
