# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# exercise.py: re-run every matrix whose historical midpoint flip was reported as missed
# (flip_detected 0 in the fullcover JSONL), plus one clean control per miss, through the historical
# binary (reproduces the old verdict) and rowrans_strict (says why). Measuring instrument only.
# Reads each tensor by byte range from the local checkpoint into one temporary file in /dev/shm (removed
# after use); no checkpoint copy is kept. Writes one JSON object per run to OUT_JSONL.
# usage: python3 -I exercise.py FULLCOVER_OUT MODEL_DIR HIST_BIN STRICT_BIN OUT_JSONL
import glob, hashlib, json, mmap, os, struct, subprocess, sys

FC, MODEL, HIST, STRICT, OUT = sys.argv[1:6]


def kv(line):
    return dict(t.split('=', 1) for t in line.split()[1:])


def run(cmd):
    return subprocess.check_output(cmd, text=True)


def main():
    shards = sorted(glob.glob(os.path.join(FC, '*.jsonl')))
    work = []                                      # (shard, name, role, historical record)
    for p in shards:
        recs = [json.loads(l) for l in open(p)]
        assert recs[-1].get('done') == 1, p
        recs = recs[:-1]
        for i, r in enumerate(recs):
            if r['flip_detected'] == 0:
                work.append((os.path.basename(p)[:-6], r['name'], 'missed', r))
                # control: the next matrix in the same shard whose historical flip was detected
                for j in list(range(i + 1, len(recs))) + list(range(0, i)):
                    if recs[j]['flip_detected'] == 1:
                        work.append((os.path.basename(p)[:-6], recs[j]['name'], 'control', recs[j]))
                        break
    tmp = f'/dev/shm/control-fix-{os.getpid()}.raw'
    with open(OUT, 'w') as g:
        by_shard = {}
        for sh, name, role, rec in work:
            by_shard.setdefault(sh, []).append((name, role, rec))
        for sh in sorted(by_shard):
            with open(os.path.join(MODEL, sh), 'rb') as f:
                n = struct.unpack('<Q', f.read(8))[0]
                hdr = json.loads(f.read(n))
                mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
                try:
                    for name, role, rec in by_shard[sh]:
                        a, b = hdr[name]['data_offsets']
                        rows, cols = hdr[name]['shape']
                        data = mm[8 + n + a:8 + n + b]
                        with open(tmp, 'wb') as t:
                            t.write(data)
                        h0 = run([HIST, tmp, str(rows), str(cols)]).split()
                        h1 = run([HIST, tmp, str(rows), str(cols), 'flip']).split()
                        s = run([STRICT, tmp, str(rows), str(cols), 'mid']).splitlines()
                        head, clean, pos, flip = kv('x ' + s[0]), kv(s[1]), kv(s[2]), kv(s[3])
                        out = {'shard': sh, 'name': name, 'role': role, 'rows': rows, 'cols': cols,
                               'tensor_sha256': hashlib.sha256(data).hexdigest(),
                               'fullcover': {k: rec[k] for k in ('coded', 'roundtrip', 'flip_detected')},
                               'hist_rerun': {'coded': int(h0[1]), 'roundtrip': int(h0[2]),
                                              'flip_detected': int(h1[2] == '0')},
                               'strict': {'coded': int(head['coded']), 'clean': clean, 'flip': {**pos, **flip}}}
                        g.write(json.dumps(out, sort_keys=True) + '\n')
                        g.flush()
                finally:
                    mm.close()
    if os.path.exists(tmp):
        os.remove(tmp)


if __name__ == '__main__':
    main()
