/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
#ifndef GPU_GATED_RESIDUAL_REF_H
#define GPU_GATED_RESIDUAL_REF_H
#include <math.h>
#include <stddef.h>
/* Oracle only: double libm written from the model formulas (zero-centred grouped RMSNorm, the gated
 * residual mixer and the decoder layer's write-back). No emitted-kernel or plan helper is reused.
 * want[] is the value; mag[] is the sum of the absolute values of the terms of its final sum, which is
 * what a rounding envelope of a sum scales with (mag equals |want| for a single product). */
static double gr_sigmoid(double v) { return v>=0.0 ? 1.0/(1.0+exp(-v)) : exp(v)/(1.0+exp(v)); }
/* raw is the model's zero-centred weight; the model multiplies by (1 + raw) in f32. */
static void gr_ref_norm(const float *h,const float *raw,double eps,size_t H,size_t S,double *want,double *mag) {
    for(size_t s=0;s<S;++s) {
        double sum=0.0;
        for(size_t i=0;i<H;++i) sum+=(double)h[s*H+i]*(double)h[s*H+i];
        double r=1.0/sqrt(sum/(double)H+eps);
        for(size_t i=0;i<H;++i) {
            float folded=1.0f+raw[s*H+i];
            want[s*H+i]=(double)h[s*H+i]*r*(double)folded;mag[s*H+i]=fabs(want[s*H+i]);
        }
    }
}
static void gr_ref_silu(const float *d,size_t R,size_t S,double *want,double *mag) {
    for(size_t r=0;r<R;++r) { double v=(double)d[r]/(double)S;want[r]=v*gr_sigmoid(v);mag[r]=fabs(want[r]); }
}
static void gr_ref_mix(const float *u,const float *n,size_t H,size_t S,double *want,double *mag) {
    for(size_t i=0;i<H;++i) {
        double sum=0.0,abs_sum=0.0;
        for(size_t s=0;s<S;++s) { double term=gr_sigmoid((double)u[s*H+i])*(double)n[s*H+i];sum+=term;abs_sum+=fabs(term); }
        want[i]=sum/(double)S;mag[i]=abs_sum/(double)S;
    }
}
static void gr_ref_write(const float *h,const float *y,const float *j,size_t H,size_t S,double *want,double *mag) {
    for(size_t s=0;s<S;++s) {
        double gate=2.0*gr_sigmoid((double)j[s]/(double)S);
        for(size_t i=0;i<H;++i) {
            double add=(double)y[i]*gate;
            want[s*H+i]=(double)h[s*H+i]+add;mag[s*H+i]=fabs((double)h[s*H+i])+fabs(add);
        }
    }
}
/* The dnn-activations envelope (3e-6 absolute plus 3e-6 relative), with the relative part taken on mag. */
static int gr_equal(float got,double want,double mag) {
    return isfinite(got) && fabs((double)got-want)<=0.000003+0.000003*mag;
}
#endif
