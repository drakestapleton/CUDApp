#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
mkdir -p "$t/scanner" "$t/bin" "$t/repo"
cp "$here/audit-scan.sh" "$t/scanner/audit-scan.sh"
cp "$here/audit-binary-allowlist.txt" "$t/scanner/audit-binary-allowlist.txt"
printf '%s\n' SYNTHETIC_ONLY > "$t/scanner/rules-secrets.txt"
printf '%s\n' PRIVATE_ONLY > "$t/scanner/rules-private.txt"
git -C "$t/repo" init -q
git -C "$t/repo" config user.name test
git -C "$t/repo" config user.email test@example.invalid
printf '%s\n' benign > "$t/repo/input"
git -C "$t/repo" add input
git -C "$t/repo" commit -qm initial
real_grep=$(command -v grep)
printf '#!/bin/bash\nif [[ ${1-} == "${SCAN_FAIL_MODE-}" ]]; then exit 2; fi\nexec %q "$@"\n' "$real_grep" > "$t/bin/grep"
chmod +x "$t/bin/grep"
for phase in -naP -noaP; do
    rc=0
    PATH="$t/bin:$PATH" SCAN_FAIL_MODE="$phase" bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
    if [[ $rc != 2 ]]; then
        echo "ERROR SELFTEST FAIL: grep phase $phase returned $rc, expected 2"
        exit 1
    fi
done
mkdir "$t/openfailbin"
real_mktemp=$(command -v mktemp)
printf '#!/bin/bash\nset -e\np=$(%q "$@")\nmkdir "$p/matches"\nprintf "%%s\\n" "$p"\n' "$real_mktemp" > "$t/openfailbin/mktemp"
chmod +x "$t/openfailbin/mktemp"
rc=0
PATH="$t/openfailbin:$PATH" bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
[[ $rc == 2 ]] || { echo "ERROR SELFTEST FAIL: output-open error returned $rc"; exit 1; }
for rule in secrets private; do
    cp "$t/scanner/rules-$rule.txt" "$t/rule.save"
    printf '[\n' > "$t/scanner/rules-$rule.txt"
    rc=0
    bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
    cp "$t/rule.save" "$t/scanner/rules-$rule.txt"
    [[ $rc == 2 ]] || { echo "ERROR SELFTEST FAIL: invalid $rule regex returned $rc"; exit 1; }
done
bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log"
printf '%s\n' not-a-sha256 > "$t/scanner/audit-binary-allowlist.txt"
rc=0
bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
[[ $rc == 2 ]] || { echo "ERROR SELFTEST FAIL: invalid binary allowlist returned $rc"; exit 1; }
: > "$t/scanner/audit-binary-allowlist.txt"
printf '\067\172\274\257\047\034\000opaque\n' > "$t/repo/opaque.7z"
git -C "$t/repo" add opaque.7z
git -C "$t/repo" commit -qm opaque
rc=0
bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
[[ $rc == 2 ]] || { echo "ERROR SELFTEST FAIL: opaque archive returned $rc"; exit 1; }
grep -F 'archive-7z' "$t/out/unscanned.txt" > /dev/null || { echo 'ERROR SELFTEST FAIL: opaque archive not listed'; exit 1; }
opaque_digest=$(sha256sum "$t/repo/opaque.7z"); opaque_digest=${opaque_digest%% *}
printf '%s reviewed self-test fixture\n' "$opaque_digest" > "$t/scanner/audit-binary-allowlist.txt"
bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log"
grep -F "$opaque_digest" "$t/out/allowlisted.txt" > /dev/null || { echo 'ERROR SELFTEST FAIL: opaque allowlist not recorded'; exit 1; }
printf '\037\213broken' > "$t/repo/corrupt.gz"
git -C "$t/repo" add .
git -C "$t/repo" commit -qm corrupt
rc=0
bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
[[ $rc == 2 && -s $t/out/unscanned.txt ]] || { echo 'ERROR SELFTEST FAIL: corrupt compression was not refused'; exit 1; }
printf '%s\n' SYNTHETIC_ONLY > "$t/repo/delimiter|file"
git -C "$t/repo" add .
git -C "$t/repo" commit -qm delimiter
rc=0
bash "$t/scanner/audit-scan.sh" "$t/repo" "$t/out" > "$t/log" 2>&1 || rc=$?
[[ $rc == 1 ]] || { echo "ERROR SELFTEST FAIL: delimiter-path secret returned $rc"; exit 1; }
grep -F 'delimiter|file:' "$t/out/secrets.txt" > /dev/null
echo 'ERROR SELFTEST PASS: scan errors and opaque archives refuse; allowlist and delimiter-path detection preserved'
