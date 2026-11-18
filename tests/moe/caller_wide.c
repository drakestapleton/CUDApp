/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception */
/* Native ABI caller for the _wide MoE host units (Qwen3.8-Flash-Next: 512 experts,
 * 10 routed picks + shared = 11 contributions, hidden 2560, intermediate 640).
 * Oracles: the unchanged legacy units at the Qwen3.6-35B shape, an independent
 * C stable sort below, and the Omega rank verifier moe_verify_wide.om.
 * Test logic only, not production. No GPU library or device node is opened. */
#include "cudapp_native.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
#define CANARY UINT64_C(0x5a5a5a5a5a5a5a5a)
enum { IDS = 1280, WORK = 12672, SEG = 2052, MAPS = 2832, YB = 1416, DIRS = 1026, MAPW = 11328, SEGW = 16416 };
/* Wide planner state. */
static uint64_t cfg[8], meta[8], ids[IDS], work[WORK], seg[SEG], maps[MAPS], dirs[DIRS];
static uint8_t mapwire[MAPW], segwire[SEGW], idwire[IDS * 4];
/* Legacy planner state (the oracle at the 35B shape). */
static uint64_t lcfg[8], lmeta[8], lids[1024], lwork[10368], lseg[1028], lmaps[2320], ldirs[514];
static uint8_t lmapwire[9280], lsegwire[8224];
/* Independent reference. */
static uint64_t rwork[WORK], rseg[SEG], rmaps[MAPS], rmeta[8];
static uint32_t order[1408];
static uint64_t req[16];
static uint32_t words[16], lwords[16];
static uint64_t wcfg[8], wout[1024], wmeta[4], lwout[1024], lwmeta[4];
static unsigned planned, refused;

static uint64_t plan(void) {
    uint64_t r = 99;
    CHECK(omega_moe_plan_wide(&r,cfg,8,ids,IDS,work,WORK,seg,SEG,maps,MAPS,meta,8)==0);
    return r;
}
static uint64_t verify(void) {
    uint64_t r = 99;
    CHECK(omega_moe_verify_wide(&r,cfg,8,ids,IDS,work,WORK,seg,SEG,maps,MAPS,meta,8)==0);
    return r;
}
static void setup(uint32_t n, uint32_t slots, uint32_t experts) {
    uint64_t c[8] = {2,n,slots,experts,experts,1408,513,1416}; memcpy(cfg,c,sizeof c);
    memset(ids,0,sizeof ids); memset(work,0x5a,sizeof work); memset(seg,0x5a,sizeof seg);
    memset(maps,0x5a,sizeof maps); memset(meta,0x5a,sizeof meta);
}
/* Independent oracle: insertion sort (stable) of contribution rows by expert.
 * Row order before sorting: routed rows i = t*slots+s (absent skipped), then shared t. */
static void reference(void) {
    uint32_t n = (uint32_t)cfg[1], slots = (uint32_t)cfg[2], experts = (uint32_t)cfg[3], nw = 0, nr = 0;
    for (uint32_t i = 0; i < n * slots; i++) if (ids[i] != UINT32_MAX) order[nw++] = i, nr++;
    for (uint32_t t = 0; t < n; t++) order[nw++] = n * slots + t;
#define EXPERT(x) ((x) < n * slots ? (uint32_t)ids[x] : experts)
    for (uint32_t j = 1; j < nw; j++) {
        uint32_t x = order[j], k = j;
        while (k > 0 && EXPERT(order[k - 1]) > EXPERT(x)) { order[k] = order[k - 1]; k--; }
        order[k] = x;
    }
    uint32_t ns = 0;
    for (uint32_t p = 0; p < nw; p++) {
        uint32_t e = EXPERT(order[p]);
        if (p == 0 || EXPERT(order[p - 1]) != e) {
            uint32_t c = 0;
            while (p + c < nw && EXPERT(order[p + c]) == e) c++;
            rseg[ns * 4] = e; rseg[ns * 4 + 1] = p; rseg[ns * 4 + 2] = c; rseg[ns * 4 + 3] = e == experts;
            ns++;
        }
    }
    for (uint32_t p = 0, z = 0; p < nw; p++) {
        uint32_t x = order[p], e = EXPERT(x), t, s;
        if (x < n * slots) { t = x / slots; s = x % slots; } else { t = x - n * slots; s = slots; }
        while (rseg[z * 4] != e) z++;
        uint64_t rec[9] = {e,t,t,s,s,rseg[z * 4 + 1],rseg[z * 4 + 2],(uint64_t)t * (slots + 1) + s,s};
        memcpy(rwork + p * 9, rec, sizeof rec);
        rmaps[p] = t; rmaps[YB + p] = (uint64_t)t * (slots + 1) + s;
    }
#undef EXPERT
    for (uint32_t k = 0; k < 8; k++) rmaps[nw + k] = rmaps[YB + nw + k] = 0;
    uint64_t m[8] = {nw,ns,nr,n,2,0,0,0}; memcpy(rmeta,m,sizeof m);
}
/* Planner output equals the reference exactly and every unused word keeps its canary. */
static void compare_reference(void) {
    reference();
    uint32_t nw = (uint32_t)rmeta[0], ns = (uint32_t)rmeta[1];
    CHECK(!memcmp(meta,rmeta,sizeof meta));
    CHECK(!memcmp(work,rwork,nw * 9 * sizeof *work));
    for (uint32_t j = nw * 9; j < WORK; j++) CHECK(work[j]==CANARY);
    CHECK(!memcmp(seg,rseg,ns * 4 * sizeof *seg));
    for (uint32_t j = ns * 4; j < SEG; j++) CHECK(seg[j]==CANARY);
    for (uint32_t z = 0; z < 2; z++) {
        CHECK(!memcmp(maps + z * YB,rmaps + z * YB,(nw + 8) * sizeof *maps));
        for (uint32_t j = z * YB + nw + 8; j < (z + 1) * YB; j++) CHECK(maps[j]==CANARY);
    }
}
static void fill_dirs(void) {
    for (uint32_t j = 0; j < 513; j++) { dirs[j*2] = (uint64_t)j*256+4096; dirs[j*2+1] = dirs[j*2]+128; }
}
/* Byte-exact serializers against the reference words, with untouched canaries. */
static void wires(void) {
    uint64_t r = 99;
    uint32_t nw = (uint32_t)meta[0], ns = (uint32_t)meta[1];
    memset(mapwire,0x5a,sizeof mapwire); memset(segwire,0x5a,sizeof segwire); fill_dirs();
    CHECK(omega_moe_maps32_wide(&r,meta,8,maps,MAPS,mapwire,MAPW)==0 && r==0);
    for (uint32_t z = 0; z < 2; z++) {
        for (uint32_t j = 0; j < nw + 8; j++) {
            uint32_t v; memcpy(&v,mapwire + (z * YB + j) * 4,4);
            CHECK(v==rmaps[z * YB + j]);
        }
        for (uint32_t b = (z * YB + nw + 8) * 4; b < (z + 1) * YB * 4; b++) CHECK(mapwire[b]==0x5a);
    }
    CHECK(omega_moe_segs32_wide(&r,seg,SEG,meta,8,dirs,DIRS,segwire,SEGW)==0 && r==0);
    for (uint32_t z = 0; z < ns; z++) {
        uint64_t addr[2], reserved; uint32_t range[2];
        memcpy(addr,segwire+z*32,16); memcpy(range,segwire+z*32+16,8); memcpy(&reserved,segwire+z*32+24,8);
        CHECK(addr[0]==(uint64_t)rseg[z*4]*256+4096 && addr[1]==addr[0]+128);
        CHECK(range[0]==rseg[z*4+1] && range[1]==rseg[z*4+2] && reserved==0);
    }
    for (uint32_t b = ns * 32; b < SEGW; b++) CHECK(segwire[b]==0x5a);
}
/* The rank verifier must reject each single-word corruption, then accept the restored plan. */
static void corrupt(void) {
    uint64_t v = work[8]; work[8] = v + 1; CHECK(verify()!=0); work[8] = v;
    uint32_t p = (uint32_t)meta[2] * 9; v = work[p]; work[p] = 0; CHECK(verify()!=0); work[p] = v;
    v = maps[YB]; maps[YB] = UINT32_MAX; CHECK(verify()!=0); maps[YB] = v;
    v = seg[2]; seg[2] = 0; CHECK(verify()!=0); seg[2] = v;
    CHECK(verify()==0);
}
static uint32_t pick(uint32_t mode, uint32_t t, uint32_t s, uint32_t slots, uint32_t experts) {
    switch (mode) {
    case 0: return 7;                                           /* all same, duplicate picks */
    case 1: return (t * slots + s) % experts;                   /* distinct where possible */
    case 2: return s % 3;                                       /* duplicate within token */
    case 3: return t % 2 ? experts - 1 : s;                     /* uneven occupancy */
    case 4: return (t * 17 + s * 13) % experts;                 /* ragged segment sizes */
    case 5: return (t + s) % 3 == 0 ? UINT32_MAX : (s % 2 ? experts - 1 : 0); /* extremes + absent */
    default: return experts - 1;                                /* last routed beside shared */
    }
}
static void dense(uint32_t n, uint32_t slots, uint32_t experts, uint32_t mode) {
    setup(n,slots,experts);
    for (uint32_t t=0;t<n;t++) for (uint32_t s=0;s<slots;s++) ids[t*slots+s]=pick(mode,t,s,slots,experts);
    CHECK(plan()==0); CHECK(verify()==0);
    compare_reference(); wires();
    if (n) corrupt();
    planned++;
}
/* (a) The 35B shape through the wide units equals the unchanged legacy units. */
static void legacy_equal(uint32_t n, uint32_t mode) {
    dense(n,8,256,mode);
    uint64_t c[8] = {1,n,8,256,256,1152,257,1160}; memcpy(lcfg,c,sizeof c);
    memset(lids,0,sizeof lids); memcpy(lids,ids,n * 8 * sizeof *ids);
    memset(lwork,0x5a,sizeof lwork); memset(lseg,0x5a,sizeof lseg); memset(lmaps,0x5a,sizeof lmaps);
    uint64_t r = 99;
    CHECK(omega_moe_plan(&r,lcfg,8,lids,1024,lwork,10368,lseg,1028,lmaps,2320,lmeta,8)==0 && r==0);
    uint32_t nw = (uint32_t)meta[0], ns = (uint32_t)meta[1];
    CHECK(lmeta[0]==meta[0] && lmeta[1]==meta[1] && lmeta[2]==meta[2] && lmeta[3]==meta[3]);
    CHECK(lmeta[4]==1 && meta[4]==2);
    CHECK(!memcmp(lwork,work,nw * 9 * sizeof *work));
    CHECK(!memcmp(lseg,seg,ns * 4 * sizeof *seg));
    CHECK(!memcmp(lmaps,maps,(nw + 8) * sizeof *maps));
    CHECK(!memcmp(lmaps + 1160,maps + YB,(nw + 8) * sizeof *maps));
    for (uint32_t j = 0; j < 257; j++) { ldirs[j*2] = dirs[j*2]; ldirs[j*2+1] = dirs[j*2+1]; }
    CHECK(omega_moe_maps32(&r,lmeta,8,lmaps,2320,lmapwire,9280)==0 && r==0);
    CHECK(!memcmp(lmapwire,mapwire,(nw + 8) * 4));
    CHECK(!memcmp(lmapwire + 1160 * 4,mapwire + YB * 4,(nw + 8) * 4));
    CHECK(omega_moe_segs32(&r,lseg,1028,lmeta,8,ldirs,514,lsegwire,8224)==0 && r==0);
    CHECK(!memcmp(lsegwire,segwire,ns * 32));
}
/* (d) Refusal: the exact code, and every output word unchanged. */
static void refusal(uint64_t expected) {
    static uint64_t w[WORK], s[SEG], p[MAPS], m[8];
    memcpy(w,work,sizeof w); memcpy(s,seg,sizeof s); memcpy(p,maps,sizeof p); memcpy(m,meta,sizeof m);
    CHECK(plan()==expected); CHECK(!memcmp(w,work,sizeof w)); CHECK(!memcmp(s,seg,sizeof s));
    CHECK(!memcmp(p,maps,sizeof p)); CHECK(!memcmp(m,meta,sizeof m));
    refused++;
}
/* Passing twin from the same run: one field away from the refusal, the plan is accepted. */
static void twin(void) {
    memset(work,0x5a,sizeof work); memset(seg,0x5a,sizeof seg); memset(maps,0x5a,sizeof maps);
    CHECK(plan()==0); CHECK(verify()==0); compare_reference();
}
#define REFUSE(n,slots,experts,mode,field,bad,good,rc) do { \
    dense(n,slots,experts,mode); cfg[field]=bad; refusal(rc); cfg[field]=good; twin(); } while (0)
static uint64_t group(void) {
    uint64_t r=99; CHECK(omega_moe_group_wide(&r,req,16,(uint8_t *)words,64)==0); return r;
}
static uint64_t lgroup(void) {
    uint64_t r=99; CHECK(omega_moe_group(&r,req,16,(uint8_t *)lwords,64)==0); return r;
}
static void group_words(uint32_t stride, uint32_t tokens) {
    for (unsigned i=0;i<7;i++) { CHECK(words[i*2]==(uint32_t)req[i]); CHECK(words[i*2+1]==(uint32_t)(req[i]>>32)); }
    CHECK(words[14]==stride && words[15]==tokens);
}
/* (g) Windows for one profile: tokens 0..128 tile exactly, rows never exceed GROUP's 128. */
static void windows(uint64_t h, uint64_t ei, uint64_t c, uint64_t take) {
    uint64_t result = 99;
    for (unsigned n=0;n<=128;n++) {
        uint64_t wc[8]={1,n,h,ei,c,512,128,0}; memcpy(wcfg,wc,sizeof wc);
        memset(wout,0x5a,sizeof wout);
        CHECK(omega_moe_windows_wide(&result,wcfg,8,wout,1024,wmeta,4)==0 && result==0);
        uint64_t first=0;
        for (unsigned z=0;z<wmeta[0];z++) {
            uint64_t *v=wout+z*8, left=n-first;
            CHECK(v[0]==first && v[1]==(left<take?left:take) && v[2]==v[1]*c && v[2]<=128);
            CHECK(v[3]==first*h*4 && v[4]==first*c*ei*2*4);
            CHECK(v[5]==first*c*ei*4 && v[6]==first*c*h*4 && v[7]==first*512);
            first+=v[1];
        }
        for (unsigned j=wmeta[0]*8;j<1024;j++) CHECK(wout[j]==CANARY);
        CHECK(first==n && wmeta[0]==(n+take-1)/take && wmeta[1]==n && wmeta[2]==n*c && wmeta[3]==1);
        if (c==9) {
            CHECK(omega_moe_windows(&result,wcfg,8,lwout,1024,lwmeta,4)==0 && result==0);
            CHECK(!memcmp(lwout,wout,wmeta[0]*8*sizeof *wout) && !memcmp(lwmeta,wmeta,sizeof wmeta));
        } else {
            /* The legacy unit refuses this profile; the wide unit is the only accepting path. */
            CHECK(omega_moe_windows(&result,wcfg,8,lwout,1024,lwmeta,4)==0 && result==1);
        }
    }
}
static void window_refusal(unsigned field, uint64_t bad, uint64_t rc) {
    uint64_t result = 99, ow[1024], om[4], save = wcfg[field];
    CHECK(omega_moe_windows_wide(&result,wcfg,8,wout,1024,wmeta,4)==0 && result==0); /* twin */
    memcpy(ow,wout,sizeof ow); memcpy(om,wmeta,sizeof om);
    wcfg[field] = bad;
    CHECK(omega_moe_windows_wide(&result,wcfg,8,wout,1024,wmeta,4)==0 && result==rc);
    CHECK(!memcmp(ow,wout,sizeof ow) && !memcmp(om,wmeta,sizeof om));
    wcfg[field] = save; refused++;
}
int main(void) {
    /* (a) 35B shape: wide == legacy, for the legacy suite's sizes and modes. */
    const uint32_t lsizes[]={0,1,2,3,7,14,15,31,127,128};
    for (unsigned j=0;j<sizeof lsizes/sizeof *lsizes;j++) for (unsigned k=0;k<5;k++) legacy_equal(lsizes[j],k);
    /* (b) Flash-Next shape: 512 experts, 10 routed picks, shared id 512. */
    const uint32_t fsizes[]={0,1,2,3,7,10,11,12,31,127,128};
    for (unsigned j=0;j<sizeof fsizes/sizeof *fsizes;j++) for (unsigned k=0;k<7;k++) dense(fsizes[j],10,512,k);
    /* Routed expert 511 and shared expert 512 stay two segments; 128 tokens fill work exactly. */
    dense(128,10,512,6);
    CHECK(meta[0]==1408 && meta[1]==2 && meta[2]==1280);
    CHECK(seg[0]==511 && seg[1]==0 && seg[2]==1280 && seg[3]==0);
    CHECK(seg[4]==512 && seg[5]==1280 && seg[6]==128 && seg[7]==1);
    /* All 512 routed experts plus shared: 513 segments, the segment capacity. */
    dense(128,10,512,1); CHECK(meta[1]==513 && seg[511*4]==511 && seg[512*4]==512 && seg[512*4+3]==1);
    /* Absent routes keep their original slots; all-absent leaves only the shared rows. */
    setup(3,10,512); for (unsigned j=0;j<30;j++) ids[j]=j%4 ? UINT32_MAX : j*17;
    CHECK(plan()==0); CHECK(verify()==0); compare_reference();
    setup(128,10,512); for (unsigned j=0;j<IDS;j++) ids[j]=UINT32_MAX;
    CHECK(plan()==0); CHECK(verify()==0); compare_reference(); CHECK(meta[0]==128 && meta[2]==0 && meta[1]==1);
    setup(5,0,512); CHECK(plan()==0); CHECK(verify()==0); CHECK(meta[0]==5 && meta[2]==0);
    /* (d) Capacity refusals (3), each with its passing twin. */
    REFUSE(128,10,512,6,5,1407,1408,3);
    REFUSE(128,10,512,6,7,1415,1416,3);
    REFUSE(128,10,512,1,6,512,513,3);
    /* Id refusals (2): the first id outside 0..511, a large u32, and a value above u32. */
    dense(1,10,512,6); ids[3]=512; refusal(2); ids[3]=511; twin();
    ids[3]=UINT32_MAX-1; refusal(2); ids[3]=0; twin();
    ids[3]=UINT64_C(4294967296); refusal(2); ids[3]=UINT32_MAX; twin();
    /* Config refusals (1). The wide unit is version 2 only. */
    REFUSE(1,10,512,6,0,1,2,1);
    REFUSE(1,10,512,6,1,129,128,1);
    REFUSE(1,10,512,6,2,11,10,1);
    REFUSE(1,10,512,6,3,0,512,1);
    dense(1,10,512,6); cfg[3]=513; cfg[4]=513; refusal(1); cfg[3]=512; cfg[4]=512; twin();
    REFUSE(1,10,512,6,4,511,512,1);
    REFUSE(1,10,512,6,5,1409,1408,1);
    REFUSE(1,10,512,6,6,514,513,1);
    REFUSE(1,10,512,6,7,1417,1416,1);
    /* The legacy unit refuses the Flash-Next config (version 2 and 10 slots / 512 experts). */
    {
        uint64_t r = 99, c[8] = {2,1,10,512,512,1152,257,1160};
        memset(lwork,0x5a,sizeof lwork);
        CHECK(omega_moe_plan(&r,c,8,lids,1024,lwork,10368,lseg,1028,lmaps,2320,lmeta,8)==0 && r==1);
        c[0]=1; CHECK(omega_moe_plan(&r,c,8,lids,1024,lwork,10368,lseg,1028,lmaps,2320,lmeta,8)==0 && r==1);
        CHECK(lwork[0]==CANARY);
    }
    /* Bad view lengths and aliased outputs are refused by the bridge before the unit runs. */
    dense(1,10,512,6); uint64_t result=77;
    CHECK(omega_moe_plan_wide(&result,cfg,8,ids,IDS,work,WORK,work,SEG,maps,MAPS,meta,8)==OMEGA_BAD_ARG);
    CHECK(result==77);
    CHECK(omega_moe_plan_wide(&result,cfg,8,ids,1024,work,WORK,seg,SEG,maps,MAPS,meta,8)==OMEGA_BAD_ARG);
    CHECK(omega_moe_plan_wide(&result,cfg,8,ids,IDS,work,10368,seg,SEG,maps,MAPS,meta,8)==OMEGA_BAD_ARG);
    CHECK(omega_moe_plan_wide(&result,cfg,8,ids,IDS,work,WORK,seg,SEG,maps,2320,meta,8)==OMEGA_BAD_ARG);
    CHECK(result==77);
    CHECK(omega_moe_plan_wide(&result,cfg,8,ids,IDS,work,WORK,seg,SEG,maps,MAPS,meta,8)==0 && result==0);
    /* (e) ids32_wide: 1280 little-endian u32 picks, then the 1281st refused, ids unchanged. */
    for (unsigned j=0;j<IDS;j++) { uint32_t v=(j*7919u)%513u; if (j==5) v=UINT32_MAX; memcpy(idwire+j*4,&v,4); }
    memset(ids,0x5a,sizeof ids);
    CHECK(omega_moe_ids32_wide(&result,idwire,IDS*4,IDS,ids,IDS)==0 && result==0);
    for (unsigned j=0;j<IDS;j++) CHECK(ids[j]==(j==5 ? UINT32_MAX : (j*7919u)%513u));
    memset(ids,0x5a,sizeof ids);
    CHECK(omega_moe_ids32_wide(&result,idwire,IDS*4,IDS+1,ids,IDS)==0 && result==1);
    for (unsigned j=0;j<IDS;j++) CHECK(ids[j]==CANARY);
    CHECK(omega_moe_ids32_wide(&result,idwire,IDS*4,3,ids,IDS)==0 && result==0);
    CHECK(ids[2]==(2*7919u)%513u && ids[3]==CANARY);
    CHECK(omega_moe_ids32_wide(&result,idwire,4096,3,ids,IDS)==OMEGA_BAD_ARG);
    /* maps32_wide refusals with twins: an out-of-u32 value (2), a work count above 1408 (1). */
    dense(128,10,512,6); wires();
    memset(mapwire,90,sizeof mapwire); maps[YB+1407]=UINT64_C(4294967296);
    CHECK(omega_moe_maps32_wide(&result,meta,8,maps,MAPS,mapwire,MAPW)==0 && result==2);
    for (unsigned j=0;j<sizeof mapwire;j++) CHECK(mapwire[j]==90);
    maps[YB+1407]=UINT32_MAX;
    CHECK(omega_moe_maps32_wide(&result,meta,8,maps,MAPS,mapwire,MAPW)==0 && result==0);
    CHECK(mapwire[(YB+1407)*4]==255 && mapwire[(YB+1407)*4+3]==255);
    dense(128,10,512,6); memset(mapwire,90,sizeof mapwire); meta[0]=1409;
    CHECK(omega_moe_maps32_wide(&result,meta,8,maps,MAPS,mapwire,MAPW)==0 && result==1);
    for (unsigned j=0;j<sizeof mapwire;j++) CHECK(mapwire[j]==90);
    meta[0]=1408; CHECK(omega_moe_maps32_wide(&result,meta,8,maps,MAPS,mapwire,MAPW)==0 && result==0);
    /* segs32_wide refusals with twins: directory (3), segment rows (2), capacities (1). */
    dense(128,10,512,1); fill_dirs();
#define SEGS_REFUSED(rc) do { memset(segwire,90,sizeof segwire); \
    CHECK(omega_moe_segs32_wide(&result,seg,SEG,meta,8,dirs,DIRS,segwire,SEGW)==0 && result==(rc)); \
    for (unsigned j=0;j<sizeof segwire;j++) { CHECK(segwire[j]==90); } refused++; } while (0)
#define SEGS_OK() do { CHECK(omega_moe_segs32_wide(&result,seg,SEG,meta,8,dirs,DIRS,segwire,SEGW)==0 && result==0); } while (0)
    dirs[1024]=0; SEGS_REFUSED(3); dirs[1024]=512*256+4096; SEGS_OK();
    dirs[1023]=4100; SEGS_REFUSED(3); dirs[1023]=511*256+4096+128; SEGS_OK();
    seg[512*4]=513; SEGS_REFUSED(2); seg[512*4]=512; SEGS_OK();
    seg[2]=UINT64_MAX; SEGS_REFUSED(2); seg[2]=3; SEGS_OK();
    meta[1]=514; SEGS_REFUSED(1); meta[1]=513; SEGS_OK();
    meta[0]=1409; SEGS_REFUSED(1); meta[0]=1408; SEGS_OK();
    /* (f) GROUP words. The 35B profile through the wide unit equals the legacy unit. */
    uint64_t q9[16]={4096,8192,12288,65536,131072,196608,262144,512,14,126,134,9,1,1,1,256};
    memcpy(req,q9,sizeof q9); CHECK(group()==0); CHECK(lgroup()==0);
    CHECK(!memcmp(words,lwords,sizeof words)); group_words(512,14);
    uint32_t before[16]; memcpy(before,words,sizeof words);
#define BAD9(field,value,rc) do { uint64_t save=req[field]; req[field]=value; memset(lwords,0,sizeof lwords); \
    CHECK(group()==rc); CHECK(lgroup()==rc); CHECK(!memcmp(before,words,sizeof words)); req[field]=save; \
    CHECK(group()==0); refused++; } while(0)
    BAD9(8,15,1); BAD9(8,0,1); BAD9(11,8,1); BAD9(15,255,1);
    BAD9(9,125,2); BAD9(10,133,2); BAD9(7,0,2); BAD9(7,513,3); BAD9(0,4097,3);
    BAD9(12,0,4); BAD9(13,2,4); BAD9(14,0,4);
    BAD9(3,4096,5); BAD9(4,65536,5); BAD9(5,65536,5); BAD9(6,196608,5);
    BAD9(0,UINT64_MAX-7,5); BAD9(3,UINT64_MAX-7,5); BAD9(7,128,2); BAD9(8,UINT64_MAX,1);
    BAD9(15,512,1); BAD9(11,11,1);
    /* Flash-Next profile: 11 contributions per token, shared id 512, tokens <= 11. */
    uint64_t q11[16]={4096,8192,12288,65536,131072,196608,262144,512,11,121,129,11,1,1,1,512};
    memcpy(req,q11,sizeof q11); CHECK(group()==0); group_words(512,11);
    CHECK(lgroup()==1); /* the legacy unit refuses the 11-contribution profile */
    memcpy(before,words,sizeof words);
#define BAD11(field,value,rc,good) do { req[field]=value; CHECK(group()==rc); \
    CHECK(!memcmp(before,words,sizeof words)); req[field]=good; CHECK(group()==0); \
    memcpy(before,words,sizeof words); refused++; } while(0)
    BAD11(8,12,1,11); BAD11(8,0,1,11); BAD11(8,UINT64_MAX,1,11);
    BAD11(11,9,1,11); BAD11(11,10,1,11); BAD11(15,256,1,512); BAD11(15,511,1,512);
    BAD11(9,120,2,121); BAD11(10,128,2,129);
    BAD11(7,0,2,512); BAD11(7,160,2,176); BAD11(7,513,3,512); BAD11(0,4097,3,4096);
    BAD11(12,0,4,1); BAD11(13,2,4,1); BAD11(14,0,4,1);
    BAD11(3,4096,5,65536); BAD11(4,65536,5,131072); BAD11(5,65536,5,196608); BAD11(6,196608,5,262144);
    BAD11(0,UINT64_MAX-7,5,4096); BAD11(3,UINT64_MAX-7,5,65536);
    /* 11-contribution extents exactly: ids (10*512+40), table (10*512+176), segments 11*11*32, maps (121+8)*4.
     * The map extent 516 is not a multiple of the 8-byte alignment, so its twin is the next aligned base 520. */
#define REGROUP() do { CHECK(group()==0); memcpy(before,words,sizeof words); } while (0)
    req[0]=300000; REGROUP(); BAD11(3,300000+5152,5,300000+5160); req[3]=65536; REGROUP();
    req[1]=400000; REGROUP(); BAD11(3,400000+5280,5,400000+5296); req[3]=65536; REGROUP();
    req[1]=8192; req[0]=4096; REGROUP();
    BAD11(4,65536+3864,5,65536+3872); req[4]=131072; REGROUP();
    BAD11(6,196608+512,5,196608+520); req[6]=262144; REGROUP();
    group_words(512,11);
    req[12]=0; req[13]=0; CHECK(group()==0); req[12]=1; req[13]=1;
    /* (g) Windows: both profiles, then refusals with twins (window_refusal runs the twin first). */
    windows(2048,512,9,14);
    windows(2560,640,11,11);
    uint64_t w11[8]={1,128,2560,640,11,512,12,0}; memcpy(wcfg,w11,sizeof w11);
    window_refusal(6,11,2);
    window_refusal(4,9,1); window_refusal(4,10,1); window_refusal(2,2048,1); window_refusal(3,512,1);
    window_refusal(0,2,1); window_refusal(1,129,1); window_refusal(5,8,1); window_refusal(5,0,1);
    window_refusal(6,129,1); window_refusal(7,1,1);
    uint64_t w9[8]={1,128,2048,512,9,512,10,0}; memcpy(wcfg,w9,sizeof w9);
    window_refusal(6,9,2); window_refusal(4,11,1); window_refusal(2,2560,1); window_refusal(3,640,1);
    printf("MOE-WIDE HOST PASS: %u plans (35B shape == legacy units; Flash-Next 512x10+shared == C reference and rank verifier), %u refusals with passing twins, GROUP 9/11, windows 14/11\n", planned, refused);
    return 0;
}
