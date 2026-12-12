#!/bin/sh
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Each mutated source must pass seeded compilation AND checked-C generation.
# Only exit 1 (wrong behavior found by the test) counts as a kill; a compiler
# refusal, a generation failure or any signal makes the run INVALID.
set -eu
ulimit -c 0
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"
: "${OMEGA_OMC:?set pinned compiler}"
: "${OMEGA_BRIDGE:?set pinned bridge}"
OUT_DIR=${OUT_DIR:-build}
CC=${CC:-cc}
mkdir -p "$OUT_DIR"
T=$(mktemp -d "$OUT_DIR/gated-residual-mutants.XXXXXX")
WRAP="-Wl,--wrap=omega_gpu_session_open -Wl,--wrap=omega_gpu_session_lock -Wl,--wrap=omega_gpu_session_unlock -Wl,--wrap=omega_gpu_session_free -Wl,--wrap=omega_gpu_session_alloc"
"$CC" -std=gnu11 -O2 -ffp-contract=off -DGR_GUARD_MUTANT -Isrc -Itests $WRAP tests/gpu_gated_residual_test.c src/omega_bw_hazard.c "$OUT_DIR/libomega_gpu.a" -lpthread -lm -o "$T/guard"
rc=0
"$T/guard" --sim > "$T/guard.log" 2>&1 || rc=$?
if [ "$rc" != 134 ]; then cat "$T/guard.log";echo "guard mutant survived rc=$rc";exit 1;fi
case $(cat "$T/guard.log") in *"GR-HOST-GUARD session_open"*) ;; *) cat "$T/guard.log";exit 1;; esac
echo 'gated-residual isolation control: PASS (compiled direct-open mutant aborts under --sim)'
count=0;by_values=0;by_refusal=0;by_hazard=0
for mutant in norm_group norm_mean norm_eps norm_stream silu_scale sigmoid sigmoid_step mix_mean mix_stream write_stream write_row write_two write_scale admit root_admit hazard; do
    mkdir -p "$T/$mutant/src" "$T/$mutant/gen"
    cp om/gated-residual/*.om "$T/$mutant/src/"
    python3 - "$T/$mutant/src" "$mutant" <<'PY'
import pathlib,sys
changes={
# HCNORM: half the warps reach the CTA sum; the mean divides by every stream's elements;
# epsilon is not added; every CTA normalizes stream 0.
'norm_group':('kernel.om','for i ulong 7','for i ulong 3'),
'norm_mean':('kernel.om','f = div f32 1.0 f32 hidden','f = div f32 1.0 f32 mul hidden streams'),
'norm_eps':('kernel.om','aa_i x m 33 aa_rg 14 18 13 20 0 0','aa_bin x m 32 14 18 13'),
'norm_stream':('kernel.om','aa_mad x m 9 1 hidden 0','aa_mad x m 9 1 0 0'),
# HCSILU without the 1/S. The shared sigmoid as 1/(1+2^-v), and as a step function.
'silu_scale':('kernel.om','gr_scale x m 10 streams','gr_scale x m 10 1'),
'sigmoid':('kernel.om','-1.442695041f32','-1.0f32'),
'sigmoid_step':('kernel.om','aa_cmp x m 11 13','aa_cmp x m 13 11'),
# HCMIX without the 1/S mean; every stream weighted by stream 0's normalized state.
'mix_mean':('kernel.om','gr_scale x m 18 streams','gr_scale x m 18 1'),
'mix_stream':('kernel.om','aa_load x m 20 6 off 0','aa_load x m 20 6 0 0'),
# HCWRITE: every stream takes stream 0's gate; every stream writes stream 0's row;
# the factor 2 is missing; the 1/S on the gate input is missing.
'write_stream':('kernel.om','aa_addr x m 7 21 4 4','aa_addr x m 7 21 0 4'),
'write_row':('kernel.om','aa_mad x m 9 21 hidden 8','aa_mad x m 9 21 0 8'),
'write_two':('kernel.om','aa_bin x m 30 16 16 16','aa_mad x m 16 16 1 AN'),
'write_scale':('kernel.om','gr_scale x m 20 streams','gr_scale x m 20 1'),
# Admission widened from multiples of 256 to multiples of 32: in the plan, then in the kernel root.
'admit':('plan.om','if or ne and h 255 0 ne get s 3 0','if or ne and h 31 0 ne get s 3 0'),
'root_admit':('kernel.om','if or or eq hidden 0 gt hidden 8192 ne and hidden 255 0','if or or eq hidden 0 gt hidden 8192 ne and hidden 31 0'),
# Scheduling only: MUFU.RSQ emitted as a fixed-latency instruction, so its reader does not wait.
# The simulator computes the same values; the static hazard check in the test must find it.
'hazard':('kernel.om','aa_i x m 41 aa_rg 14 14 AN AN 0 2','aa_i x m 41 aa_rg 14 14 AN AN 0 0'),
}
f,old,new=changes[sys.argv[2]]
p=pathlib.Path(sys.argv[1])/f
s=p.read_text();assert s.count(old)==1,(f,old,s.count(old))
p.write_text(s.replace(old,new))
PY
    OMEGA_UNITS="gated_residual=om/attn-any/emit.om,$T/$mutant/src/kernel.om gated_residual_plan=$T/$mutant/src/plan.om" OMEGA_UNITS_DEST="$T/$mutant/gen" sh om/units.sh > "$T/$mutant/generate.log" 2>&1 || { cat "$T/$mutant/generate.log"; echo "gated-residual mutant INVALID (generation failed): $mutant"; exit 1; }
    "$CC" -std=gnu11 -O2 -ffp-contract=off -Isrc -Itests $WRAP tests/gpu_gated_residual_test.c src/omega_bw_hazard.c "$T/$mutant/gen/cudapp_om_gated_residual.c" "$T/$mutant/gen/cudapp_om_gated_residual_plan.c" "$OUT_DIR/libomega_gpu.a" -lpthread -lm -o "$T/$mutant/test"
    rc=0
    "$T/$mutant/test" --quick > "$T/$mutant/test.log" 2>&1 || rc=$?
    if [ "$rc" != 1 ]; then
        echo "gated-residual mutant INVALID/SURVIVED: $mutant rc=$rc"
        cat "$T/$mutant/test.log";exit 1
    fi
    case $(tail -n 1 "$T/$mutant/test.log") in "gated-residual host+warp-sim: FAIL ("*) ;; *) echo "gated-residual mutant INVALID (no test verdict): $mutant";cat "$T/$mutant/test.log";exit 1;; esac
    # The kill must come from the expected kind of check, and from no other.
    values=0;grep -q ' got=' "$T/$mutant/test.log" && values=1
    static=0;grep -q 'hazard check rc=0 findings=[1-9]' "$T/$mutant/test.log" && static=1
    other=0;grep -q 'simulator run\|hazard check rc=[^0]' "$T/$mutant/test.log" && other=1
    case $mutant in
        admit|root_admit) want=000;how='refusal checks';by_refusal=$((by_refusal+1));;
        hazard) want=010;how='static hazard check, values unchanged';by_hazard=$((by_hazard+1));;
        *) want=100;how='wrong values';by_values=$((by_values+1));;
    esac
    if [ "$values$static$other" != "$want" ]; then
        echo "gated-residual mutant INVALID (killed by the wrong check $values$static$other): $mutant"
        cat "$T/$mutant/test.log";exit 1
    fi
    echo "gated-residual mutant KILLED after seeded compile: $mutant ($how, $(grep -c '^gated-residual line' "$T/$mutant/test.log") failed checks)"
    count=$((count+1))
done
echo "gated-residual mutation evidence: $T"
echo "gated-residual source mutants: PASS ($count compiled, $count killed by the test: $by_values by wrong values, $by_refusal by refusal checks, $by_hazard by the hazard check)"
