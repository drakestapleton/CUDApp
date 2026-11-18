# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# summarize.py: counts from exercise.py output. Fails (exit 1) on any inconsistency between the historical
# record, the historical re-run and the strict decoder.  usage: python3 -I summarize.py RESULTS_JSONL
import collections, json, sys

recs = [json.loads(l) for l in open(sys.argv[1])]
bad = []
c = collections.Counter()
from_end = collections.Counter()
for r in recs:
    role, fc, hr, s = r['role'], r['fullcover'], r['hist_rerun'], r['strict']
    f, cl = s['flip'], s['clean']
    c[role] += 1
    if not (fc['coded'] == hr['coded'] == s['coded'] and fc['roundtrip'] == hr['roundtrip'] == 1
            and fc['flip_detected'] == hr['flip_detected'] == int(f['hist_detected'])):
        bad.append(('historical verdict not reproduced', r['name']))
    if cl != {'bytes_equal': '1', 'strict_ok': '1'}:
        bad.append(('clean stream failed strict check', r['name']))
    if f['strict_detected'] != '1':
        bad.append(('strict check missed the flip', r['name']))
    c[(role, f['class'])] += 1
    for k in ('init_bad', 'starved', 'leftover', 'term_bad'):
        c[(role, k)] += int(f[k])
    if role == 'missed':
        from_end[int(f['from_row_end'])] += 1
for k in sorted(c, key=str):
    print(k if isinstance(k, str) else ' '.join(k), c[k])
print('missed from_row_end', dict(sorted(from_end.items())))
print('inconsistencies', len(bad))
for b in bad:
    print('BAD', *b)
sys.exit(1 if bad else 0)
