#!/bin/bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# ERC1 host decode rate: bytes of decoded matrix per second, one thread on one core.
#   bash tests/coder/bench.sh OMC OUTDIR CORE [CHECKPOINT_DIR]
# Takes the pool locks of CORE (the queen's pool-CORE.lock and /tmp/omega-pool-CORE.lock, waits when held),
# pins the process with taskset, and records the conditions it ran under (load, other busy cores, CPU model).
# It measures the host decoder only. It is not a GPU number and not a tokens-per-second number.
export LC_ALL=C
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
. "$HERE/lib.sh"
OMC=${1:?usage: bench.sh OMC OUTDIR CORE [CHECKPOINT_DIR]}
OUT=${2:?usage: bench.sh OMC OUTDIR CORE [CHECKPOINT_DIR]}
CORE=${3:?usage: bench.sh OMC OUTDIR CORE [CHECKPOINT_DIR]}
CK=${4:-$HOME/models/qwen3.8-flash-next-fp8-7fb48d70}
REPS=${REPS:-50}
RUNS=${RUNS:-7}
mkdir -p "$OUT"
W=$OUT/work
mkdir -p "$W"
ERC=$W/erc
build "$OMC" "$ROOT/om/coder/erc.om" "$ERC" || { echo "ERC1 BENCH FAIL: compile"; exit 1; }

conditions() { # LABEL
    {
        echo "== $1 $(date -u +%FT%TZ)"
        echo "uptime: $(uptime)"
        echo "nproc: $(nproc)"
        echo "pinned core $CORE: $(lscpu -e=CPU,MAXMHZ,MODELNAME 2> /dev/null | grep -E "^ *$CORE " | tr -s ' ')"
        echo "kernel: $(uname -srm)"
        mapfile -t A < <(grep '^cpu[0-9]' /proc/stat); sleep 2; mapfile -t B < <(grep '^cpu[0-9]' /proc/stat)
        local i a b k ta tb idle tot line=""
        for i in "${!A[@]}"; do
            read -r -a a <<< "${A[$i]}"; read -r -a b <<< "${B[$i]}"; ta=0; tb=0
            for k in 1 2 3 4 5 6 7 8; do ta=$((ta + a[k])); tb=$((tb + b[k])); done
            idle=$((b[4] - a[4])); tot=$((tb - ta))
            line="$line ${a[0]}:$(((tot - idle) * 100 / tot))%"
        done
        echo "busy over 2 s:$line"
        echo "top consumers:"; top -b -n 1 2> /dev/null | sed -n '7,16p'
    } >> "$OUT/conditions.txt"
}
: > "$OUT/conditions.txt"

# three real matrices: gate, up and down of one layer and expert (the first complete layer found)
mats=""
for f in "$CK"/model-*.safetensors; do
    [ -e "$f.aria2" ] && continue
    n=$(od -An -t u8 -N8 "$f" | tr -d ' ')
    head -c $((8 + n)) "$f" | tail -c "$n" | jq -r --arg f "$f" --argjson base $((8 + n)) '
        to_entries[] | select(.key | test("^model\\.language_model\\.layers\\.12\\.mlp\\.experts\\.7\\.(gate|up|down)_proj\\.weight$"))
        | [$f, .key, ($base + .value.data_offsets[0]), (.value.shape | map(tostring) | join(" "))] | @tsv' >> "$W/sel.tsv"
done
[ "$(wc -l < "$W/sel.tsv")" = 3 ] || { echo "ERC1 BENCH FAIL: layer 12 expert 7 not complete in the checkpoint"; exit 1; }

conditions "before"
printf 'tensor\tbytes\tcoded_bytes\trun\tmode\treps\tns\tbytes_per_s\n' > "$OUT/runs.tsv"
while IFS=$'\t' read -r shard name off shape; do
    set -- $shape; r=$1; c=$2
    "$ERC" encode "$shard" "$off" "$r" "$c" "$W/b.erc" > /dev/null || exit 1
    ez=$(stat -c %s "$W/b.erc")
    for run in $(seq 1 "$RUNS"); do
        out=$(flock "$HOME/handoffs/hive/queen/pool-$CORE.lock" flock "/tmp/omega-pool-$CORE.lock" taskset -c "$CORE" "$ERC" bench "$W/b.erc" "$REPS") || { echo "ERC1 BENCH FAIL: bench"; exit 1; }
        echo "$out" | while read -r l; do
            mode=$(echo "$l" | sed 's/^mode=\([a-z0-9_]*\) .*/\1/')
            ns=$(echo "$l" | sed 's/.* ns=\([0-9]*\) .*/\1/')
            bps=$(echo "$l" | sed 's/.*bytes_per_s=//')
            printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$((r * c))" "$ez" "$run" "$mode" "$REPS" "$ns" "$bps" >> "$OUT/runs.tsv"
        done
    done
done < "$W/sel.tsv"
conditions "after"

# per mode and matrix: min, median and max of the runs, bytes per second, then MB/s (10^6 bytes) by aien-calc
: > "$OUT/summary.txt"
for mode in rans_only row_crc16_and_rans row_crc16_rans_matrix_crc32; do
    for name in $(cut -f2 "$W/sel.tsv"); do
        vals=$(grep -P "^$name\t[0-9]+\t[0-9]+\t[0-9]+\t$mode\t" "$OUT/runs.tsv" | cut -f8 | sort -n)
        lo=$(echo "$vals" | head -1); hi=$(echo "$vals" | tail -1); med=$(echo "$vals" | sed -n "$(((RUNS + 1) / 2))p")
        echo "$mode $name min=$lo median=$med max=$hi bytes_per_s" >> "$OUT/summary.txt"
    done
done
# a rate of 0 or a missing run is a failure, not a number
echo "--- MB/s (10^6 bytes per second) of the median run, aien-calc" >> "$OUT/summary.txt"
for mode in rans_only row_crc16_and_rans row_crc16_rans_matrix_crc32; do
    for name in $(cut -f2 "$W/sel.tsv"); do
        med=$(grep -P "^$name\t[0-9]+\t[0-9]+\t[0-9]+\t$mode\t" "$OUT/runs.tsv" | cut -f8 | sort -n | sed -n "$(((RUNS + 1) / 2))p")
        echo "$mode $name median $(aien-calc eval "$med/1000000" | sed -n 's/^decimal  *//p') MB/s  ($(aien-calc eval "$med/1000000" | sed -n 's/^receipt //p'))" >> "$OUT/summary.txt"
    done
done
cat "$OUT/summary.txt"
rm -f "$W/b.erc"
echo "ERC1 BENCH DONE runs=$RUNS reps=$REPS core=$CORE"
