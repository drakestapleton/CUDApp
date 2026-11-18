#!/bin/bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Break the ERC1 tool on purpose, once per check, and require that the test suite then FAILS.
#   bash tests/coder/mutants.sh OMC [WORKDIR]
# Each mutant is a one-line sed edit of om/coder/erc.om (a copy; the repository file is not touched).
# The baseline must PASS first. Ends "ERC1 MUTANTS PASS n of n caught" (exit 0) or "... FAIL ..." (exit 1).
export LC_ALL=C
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OMC=${1:?usage: mutants.sh OMC [WORKDIR]}
W=${2:-$(mktemp -d)}
mkdir -p "$W"
SRC=$ROOT/om/coder/erc.om

# Every suite run has a wall-clock limit (MUTANT_TIMEOUT seconds): a mutant that makes the decoder loop is
# reported as MUTANT-HUNG and counts as not caught. MUTANT_FUZZ_N sets the random-damage count per run.
TMO=${MUTANT_TIMEOUT:-900}
QUICK=1 FUZZ_N=${MUTANT_FUZZ_N:-300} timeout "$TMO" bash "$HERE/synthetic.sh" "$OMC" "$W/base" > "$W/base.log" 2>&1 || { echo "ERC1 MUTANTS FAIL: the unmodified tool does not pass (or ran over ${TMO}s)"; tail -5 "$W/base.log"; exit 1; }
echo "baseline: $(tail -1 "$W/base.log")"

# name|sed expression
MUTANTS=(
'final-state check removed|s/^ret 12$/ret 0/'
'leftover-bytes check removed|s/^ret 11$/ret 0/'
'stream-exhausted check removed|s/^ret 10$/ret 0/'
'state range checks removed|s/^ret 9$/ret 0/'
'header CRC compare removed|s/^ret 6$/ret 0/'
'frequency-sum check removed|s/^ret 7$/ret 0/'
'offset checks removed|s/^ret 8$/ret 0/'
'total-length check removed|s/^ret 5$/ret 0/'
'row CRC-16 compare removed|s/^if ne crc16img a b ld16 add get CF 12 mul 2 r$/if ne a a/'
'matrix CRC-32 compare removed|s/^if ne xor crc 4294967295 get CF 4$/if ne crc crc/'
'encoder renormalisation bound wrong|s/^xm = shl f 17$/xm = shl f 16/'
'decoder drops the slot bias|s/^x = add mul get FR and en 255 shr x 14 shr en 8$/x = add mul get FR and en 255 shr x 14 0/'
'encoder uses another cumulative frequency|s/^x = add add shl div x f 14 rem x f get CM s$/x = add add shl div x f 14 rem x f get CM 0/'
'CRC-16 polynomial changed|s/xor shl h 1 4129 65535/xor shl h 1 4128 65535/'
'CRC-32 polynomial changed|s/3988292384/3988292385/'
'header CRC covers one byte less in the encoder|0,/^st32 hc xor crcimg 4294967295 0 hc 4294967295$/s//st32 hc xor crcimg 4294967295 1 hc 4294967295/'
)
caught=0
n=${#MUTANTS[@]}
for m in "${MUTANTS[@]}"; do
    name=${m%%|*}; expr=${m#*|}
    mkdir -p "$W/m"
    sed -e "$expr" "$SRC" > "$W/m/erc.om"
    if cmp -s "$SRC" "$W/m/erc.om"; then echo "MUTANT-INVALID $name: the edit changed nothing"; continue; fi
    # The largest ordinary fixture is below 2 MiB. Contain deliberately broken
    # implementations and stop after the first recorded test assertion fails.
    ERC_SRC="$W/m/erc.om" ERC_MUTANT_FIRST_FAILURE=1 QUICK=1 FUZZ_N=${MUTANT_FUZZ_N:-300} \
        timeout "$TMO" prlimit --fsize=33554432:33554432 --core=0:0 -- \
        bash "$HERE/synthetic.sh" "$OMC" "$W/m" > "$W/m.log" 2>&1
    rc=$?
    if [ "$rc" = 42 ] && grep -q '^ERC1 MUTATION WITNESS:' "$W/m.log" &&
        ! grep -Eq 'File size limit exceeded|Killed|Segmentation fault' "$W/m.log"; then
        echo "MUTANT-CAUGHT $name: $(tail -1 "$W/m.log")"
        caught=$((caught + 1))
    elif [ "$rc" = 0 ]; then
        echo "MUTANT-SURVIVED $name"
    else
        echo "MUTANT-INCONCLUSIVE $name: exit $rc without an ordinary assertion witness"
    fi
done
if [ "$caught" = "$n" ]; then echo "ERC1 MUTANTS PASS $caught of $n caught"; exit 0; fi
echo "ERC1 MUTANTS FAIL $caught of $n caught"
exit 1
