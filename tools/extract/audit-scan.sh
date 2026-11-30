#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# audit-scan.sh: secrets, private data and binaries in EVERY object of a repo's
# history (every blob and path ever reachable from any ref, plus raw commit and
# tag objects), not just the tip.
#
#   tools/extract/audit-scan.sh REPO OUT_DIR
#
# Writes OUT_DIR/{secrets,private,binaries,compressed,allowlisted,unscanned,messages}.txt
# and prints counts. Rules: rules-secrets.txt (credential shapes; any hit is a
# finding) and rules-private.txt (IPs, hostnames, emails, home paths; reviewed by
# hand). Binary blobs (any NUL byte) are listed in binaries.txt AND still scanned
# as bytes; gzip/bzip2/xz/zstd/zip blobs are also scanned decompressed (listed in
# compressed.txt). An opaque binary/archive payload fails closed unless its
# SHA-256 is in audit-binary-allowlist.txt. Exit 1 if any secret rule matches, 2
# if any content could not be inspected (unscanned.txt): unread is not clean.
# Run tools/extract/audit-selftest.sh first: it plants one of each secret shape
# (including inside a binary and a gzip blob) and fails if the scanner misses any.
set -euo pipefail
export LC_ALL=C

repo=${1:?repo}
out=${2:?out dir}
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$out"
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
allowlist="$here/audit-binary-allowlist.txt"
if [[ ! -r $allowlist ]]; then
    echo "AUDIT INCOMPLETE: missing binary allowlist $allowlist" >&2
    exit 2
fi
while IFS= read -r line || [[ -n $line ]]; do
    [[ -z $line || $line == \#* ]] && continue
    digest=${line%%[[:space:]]*}
    if [[ ! $digest =~ ^[0-9a-f]{64}$ ]]; then
        echo "AUDIT INCOMPLETE: invalid SHA-256 in $allowlist" >&2
        exit 2
    fi
done < "$allowlist"
# grep -P takes one pattern: join the rule lines as (?:a)|(?:b)|...
secret_re=$(grep -v "^#" "$here/rules-secrets.txt" | grep . | sed "s/.*/(?:&)/" | paste -sd"|")
private_re=$(grep -v "^#" "$here/rules-private.txt" | grep . | sed "s/.*/(?:&)/" | paste -sd"|")

git -C "$repo" rev-list --objects --all > "$tmp/objs"
cut -d' ' -f1 "$tmp/objs" | git -C "$repo" cat-file --batch-check='%(objectname) %(objecttype) %(objectsize)' > "$tmp/types"
# A blob label for findings, plus every path introduced or removed by every
# reachable commit. --no-renames makes both sides of a rename explicit.
awk 'NF>=2 {sha=$1; $1=""; sub(/^ /,""); if (!(sha in p)) p[sha]=$0} END {for (s in p) print s"\t"p[s]}' "$tmp/objs" | sort > "$tmp/paths"
git -C "$repo" log --all --format= --name-only --no-renames --root > "$tmp/allpaths"
cat "$tmp/paths" "$tmp/allpaths" > "$tmp/pathscan"

: > "$out/secrets.txt"; : > "$out/private.txt"; : > "$out/binaries.txt"
: > "$out/compressed.txt"; : > "$out/allowlisted.txt"; : > "$out/unscanned.txt"
# scan FILE LABEL: secret and private rules over the raw bytes (-a: a NUL byte
# must not make grep skip the file or stop matching).
matches() {
    local rc=0 match_fd
    # Open separately: a shell redirection failure must not look like grep's no-match status.
    if ! exec {match_fd}> "$tmp/matches"; then
        echo 'AUDIT INCOMPLETE: cannot open match output' >&2
        exit 2
    fi
    grep "$@" >&"$match_fd" || rc=$?
    exec {match_fd}>&-
    if (( rc > 1 )); then
        echo "AUDIT INCOMPLETE: grep failed with status $rc" >&2
        exit 2
    fi
}
prefix() {
    local label=$1 line
    while IFS= read -r line; do
        printf '%s:%s\n' "$label" "$line"
    done
}
scan() {
    local file=$1 label=$2
    matches -naP -e "$secret_re" "$file"
    tr -d '\000' < "$tmp/matches" | cut -c1-200 | prefix "$label" >> "$out/secrets.txt"
    matches -noaP -e "$private_re" "$file"
    tr -d '\000' < "$tmp/matches" | prefix "$label" >> "$out/private.txt"
}
opaque_kind() {
    local file=$1 magic nul_bytes
    magic=$(od -An -tx1 -N6 "$file" | tr -d ' \n')
    case $magic in
        1f8b*) echo archive-gzip; return 0 ;;
        425a68*) echo archive-bzip2; return 0 ;;
        fd377a585a00) echo archive-xz; return 0 ;;
        28b52ffd*|5?2a4d18*) echo archive-zstd; return 0 ;;
        504b0304*) echo archive-zip; return 0 ;;
        377abcaf271c*) echo archive-7z; return 0 ;;
        526172211a07*) echo archive-rar; return 0 ;;
        04224d18*|02214c18*) echo archive-lz4; return 0 ;;
        4c5a4950*) echo archive-lzip; return 0 ;;
        1f9d*|1fa0*) echo archive-compress; return 0 ;;
        4d5343460000*) echo archive-cab; return 0 ;;
        78617221*) echo archive-xar; return 0 ;;
        7801*|785e*|789c*|78da*) echo archive-zlib; return 0 ;;
    esac
    nul_bytes=$(tr -dc '\000' < "$file" | wc -c)
    if [[ $nul_bytes -gt 0 ]]; then
        echo binary
        return 0
    fi
    return 1
}
allow_or_refuse() {
    local file=$1 label=$2 kind=$3 digest
    digest=$(sha256sum "$file"); digest=${digest%% *}
    if grep -Eq "^${digest}([[:space:]]|$)" "$allowlist"; then
        printf '%s %s %s\n' "$digest" "$kind" "$label" >> "$out/allowlisted.txt"
    else
        printf '%s %s %s\n' "$digest" "$kind" "$label" >> "$out/unscanned.txt"
    fi
}
scan "$tmp/pathscan" PATH
mkdir -p "$tmp/b"
nblob=0
while read -r sha type size; do
    [[ $type == blob ]] || continue
    nblob=$((nblob + 1))
    path=$(awk -F'\t' -v s="$sha" '$1==s {print $2; exit}' "$tmp/paths")
    git -C "$repo" cat-file blob "$sha" > "$tmp/b/x"
    # Binary = contains a NUL byte. Counted with tr, not grep -P '\x00': GNU
    # grep 3.11 under LC_ALL=C never matches NUL that way, which left this list
    # empty on every run before 2026-10-27 (CUDApp#89).
    nul_bytes=$(tr -dc '\000' < "$tmp/b/x" | wc -c)
    if [[ $nul_bytes -gt 0 ]]; then
        echo "$sha $size $path" >> "$out/binaries.txt"
    fi
    scan "$tmp/b/x" "$sha $path"
    magic=$(od -An -tx1 -N6 "$tmp/b/x" | tr -d ' \n')
    dec=
    case $magic in
        1f8b*) dec="gzip -dc" ;;
        425a68*) dec="bzip2 -dc" ;;
        fd377a585a00) dec="xz -dc" ;;
        28b52ffd*) dec="zstd -dcq" ;;
        504b0304*) dec="unzip -p" ;;
    esac
    if [[ -n $dec ]]; then
        echo "$sha $size $path ${dec%% *}" >> "$out/compressed.txt"
        # tar members inside come out concatenated; the byte scan covers them.
        if $dec "$tmp/b/x" > "$tmp/b/z" 2>/dev/null; then
            scan "$tmp/b/z" "$sha $path(${dec%% *})"
            if kind=$(opaque_kind "$tmp/b/z"); then
                allow_or_refuse "$tmp/b/z" "$sha $path(${dec%% *})" "$kind"
            fi
        else
            echo "$sha $size $path ${dec%% *}" >> "$out/unscanned.txt"
        fi
    elif kind=$(opaque_kind "$tmp/b/x"); then
        allow_or_refuse "$tmp/b/x" "$sha $size $path" "$kind"
    fi
done < "$tmp/types"

# Raw commit and annotated-tag objects include author, committer and tagger
# identities as well as messages. The object walk is the same reachable-ref walk
# used for blobs and paths.
: > "$tmp/msgs"
while read -r sha type size; do
    case $type in
        commit|tag)
            printf 'object %s %s\n' "$type" "$sha" >> "$tmp/msgs"
            git -C "$repo" cat-file "$type" "$sha" >> "$tmp/msgs"
            printf '\n' >> "$tmp/msgs"
            ;;
    esac
done < "$tmp/types"
scan "$tmp/msgs" MSG
cp "$tmp/msgs" "$out/messages.txt"

# private hits, grouped by the matched text (the reviewer reads this list)
cut -d: -f3- "$out/private.txt" | sort | uniq -c | sort -rn > "$out/private-summary.txt"

echo "blobs $nblob  binaries $(wc -l < "$out/binaries.txt")  compressed $(wc -l < "$out/compressed.txt") (allowlisted $(wc -l < "$out/allowlisted.txt"), unscanned $(wc -l < "$out/unscanned.txt"))  secret-hits $(wc -l < "$out/secrets.txt")  private-hits $(wc -l < "$out/private.txt") ($(wc -l < "$out/private-summary.txt") distinct)"
[[ ! -s $out/secrets.txt ]] || exit 1
[[ ! -s $out/unscanned.txt ]] || exit 2
