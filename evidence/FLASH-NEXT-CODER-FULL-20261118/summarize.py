# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# summarize.py: fold the per-shard JSONL files written by fullcover.py into one summary.
# usage: python3 -I summarize.py OUT_DIR EXPECTED_MATRICES EXPECTED_RAW_BYTES
# Integer arithmetic only for the totals; the ratio is printed as coded/raw and as parts per million.
import collections, glob, hashlib, json, os, re, sys

OUT, EXP_N, EXP_RAW = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
raw = coded = n = rt = flip = 0
by_layer = collections.defaultdict(lambda: [0, 0])
by_kind = collections.defaultdict(lambda: [0, 0])
worst = (0, 1, '')   # largest coded/raw
best = (1, 1, '')    # smallest coded/raw
seen = set()
h = hashlib.sha256()
files = sorted(glob.glob(os.path.join(OUT, '*.jsonl')))
for p in files:
    data = open(p, 'rb').read()
    h.update(os.path.basename(p).encode() + b'\0' + data)
    for line in data.splitlines():
        d = json.loads(line)
        if 'done' in d:
            continue
        assert d['name'] not in seen, d['name']
        seen.add(d['name'])
        m = re.search(r'layers\.(\d+)\.mlp\.experts\.(\d+)\.(\w+)\.weight$', d['name'])
        L, kind = int(m.group(1)), m.group(3)
        raw += d['raw']; coded += d['coded']; n += 1
        rt += d['roundtrip']; flip += d['flip_detected']
        by_layer[L][0] += d['raw']; by_layer[L][1] += d['coded']
        by_kind[kind][0] += d['raw']; by_kind[kind][1] += d['coded']
        if d['coded'] * worst[1] > worst[0] * d['raw']:
            worst = (d['coded'], d['raw'], d['name'])
        if d['coded'] * best[1] < best[0] * d['raw']:
            best = (d['coded'], d['raw'], d['name'])
ppm = lambda c, r: c * 1000000 // r
print(f'shard_files={len(files)} results_sha256={h.hexdigest()}')
print(f'matrices={n} expected={EXP_N} raw_bytes={raw} expected_raw={EXP_RAW} coded_bytes={coded}')
print(f'ratio_ppm={ppm(coded, raw)} roundtrip_bit_exact={rt}/{n} flipped_bit_detected={flip}/{n}')
print(f'worst_matrix_ppm={ppm(worst[0], worst[1])} {worst[2]}')
print(f'best_matrix_ppm={ppm(best[0], best[1])} {best[2]}')
for k in sorted(by_kind):
    print(f'kind {k}: raw={by_kind[k][0]} coded={by_kind[k][1]} ratio_ppm={ppm(by_kind[k][1], by_kind[k][0])}')
lay = sorted((ppm(v[1], v[0]), L) for L, v in by_layer.items())
print(f'layers={len(lay)} layer_ratio_ppm_min={lay[0]} layer_ratio_ppm_max={lay[-1]}')
print('per_layer_ppm ' + ' '.join(f'{L}:{ppm(by_layer[L][1], by_layer[L][0])}' for L in sorted(by_layer)))
ok = (n == EXP_N and raw == EXP_RAW and rt == n and flip == n)
print('VERDICT', 'COMPLETE' if ok else 'INCOMPLETE_OR_FAILED')
sys.exit(0 if ok else 1)
