# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# Shared helpers for the ERC1 tests. Sourced by synthetic.sh, real.sh and mutants.sh.
# Needs: bash, od, dd, head, cmp, gzip, openssl, sha256sum, shuf. No other language.

PASS=0
FAIL=0
ok() { PASS=$((PASS + 1)); echo "PASS $*"; }
bad() {
    FAIL=$((FAIL + 1))
    echo "FAIL $*"
    if [ "${ERC_MUTANT_FIRST_FAILURE:-0}" = 1 ]; then
        echo "ERC1 MUTATION WITNESS: $*"
        exit 42
    fi
}
# check NAME CMD...  passes when CMD exits 0
check() { local n=$1; shift; if "$@"; then ok "$n"; else bad "$n"; fi; }

# prng SEED BYTES: deterministic bytes (AES-256-CTR keystream of zeros).
prng() { head -c "$2" /dev/zero | openssl enc -aes-256-ctr -pass "pass:$1" -pbkdf2 -nosalt 2>/dev/null; }

# pin_check OMC: the compiler must be the one the repository PIN names (the omc-sha256 line), else exit 3.
pin_check() {
    local want got
    want=$(sed -n 's/^omc-sha256 \([0-9a-f]\{64\}\)$/\1/p' "$ROOT/PIN")
    got=$(sha256sum < "$1" | cut -d' ' -f1)
    if [ -z "$want" ] || [ "$want" != "$got" ]; then
        echo "NOT_RUN: the compiler $1 has sha256 $got, PIN names $want"
        exit 3
    fi
}
# build OMC SRC OUT: compile the unit with the compiler the PIN names.
build() { pin_check "$1" && "$1" < "$2" > "$3" && chmod +x "$3"; }

u32at() { od -An -tu4 -j "$2" -N4 "$1" | tr -d ' '; }
u8at() { od -An -tu1 -j "$2" -N1 "$1" | tr -d ' '; }

# flipbit FILE BYTE BIT: flip one bit in place.
flipbit() {
    local v nv
    v=$(u8at "$1" "$2")
    nv=$((v ^ (1 << $3)))
    printf "$(printf '\\x%02x' "$nv")" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null
}
# setbyte FILE BYTE VALUE
setbyte() { printf "$(printf '\\x%02x' "$3")" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null; }
# setu32 FILE BYTE VALUE: little-endian
setu32() {
    local i
    for i in 0 1 2 3; do setbyte "$1" $(($2 + i)) $((($3 >> (8 * i)) & 255)); done
}

# Layout (om/coder/FORMAT.md): rows at 8, cols at 12, offsets at 544, header CRC after them.
rows_of() { u32at "$1" 8; }
hcrc_pos() { echo $((548 + 6 * $(rows_of "$1"))); }
sbase() { echo $(($(hcrc_pos "$1") + 4)); }
# row_start FILE ROW and row_end FILE ROW: absolute byte positions of a stream.
row_start() { echo $(($(sbase "$1") + $(u32at "$1" $((544 + 4 * $2))))); }
row_end() { echo $(($(sbase "$1") + $(u32at "$1" $((544 + 4 * ($2 + 1)))))); }

# refuses NAME CODE ROW CMD...: CMD must exit 3, name CODE (and "row ROW" when ROW is not -) on
# stderr, and print nothing on stdout.
refuses() {
    local n=$1 code=$2 row=$3 so se rc
    shift 3
    so=$(mktemp); se=$(mktemp)
    "$@" > "$so" 2> "$se"; rc=$?
    local good=1
    [ "$rc" = 3 ] || good=0
    grep -q "refused $code\b" "$se" || good=0
    if [ "$row" != - ]; then grep -q "refused $code row $row\$" "$se" || good=0; fi
    [ -s "$so" ] && good=0
    if [ "$good" = 1 ]; then ok "$n (exit 3, $(cat "$se"))"; else bad "$n: rc=$rc want refused $code row $row; stderr=$(cat "$se") stdout=$(head -c 80 "$so")"; fi
    rm -f "$so" "$se"
}
# refuses_any NAME "CODE CODE ..." ROW CMD...: as refuses, the code may be any of the listed ones.
refuses_any() {
    local n=$1 codes=$2 row=$3 so se rc c hit=0
    shift 3
    so=$(mktemp); se=$(mktemp)
    "$@" > "$so" 2> "$se"; rc=$?
    for c in $codes; do
        if [ "$row" = - ]; then
            grep -q "refused $c\b" "$se" && hit=1
        else
            grep -q "refused $c row $row\$" "$se" && hit=1
        fi
    done
    if [ "$rc" = 3 ] && [ "$hit" = 1 ] && [ ! -s "$so" ]; then ok "$n (exit 3, $(cat "$se"))"; else bad "$n: rc=$rc want refused {$codes} row $row; stderr=$(cat "$se")"; fi
    rm -f "$so" "$se"
}
