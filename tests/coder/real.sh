#!/bin/bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# ERC1 on real routed-expert matrices of the Qwen3.8-Flash-Next FP8 checkpoint (host only, no GPU).
#   bash tests/coder/real.sh OMC OUTDIR [CHECKPOINT_DIR]
# Reads only shard files that have no .aria2 file beside them. Writes OUTDIR/matrices.tsv (one row per
# matrix: tensor, shard, offsets, SHA-256 of the bytes read, sizes), OUTDIR/summary.txt and the log
# on stdout. Needs gcc for the measurement prototype rowrans.c (a read-only reference, never part of ERC1).
# Ends "ERC1 REAL PASS n checks" and exit 0, or "ERC1 REAL FAIL" and exit 1.
export LC_ALL=C
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
. "$HERE/lib.sh"
OMC=${1:?usage: real.sh OMC OUTDIR [CHECKPOINT_DIR]}
OUT=${2:?usage: real.sh OMC OUTDIR [CHECKPOINT_DIR]}
CK=${3:-$HOME/models/qwen3.8-flash-next-fp8-7fb48d70}
RSRC=${ROWRANS_SRC:-$HOME/work/lanes/flash-next/cudapp/evidence/FLASH-NEXT-WEIGHT-WASTE-20261118/rowrans.c}
NLAYERS=${NLAYERS:-6}
EXPERTS=${EXPERTS:-"7 311"}
mkdir -p "$OUT"
W=$OUT/work
mkdir -p "$W"
ERC=$W/erc
build "$OMC" "$ROOT/om/coder/erc.om" "$ERC" || { echo "ERC1 REAL FAIL: compile"; exit 1; }
gcc -O2 -o "$W/rowrans" "$RSRC" || { echo "ERC1 REAL FAIL: reference build"; exit 1; }
echo "erc sha256 $(sha256sum "$ERC" | cut -d' ' -f1)"
echo "rowrans.c sha256 $(sha256sum "$RSRC" | cut -d' ' -f1)"

# ---------------------------------------------------------------- inventory of complete shards
INV=$OUT/inventory.tsv
: > "$INV"
shards_seen=0
for f in "$CK"/model-*.safetensors; do
    [ -e "$f.aria2" ] && continue
    shards_seen=$((shards_seen + 1))
    n=$(od -An -t u8 -N8 "$f" | tr -d ' ')
    head -c $((8 + n)) "$f" | tail -c "$n" | jq -r --arg f "$(basename "$f")" --argjson base $((8 + n)) '
        to_entries[] | select(.key != "__metadata__")
        | select(.key | test("^model\\.language_model\\.layers\\.[0-9]+\\.mlp\\.experts\\.[0-9]+\\.(gate|up|down)_proj\\.weight$"))
        | select(.value.dtype == "F8_E4M3")
        | .key as $k | ($k | capture("layers\\.(?<l>[0-9]+)\\.mlp\\.experts\\.(?<e>[0-9]+)\\.(?<t>[a-z]+)_proj") ) as $c
        | [$f, $k, $c.l, $c.e, $c.t, (.value.shape | map(tostring) | join("x")), ($base + .value.data_offsets[0]), (.value.data_offsets[1] - .value.data_offsets[0])] | @tsv' >> "$INV"
done
echo "complete shards read: $shards_seen; expert weight tensors listed: $(wc -l < "$INV")"

inv_line() { grep -P "^[^\t]*\t[^\t]*\t$1\t$2\t$3\t" "$INV"; }
# layers where every kind exists for every chosen expert
layers=$(cut -f3 "$INV" | sort -n -u)
good=""
for l in $layers; do
    all=1
    for e in $EXPERTS; do for t in gate up down; do
        inv_line "$l" "$e" "$t" > /dev/null || all=0
    done; done
    [ "$all" = 1 ] && good="$good $l"
done
set -- $good
m=$#
echo "layers with all three kinds for experts {$EXPERTS}: $good"
[ "$m" -ge 4 ] || { echo "ERC1 REAL FAIL: fewer than 4 usable layers"; exit 1; }
chosen=""
i=0
while [ "$i" -lt "$NLAYERS" ]; do
    idx=$((i * (m - 1) / (NLAYERS - 1) + 1))
    chosen="$chosen ${!idx}"
    i=$((i + 1))
done
chosen=$(echo $chosen | tr ' ' '\n' | sort -n -u | tr '\n' ' ')
echo "chosen layers: $chosen"

printf 'tensor\tshard\trows\tcols\tfile_offset\tbytes\tsha256\terc_coded\tc_prototype_coded\terc_minus_c\tpacked_ratio\n' > "$OUT/matrices.tsv"
tot_raw=0; tot_erc=0; tot_c=0; nmat=0
kinds_seen=""; layers_seen=""
first_gate=""; first_down=""
for l in $chosen; do for e in $EXPERTS; do for t in gate up down; do
    line=$(inv_line "$l" "$e" "$t")
    shard=$(echo "$line" | cut -f1); name=$(echo "$line" | cut -f2); shape=$(echo "$line" | cut -f6)
    off=$(echo "$line" | cut -f7); len=$(echo "$line" | cut -f8)
    r=${shape%x*}; c=${shape#*x}
    [ $((r * c)) = "$len" ] || { bad "$name: shape $shape does not match $len bytes"; continue; }
    raw=$W/m.raw
    dd if="$CK/$shard" of="$raw" bs=1M iflag=skip_bytes,count_bytes skip="$off" count="$len" 2> /dev/null
    sha=$(sha256sum "$raw" | cut -d' ' -f1)
    "$ERC" encode "$raw" 0 "$r" "$c" "$W/m.erc" > "$W/m.enc.out" || { bad "$name: encode"; continue; }
    "$ERC" encode "$CK/$shard" "$off" "$r" "$c" "$W/m2.erc" > /dev/null || { bad "$name: encode from the shard offset"; continue; }
    cmp -s "$W/m.erc" "$W/m2.erc" || bad "$name: encode from the shard offset differs from encode of the extracted bytes"
    "$ERC" decode "$W/m.erc" "$W/m.dec" > /dev/null || { bad "$name: decode"; continue; }
    if cmp -s "$raw" "$W/m.dec"; then ok "$name: ${r}x${c} decode is byte-identical (sha256 $sha)"; else bad "$name: decode differs"; fi
    ez=$(stat -c %s "$W/m.erc")
    cz=$("$W/rowrans" "$raw" "$r" "$c" | cut -d' ' -f2)
    check "$name: ERC1 bytes = prototype bytes + 40 + 2 * rows (the streams and table are the same size; $ez vs $cz)" [ "$((ez - cz))" = "$((40 + 2 * r))" ]
    # a spread of rows alone, against the raw bytes
    okrows=1
    for row in 0 $((r - 1)) $((r / 3)) $((r * 2 / 3)) $((r / 2 + 1)); do
        "$ERC" decode-row "$W/m.erc" "$row" "$W/row.out" && dd if="$raw" of="$W/row.ref" bs="$c" skip="$row" count=1 2> /dev/null && cmp -s "$W/row.out" "$W/row.ref" || okrows=0
    done
    [ "$okrows" = 1 ] || bad "$name: a row decoded alone differs"
    ratio=$(aien-calc eval --no-store "$ez/$len" | sed -n 's/^decimal  *\([0-9.]*\).*/\1/p')
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$shard" "$r" "$c" "$off" "$len" "$sha" "$ez" "$cz" "$((ez - cz))" "$ratio" >> "$OUT/matrices.tsv"
    tot_raw=$((tot_raw + len)); tot_erc=$((tot_erc + ez)); tot_c=$((tot_c + cz)); nmat=$((nmat + 1))
    kinds_seen="$kinds_seen $t"; layers_seen="$layers_seen $l"
    [ "$t" = gate ] && [ -z "$first_gate" ] && first_gate="$off $shard $r $c $name"
    [ "$t" = down ] && [ -z "$first_down" ] && first_down="$off $shard $r $c $name"
done; done; done
check "at least 30 matrices ($nmat)" [ "$nmat" -ge 30 ]
check "at least 4 layers ($(echo $layers_seen | tr ' ' '\n' | sort -u | wc -l))" [ "$(echo $layers_seen | tr ' ' '\n' | sort -u | wc -l)" -ge 4 ]
check "all three kinds ($(echo $kinds_seen | tr ' ' '\n' | sort -u | tr '\n' ' '))" [ "$(echo $kinds_seen | tr ' ' '\n' | sort -u | wc -l)" = 3 ]

# ---------------------------------------------------------------- rows are independent, on real matrices
for spec in "$first_gate" "$first_down"; do
    set -- $spec
    off=$1; shard=$2; r=$3; c=$4; name=$5
    dd if="$CK/$shard" of="$W/ind.raw" bs=1M iflag=skip_bytes,count_bytes skip="$off" count=$((r * c)) 2> /dev/null
    "$ERC" encode "$W/ind.raw" 0 "$r" "$c" "$W/ind.erc" > /dev/null
    mkdir -p "$W/ord"; rm -f "$W/ord"/*
    for row in $(seq 0 $((r - 1)) | shuf --random-source=<(prng realord 1000000)); do
        "$ERC" decode-row "$W/ind.erc" "$row" "$W/ord/$(printf %05d "$row")" || bad "$name: row $row"
    done
    cat "$W/ord"/* > "$W/ind.joined"
    check "$name: all $r rows decoded one process each in shuffled order equal the raw matrix" cmp -s "$W/ind.joined" "$W/ind.raw"
done

# ---------------------------------------------------------------- negative controls on real matrices
for t in gate up down; do
    line=$(inv_line "${chosen%% *}" "${EXPERTS%% *}" "$t")
    shard=$(echo "$line" | cut -f1); name=$(echo "$line" | cut -f2); shape=$(echo "$line" | cut -f6)
    off=$(echo "$line" | cut -f7); r=${shape%x*}; c=${shape#*x}
    "$ERC" encode "$CK/$shard" "$off" "$r" "$c" "$W/n.erc" > /dev/null
    K=$((r / 2)); ks=$(row_start "$W/n.erc" $K); ke=$(row_end "$W/n.erc" $K)
    cp "$W/n.erc" "$W/n1.erc"; flipbit "$W/n1.erc" $(((ks + ke) / 2)) 4
    refuses "$name: stream bit flip" ROWCRC $K "$ERC" decode "$W/n1.erc" "$W/x.out"
    cp "$W/n.erc" "$W/n2.erc"; flipbit "$W/n2.erc" $((32 + 2 * 40 + 1)) 1
    refuses "$name: frequency table bit flip" HDRCRC - "$ERC" decode "$W/n2.erc" "$W/x.out"
    cp "$W/n.erc" "$W/n3.erc"; flipbit "$W/n3.erc" $((544 + 4 * K)) 6
    refuses "$name: row offset bit flip" HDRCRC - "$ERC" decode "$W/n3.erc" "$W/x.out"
    sz=$(stat -c %s "$W/n.erc"); head -c $((sz - 100)) "$W/n.erc" > "$W/n4.erc"
    refuses "$name: truncated by 100 bytes" LENGTH - "$ERC" decode "$W/n4.erc" "$W/x.out"
done

# ---------------------------------------------------------------- flip scan on real rows
echo "$first_gate" | { read off shard r c name; "$ERC" encode "$CK/$shard" "$off" 8 "$c" "$W/fg.erc" > /dev/null; }
fsg=$("$ERC" flipscan "$W/fg.erc"); echo "flipscan real gate rows (8 x 2560): $fsg"
echo "$first_down" | { read off shard r c name; "$ERC" encode "$CK/$shard" "$off" 32 "$c" "$W/fd.erc" > /dev/null; }
fsd=$("$ERC" flipscan "$W/fd.erc"); echo "flipscan real down rows (32 x 640): $fsd"
printf 'gate 8x2560: %s\ndown 32x640: %s\n' "$fsg" "$fsd" > "$OUT/flipscan-real.txt"
for fs in "$fsg" "$fsd"; do
    check "flipscan real rows: checked_undetected=0" [ "$(echo "$fs" | sed 's/.*checked_undetected=\([0-9]*\).*/\1/')" = 0 ]
done

# ---------------------------------------------------------------- totals (aien-calc)
{
    echo "matrices $nmat"
    echo "raw_bytes $tot_raw"
    echo "erc_coded_bytes $tot_erc"
    echo "c_prototype_coded_bytes $tot_c"
    echo "erc_minus_c_bytes $((tot_erc - tot_c))"
    echo "chosen_layers $chosen"
    echo "experts $EXPERTS"
} > "$OUT/summary.txt"
for q in "$tot_erc/$tot_raw" "$tot_c/$tot_raw" "($tot_erc-$tot_c)/$tot_c*100"; do
    echo "aien-calc eval $q" >> "$OUT/summary.txt"
    aien-calc eval "$q" >> "$OUT/summary.txt" 2>&1
done
cat "$OUT/summary.txt"
rm -rf "$W/ord" "$W"/*.raw "$W"/*.dec "$W"/*.joined "$W"/*.erc "$W"/*.out

if [ "$FAIL" = 0 ]; then echo "ERC1 REAL PASS $PASS checks"; exit 0; fi
echo "ERC1 REAL FAIL $FAIL of $((PASS + FAIL)) checks"
exit 1
