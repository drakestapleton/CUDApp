#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# audit-selftest.sh: negative control for audit-scan.sh. Plants one fake secret
# per rule in a throwaway repo. It also plants secrets in a path and Git identity,
# an unquoted assignment, a bare operational hostname, a binary blob and a gzip
# blob. It fails unless every planted value is found and the NUL blob is listed.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
git init -q "$t/r"; cd "$t/r"
git config user.email t@example.invalid; git config user.name t
k=ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghij0123456789
# The fakes are put together at run time so no secret-shaped string sits in this file (outside scanners stay quiet).
b=-----BEGIN; jh=eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9; ak=api_key
unquoted_secret="token=${k:0:20}"
path_secret="ghp_${k:8:36}"
author_secret="token=${k:1:20}"
tagger_secret="api_key=${k:2:20}"
private_host=gpu-prod-07
private_label=vpn
{
  echo "$b OPENSSH PRIVATE KEY-----"
  echo "AKIA${k:0:16}"
  echo "ghp_${k:0:36}"
  echo "github_pat_${k}${k:0:20}"
  echo "xo""xb-1234567890-abcdef"
  echo "sk-ant-api03-${k:0:30}"
  echo "sk-${k:0:40}"
  echo "AIza${k:0:35}"
  echo "tskey-auth-${k:0:24}"
  echo "glpat-${k:0:24}"
  echo "xai-${k}"
  echo "$jh.eyJzdWIiOiIxMjM0NTY3ODkwIn0.abcdefghijklmnop"
  echo "ssh-ed25519 AAAA${k}${k}"
  echo "$ak = \"abcdefghijklmnop1234\""
  echo "UNQUOTED_TOKEN $unquoted_secret"
} > leak.txt
planted=$(wc -l < leak.txt)
printf '%s\n' benign > "$path_secret"
git add leak.txt "$path_secret"; git commit -qm "add"
planted=$((planted + 1))
git rm -q leak.txt; git commit -qm "remove; also npm_${k:0:36}"
planted=$((planted + 1))
# A binary blob (NUL bytes) and a compressed one: both must still be read.
printf 'bin\000\001\002\nAKIA%s\n\000tail\n' "${k:0:16}" > blob.bin
printf 'ghp_%s\n' "${k:4:36}" | gzip -9n > leak.gz
printf 'connect %s through %s\n' "$private_host" "$private_label" > private-host.txt
git add blob.bin leak.gz private-host.txt; git commit -qm "binary and gzip"
planted=$((planted + 2))
GIT_AUTHOR_NAME="$author_secret" GIT_AUTHOR_EMAIL=t@example.invalid \
    git commit -qm "identity" --allow-empty
planted=$((planted + 1))
GIT_COMMITTER_NAME="$tagger_secret" GIT_COMMITTER_EMAIL=t@example.invalid \
    git tag -am "tag identity" identity-fixture
planted=$((planted + 1))
binsha=$(git rev-parse HEAD:blob.bin)
if "$here/audit-scan.sh" "$t/r" "$t/out" > "$t/log"; then echo "SELFTEST FAIL: scanner reported clean"; exit 1; fi
found=$(wc -l < "$t/out/secrets.txt")
if (( found < planted )); then echo "SELFTEST FAIL: planted $planted, found $found"; cat "$t/out/secrets.txt"; exit 1; fi
if ! grep -q "^$binsha " "$t/out/binaries.txt"; then echo "SELFTEST FAIL: NUL-byte blob not listed in binaries.txt"; exit 1; fi
if ! grep -q "leak.gz(gzip):" "$t/out/secrets.txt"; then echo "SELFTEST FAIL: secret inside gzip blob not found"; exit 1; fi
grep -F "UNQUOTED_TOKEN $unquoted_secret" "$t/out/secrets.txt" > /dev/null || { echo 'SELFTEST FAIL: unquoted assignment not found'; exit 1; }
grep -F "$path_secret" "$t/out/secrets.txt" > /dev/null || { echo 'SELFTEST FAIL: path secret not found'; exit 1; }
grep -F "author $author_secret <" "$t/out/secrets.txt" > /dev/null || { echo 'SELFTEST FAIL: author identity secret not found'; exit 1; }
grep -F "tagger $tagger_secret <" "$t/out/secrets.txt" > /dev/null || { echo 'SELFTEST FAIL: tagger identity secret not found'; exit 1; }
grep -F "$private_host" "$t/out/private.txt" > /dev/null || { echo 'SELFTEST FAIL: bare operational hostname not found'; exit 1; }
grep -F "$private_label" "$t/out/private.txt" > /dev/null || { echo 'SELFTEST FAIL: bare operational label not found'; exit 1; }
echo "SELFTEST PASS: planted $planted across blobs, paths, identities, history and compression, found $found; binary listed"
bash "$here/audit-error-selftest.sh"
