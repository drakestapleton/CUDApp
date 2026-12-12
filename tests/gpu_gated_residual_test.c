/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/* Gated-residual glue kernels (om/gated-residual) on the host warp simulator against an independent double
 * reference. Every case runs under both fragment orders and three warp visit orders. The simulator models no
 * scoreboards, so the encoded bytes of every kernel also pass the static hazard checker (omega_bw_hazard.h).
 * No device is opened: the five wrapped session entries abort outside --chip and --shell-contract. */
#include "omega_gpu_gated_residual_api.h"
#include "omega_gpu_om_ir.h"
#include "omega_bw_hazard.h"
#include "omega_gpu_session.h"
#include "cudapp_native.h"
#include "bw_warp_sim_k.h"
#include "gpu_gated_residual_ref.h"
#include <float.h>
#include <stdio.h>
static int failures,opens,locks,unlocks,frees,allocs,open_success,chip_mode,shell_mode;
static OmegaGpuSession *fake_session=(OmegaGpuSession *)(uintptr_t)1;
OmegaGpuSession *__real_omega_gpu_session_open(void);
void __real_omega_gpu_session_lock(void);
void __real_omega_gpu_session_unlock(void);
void __real_omega_gpu_session_free(OmegaGpuMem *);
int __real_omega_gpu_session_alloc(size_t,OmegaGpuMem *);
OmegaGpuSession *__wrap_omega_gpu_session_open(void) {
    if(chip_mode) return __real_omega_gpu_session_open();
    if(!shell_mode) {fputs("GR-HOST-GUARD session_open\n",stderr);abort();}
    ++opens;return open_success ? fake_session : NULL;
}
void __wrap_omega_gpu_session_lock(void) {
    if(chip_mode) {__real_omega_gpu_session_lock();return;}
    if(!shell_mode) {fputs("GR-HOST-GUARD session_lock\n",stderr);abort();}
    ++locks;
}
void __wrap_omega_gpu_session_unlock(void) {
    if(chip_mode) {__real_omega_gpu_session_unlock();return;}
    if(!shell_mode) {fputs("GR-HOST-GUARD session_unlock\n",stderr);abort();}
    ++unlocks;
}
void __wrap_omega_gpu_session_free(OmegaGpuMem *m) {
    if(chip_mode) {__real_omega_gpu_session_free(m);return;}
    if(!shell_mode) {fputs("GR-HOST-GUARD session_free\n",stderr);abort();}
    ++frees;
}
int __wrap_omega_gpu_session_alloc(size_t bytes,OmegaGpuMem *m) {
    if(chip_mode) return __real_omega_gpu_session_alloc(bytes,m);
    if(!shell_mode) {fputs("GR-HOST-GUARD session_alloc\n",stderr);abort();}
    ++allocs;return -1;
}
#define CHECK(v) do { if (!(v)) { fprintf(stderr,"gated-residual line %d: %s\n",__LINE__,#v);++failures; } } while(0)
#define NORM OMEGA_GPU_GATED_RESIDUAL_HCNORM
#define SILU OMEGA_GPU_GATED_RESIDUAL_HCSILU
#define MIX OMEGA_GPU_GATED_RESIDUAL_HCMIX
#define WRITE OMEGA_GPU_GATED_RESIDUAL_HCWRITE
#define SENTINEL 12345.0f
static const char *const names[]={"HCNORM","HCSILU","HCMIX","HCWRITE"};
static uint8_t smem[128];
static OmegaBwHazardReport hazards;
static double worst[4]; /* largest |got - want| / envelope seen per kernel, perturbed controls excluded */
static uint32_t seed;
static float rnd(void) { seed=seed*1664525u+1013904223u;return (float)((seed>>8)&0xffffu)/32768.0f-1.0f; } /* [-1, 1) */
/* Gate and activation inputs: both zeros, the saturation cut (80, and 320 = 80 * 4), far tails, largest finite. */
static const float corpus[]={0.0f,-0.0f,0.000001f,-0.000001f,0.125f,-0.125f,0.5f,-0.5f,1,-1,2,-2,3,-3,5,-5,8,-8,10,-10,
    20,-20,79.5f,-79.5f,80,-80,100,-100,320,-320,1000,-1000,65504,-65504,1.0e30f,-1.0e30f,FLT_MAX,-FLT_MAX};
#define NCORPUS (sizeof corpus/sizeof *corpus)
/* A stream of the state: 0 all zero (epsilon alone), 1 tiny (epsilon dominates), 2 large, 3 one spike. */
static float stream_value(unsigned pattern,size_t i) {
    float r=rnd();
    if(pattern==0) return 0.0f;
    if(pattern==1) return r*0.0001f;
    if(pattern==2) return r*1.0e15f;
    return i==7 ? -100.0f : 0.0f;
}
typedef struct { unsigned kernel; size_t H,S,R; unsigned variant; } Case;
/* variant 0: ordinary random data, each stream on its own scale. 1..4: edge patterns, rotated by the variant.
 * 5: every gate input negative. raw receives the zero-centred norm weight (HCNORM only). */
static void fill(const Case *c,float *b[3],float *raw) {
    const size_t H=c->H,S=c->S;const unsigned v=c->variant;
    seed=0x9e3779b9u*(uint32_t)(c->kernel+1u)+(uint32_t)(H*31u+S*7u+c->R+v);
    if(c->kernel==NORM) for(size_t s=0;s<S;++s) for(size_t i=0;i<H;++i) {
        b[0][s*H+i]=(v==0||v==5) ? rnd()*3.0f*(float)(s+1) : stream_value((unsigned)((s+v-1u)%4u),i);
        raw[s*H+i]=rnd()*0.5f;b[1][s*H+i]=1.0f+raw[s*H+i]; /* the caller's fold to (1 + w) */
    }
    if(c->kernel==SILU) for(size_t r=0;r<c->R;++r)
        b[0][r]=v==0 ? rnd()*12.0f : v==5 ? -fabsf(rnd()*12.0f)-0.5f : corpus[(r+v*5u)%NCORPUS];
    if(c->kernel==MIX) for(size_t s=0;s<S;++s) for(size_t i=0;i<H;++i) {
        b[0][s*H+i]=v==0 ? rnd()*6.0f : v==5 ? -fabsf(rnd()*6.0f)-0.25f : corpus[(s*7u+i+v)%NCORPUS];
        b[1][s*H+i]=(v==0||v==5) ? rnd()*4.0f*(float)(s+1) : (s+v)%3u==0 ? rnd()*1.0e15f : rnd();
    }
    if(c->kernel==WRITE) {
        for(size_t s=0;s<S;++s) {
            b[2][s]=v==0 ? rnd()*8.0f : v==5 ? -fabsf(rnd()*8.0f)-1.0f : corpus[(s*5u+v*3u)%NCORPUS];
            for(size_t i=0;i<H;++i) b[0][s*H+i]=(v==0||v==5) ? rnd()*3.0f : (s+v)%3u==0 ? rnd()*1.0e15f : rnd();
        }
        for(size_t i=0;i<H;++i) b[1][i]=(v==0||v==5) ? rnd()*2.0f : v==2 ? rnd()*1.0e10f : rnd();
    }
}
static void put64(uint32_t *p,uintptr_t v) { p[0]=(uint32_t)v;p[1]=(uint32_t)((uint64_t)v>>32); }
static int plan_of(const OmegaGpuGatedResidualShape *s,uint64_t p[16]) {
    uint64_t w[8]={s->kernel,s->hidden,s->streams,s->elements,0,0,0,0},result=99;uint32_t bits;
    memcpy(&bits,&s->epsilon,4);w[4]=bits;
    if(omega_gr_plan(&result,w,8,p,16)!=OMEGA_OK) return -1;
    return (int)result;
}
/* Returns 1 when every schedule matched the reference. wrong perturbs the computed output: must return 0. */
static int run_case(const Case *c,int wrong) {
    OmegaGpuGatedResidualShape shape={c->kernel==SILU?0:c->H,c->S,c->kernel==SILU?c->R:0,c->kernel,c->kernel==NORM?0.000001f:0.0f};
    uint64_t p[16];float *b[3]={0},*keep[3]={0};size_t n[3]={0};
    if(plan_of(&shape,p)!=0) { CHECK(!"admitted shape refused");return 0; }
    const unsigned nb=(unsigned)p[8],out=(unsigned)p[6];
    for(unsigned i=0;i<nb;++i) {
        n[i]=(size_t)p[i]/4;b[i]=malloc((n[i]+1)*4);keep[i]=malloc((n[i]+1)*4);
        if(!b[i]||!keep[i]) abort();
        for(size_t k=0;k<=n[i];++k) b[i][k]=SENTINEL;
    }
    float *raw=malloc((n[0]+1)*4);double *want=malloc(n[out]*sizeof *want),*mag=malloc(n[out]*sizeof *mag);
    BlackwellIRProgram *prog=malloc(sizeof *prog);uint8_t *code=malloc(OMEGA_BW_CODE_CAP_MAX);OmegaBlackwellKernel k;
    if(!raw||!want||!mag||!prog||!code) abort();
    fill(c,b,raw);
    for(unsigned i=0;i<nb;++i) memcpy(keep[i],b[i],(n[i]+1)*4);
    if(c->kernel==NORM) gr_ref_norm(b[0],raw,(double)shape.epsilon,c->H,c->S,want,mag);
    if(c->kernel==SILU) gr_ref_silu(b[0],c->R,c->S,want,mag);
    if(c->kernel==MIX) gr_ref_mix(b[0],b[1],c->H,c->S,want,mag);
    if(c->kernel==WRITE) gr_ref_write(b[0],b[1],b[2],c->H,c->S,want,mag);
    int rc=omega_gpu_gated_residual_codegen(&shape,prog,code,OMEGA_BW_CODE_CAP_MAX,&k);
    CHECK(rc==0);
    if(!rc) { /* every instruction decoded, no RAW/WAR/WAW finding in the bytes the chip would run */
        int checked=omega_bw_hazard_check(k.code,k.code_size,&hazards);
        if(checked||hazards.count) fprintf(stderr,"%s H=%zu S=%zu hazard check rc=%d findings=%zu bad_pc=%lld\n",names[c->kernel],c->H,c->S,checked,hazards.count,(long long)hazards.bad_pc);
        CHECK(checked==0 && hazards.count==0);
    }
    int equal=!rc;
    for(unsigned run=0;run<(chip_mode?1u:6u)&&!rc;++run) {
        memcpy(b[out],keep[out],(n[out]+1)*4); /* fresh sentinel output, or the original state for the in-place write */
        if(chip_mode) { rc=omega_gpu_gated_residual(&shape,b[0],b[1],nb==3?b[2]:NULL);CHECK(rc==0); }
        else {
            WsSim sim={0};sim.p=prog;sim.threads=(uint32_t)p[5];sim.order=(int)(run&1u);
            sim.warp_sched=run/2u==2u ? 0x9e3779b9u : run/2u;
            if(p[7]) { sim.smem=smem;sim.smem_bytes=(uint32_t)p[7]; }
            uint32_t *cb=&sim.cbank[896/4];
            for(unsigned i=0;i<nb;++i) {
                put64(cb+2*i,(uintptr_t)b[i]);
                sim.ranges[i]=(WsRange){(uintptr_t)b[i],(uintptr_t)b[i]+n[i]*4};
            }
            if(p[9]) cb[2*nb]=(uint32_t)p[10];
            sim.nranges=(int)nb;
            rc=ws_run(&sim,(uint32_t)p[3],(uint32_t)p[4]);
            if(rc) fprintf(stderr,"%s simulator run %u: %s\n",names[c->kernel],run,sim.msg);
            CHECK(rc==0);
        }
        if(rc) { equal=0;break; }
        for(size_t i=0;i<n[out];++i) {
            if(wrong) b[out][i]+=0.25f;
            else if(isfinite(b[out][i])) { double part=fabs((double)b[out][i]-want[i])/(0.000003+0.000003*mag[i]);if(part>worst[c->kernel]) worst[c->kernel]=part; }
            if(!gr_equal(b[out][i],want[i],mag[i])) {
                equal=0;
                if(!wrong) { fprintf(stderr,"%s H=%zu S=%zu R=%zu variant=%u run=%u i=%zu got=%.9g want=%.17g mag=%.9g\n",names[c->kernel],c->H,c->S,c->R,c->variant,run,i,(double)b[out][i],want[i],mag[i]);break; }
            }
        }
        for(unsigned i=0;i<nb;++i) {
            CHECK(b[i][n[i]]==SENTINEL); /* nothing past the end */
            if(i!=out) CHECK(!memcmp(b[i],keep[i],n[i]*4)); /* inputs untouched */
        }
        if(wrong||!equal) break;
    }
    if(!wrong) CHECK(equal);
    for(unsigned i=0;i<nb;++i) { free(b[i]);free(keep[i]); }
    free(raw);free(want);free(mag);free(prog);free(code);return equal;
}
static void refuse(unsigned kernel,uint64_t H,uint64_t S,uint64_t R,float eps,int root_too) {
    OmegaGpuGatedResidualShape s={H,S,R,kernel,eps};uint64_t p[16];float f[4]={0};
    BlackwellIRProgram *prog=malloc(sizeof *prog);uint8_t code[4096];OmegaBlackwellKernel k;
    if(!prog) abort();
    int refused=plan_of(&s,p)==1;
    CHECK(refused);
    for(unsigned i=0;i<16;++i) CHECK(p[i]==0); /* a refusal leaves no partial plan */
    CHECK(omega_gpu_gated_residual_codegen(&s,prog,code,sizeof code,&k)==OMEGA_GPU_GATED_RESIDUAL_REFUSED);
    /* The execution entry is called only when the plan refuses, so a widened plan fails here, not in the guard. */
    if(refused) CHECK(omega_gpu_gated_residual(&s,f,f,f)==OMEGA_GPU_GATED_RESIDUAL_REFUSED);
    /* The kernel root repeats the hidden and stream admission and must refuse on its own. */
    if(root_too) CHECK(omega_gpu_om_ir_replay(omega_gated_residual,kernel,H,S,0,prog,NULL)==OMEGA_OM_IR_REFUSED);
    free(prog);
}
static void refusals(void) {
    const float eps=0.000001f;float f[4]={0};
    for(unsigned kernel=0;kernel<4;++kernel) {
        const uint64_t H=kernel==SILU?0:2560,R=kernel==SILU?320:0;const float e=kernel==NORM?eps:0.0f;
        refuse(kernel,H,0,R,e,1);                       /* zero streams */
        refuse(kernel,H,17,R,e,1);                      /* past the unrolled stream limit */
        refuse(kernel,H,4294967300ULL,R,e,1);           /* 2^32 + 4: must not wrap to 4 */
        if(kernel==SILU) {
            refuse(kernel,0,4,0,e,0);                   /* zero elements */
            refuse(kernel,0,4,1073741825ULL,e,0);       /* past 2^30 */
            refuse(kernel,0,4,4294967616ULL,e,0);       /* 2^32 + 320: must not wrap to 320 */
            refuse(kernel,2560,4,320,e,1);              /* hidden is not a field of HCSILU */
            refuse(kernel,0,4,320,eps,0);               /* nor is epsilon */
            continue;
        }
        refuse(kernel,0,4,0,e,1);                       /* zero hidden */
        refuse(kernel,2561,4,0,e,1);                    /* not a multiple of 256 */
        refuse(kernel,2560+32,4,0,e,1);                 /* a multiple of 32 only */
        refuse(kernel,128,4,0,e,1);                     /* below one element per thread */
        refuse(kernel,8448,4,0,e,1);                    /* a multiple of 256 past 8192 */
        refuse(kernel,4294969856ULL,4,0,e,1);           /* 2^32 + 2560: must not wrap to 2560 */
        refuse(kernel,9223372036854775808ULL,4,0,e,1);  /* 2^63 */
        refuse(kernel,2560,4,320,e,0);                  /* elements is a field of HCSILU only */
        if(kernel!=NORM) refuse(kernel,2560,4,0,eps,0); /* epsilon is a field of HCNORM only */
    }
    refuse(NORM,2560,4,0,0.0f,0);refuse(NORM,2560,4,0,-eps,0);refuse(NORM,2560,4,0,INFINITY,0);
    refuse(NORM,2560,4,0,NAN,0);refuse(NORM,2560,4,0,1.0e-39f,0); /* zero, negative, infinite, NaN, subnormal */
    refuse(4,2560,4,0,0.0f,1);                          /* unknown kernel */
    { BlackwellIRProgram *prog=malloc(sizeof *prog);if(!prog) abort(); /* reserved root word */
      CHECK(omega_gpu_om_ir_replay(omega_gated_residual,NORM,2560,4,1,prog,NULL)==OMEGA_OM_IR_REFUSED);free(prog); }
    CHECK(opens==0 && locks==0 && unlocks==0 && frees==0 && allocs==0);
    OmegaGpuGatedResidualShape s={2560,4,0,NORM,eps};
    CHECK(omega_gpu_gated_residual(NULL,f,f,f)==OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS);
    CHECK(omega_gpu_gated_residual(&s,NULL,f,f)==OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS);
    CHECK(omega_gpu_gated_residual(&s,f,f,NULL)==OMEGA_GPU_GATED_RESIDUAL_BAD_ARGS); /* three-buffer kernel */
    CHECK(opens==0 && locks==0 && unlocks==0 && frees==0 && allocs==0);
    /* The model's geometry: H 2560, S 4, R 320. */
    uint64_t p[16];uint32_t bits;memcpy(&bits,&eps,4);
    CHECK(plan_of(&s,p)==0 && p[0]==40960 && p[1]==40960 && p[2]==40960 && p[3]==4 && p[4]==1 && p[5]==256);
    CHECK(p[6]==2 && p[7]==128 && p[8]==3 && p[9]==1 && p[10]==bits && p[11]==0);
    s=(OmegaGpuGatedResidualShape){0,4,320,SILU,0.0f};
    CHECK(plan_of(&s,p)==0 && p[0]==1280 && p[1]==1280 && p[2]==0 && p[3]==10 && p[4]==1 && p[5]==32);
    CHECK(p[6]==1 && p[7]==0 && p[8]==2 && p[9]==1 && p[10]==320 && p[11]==0);
    s=(OmegaGpuGatedResidualShape){2560,4,0,MIX,0.0f};
    CHECK(plan_of(&s,p)==0 && p[0]==40960 && p[1]==40960 && p[2]==10240 && p[3]==80 && p[4]==1 && p[5]==32);
    CHECK(p[6]==2 && p[7]==0 && p[8]==3 && p[9]==0 && p[11]==0);
    s=(OmegaGpuGatedResidualShape){2560,4,0,WRITE,0.0f};
    CHECK(plan_of(&s,p)==0 && p[0]==40960 && p[1]==10240 && p[2]==16 && p[3]==80 && p[4]==4 && p[5]==32);
    CHECK(p[6]==0 && p[7]==0 && p[8]==3 && p[9]==0 && p[11]==1);
    s=(OmegaGpuGatedResidualShape){0,16,1073741824ULL,SILU,0.0f}; /* the largest count, not allocated */
    CHECK(plan_of(&s,p)==0 && p[0]==4294967296ULL && p[3]==33554432ULL);
    if(shell_mode) {
        s=(OmegaGpuGatedResidualShape){2560,4,0,WRITE,0.0f};
        CHECK(omega_gpu_gated_residual(&s,f,f,f)==OMEGA_GPU_GATED_RESIDUAL_CHIP);
        CHECK(opens==1 && locks==1 && unlocks==1 && frees==4 && allocs==0);
        open_success=1;
        CHECK(omega_gpu_gated_residual(&s,f,f,f)==OMEGA_GPU_GATED_RESIDUAL_CHIP);
        CHECK(opens==2 && locks==2 && unlocks==2 && frees==8 && allocs==1);
        open_success=0;
    }
}
int main(int argc,char **argv) {
    if(argc!=2 || (strcmp(argv[1],"--sim")&&strcmp(argv[1],"--quick")&&strcmp(argv[1],"--chip")&&strcmp(argv[1],"--shell-contract"))) return 2;
    chip_mode=!strcmp(argv[1],"--chip");
    shell_mode=!strcmp(argv[1],"--shell-contract");
#ifndef GR_CHIP_RUNNER
    if(chip_mode) {fputs("NOT_RUN: build the separate operator-only chip runner\n",stderr);return 2;}
#else
    if(!chip_mode) return 2;
#endif
#ifdef GR_GUARD_MUTANT
    if(!chip_mode && !shell_mode) (void)omega_gpu_session_open();
#endif
    int quick=!strcmp(argv[1],"--quick");refusals();
    if(shell_mode) {
        if(failures) {puts("gated-residual shell-contract: FAIL");return 1;}
        puts("gated-residual shell-contract: PASS (NULL open: 0 allocs; non-NULL open: 1 failed alloc; isolated fake backend)");return 0;
    }
    static const struct { size_t H,S; } pairs[]={{2560,4},{512,3},{256,1},{1024,2},{8192,16}};
    static const struct { size_t R,S; } counts[]={{320,4},{1,3},{31,1},{33,16},{65,3},{513,4}};
    unsigned cases=0;
    for(unsigned kernel=0;kernel<4;++kernel) {
        Case control={kernel,2560,4,320,0};
        CHECK(!run_case(&control,1)); /* a perturbed result must not pass */
        if(kernel==SILU) {
            for(unsigned j=0;j<sizeof counts/sizeof *counts;++j) for(unsigned v=0;v<6;++v) {
                Case c={kernel,0,counts[j].S,counts[j].R,v};CHECK(run_case(&c,0));++cases;
            }
            /* rotate the corpus through a single lane so every value meets the tail path too */
            for(unsigned v=6;v<6+(unsigned)NCORPUS;++v) { Case c={kernel,0,4,1,v};CHECK(run_case(&c,0));++cases; }
            continue;
        }
        for(unsigned j=0;j<(quick?4u:5u);++j) for(unsigned v=0;v<6;++v) {
            Case c={kernel,pairs[j].H,pairs[j].S,0,v};CHECK(run_case(&c,0));++cases;
        }
    }
    if(failures) {printf("gated-residual %s: FAIL (%d checks)\n",chip_mode?"chip":"host+warp-sim",failures);return 1;}
    printf("gated-residual worst error / envelope: HCNORM %.3f HCSILU %.3f HCMIX %.3f HCWRITE %.3f\n",worst[0],worst[1],worst[2],worst[3]);
    printf("gated-residual %s: PASS (4 kernels, %u cases, %s, independent double references, hazard-free encodings, refusal-before-open, wrong-result controls)\n",chip_mode?"chip":"host+warp-sim",cases,chip_mode?"one run each":"6 schedules each");return 0;
}
