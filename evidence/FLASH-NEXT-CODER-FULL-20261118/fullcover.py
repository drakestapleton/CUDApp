# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
# fullcover.py: run the rowrans measurement coder over EVERY routed-expert weight matrix of a local
# Qwen3.8-Flash-Next-FP8 checkpoint. Measuring instrument only (host, CPU, sizes; no timing claim).
# usage: python3 -I fullcover.py MODEL_DIR ROWRANS_BIN OUT_DIR WORKERS [INDEX_JSON]
# One JSONL per shard in OUT_DIR (resumable); waits for shards that are still downloading
# (a shard is ready when its file exists and no <file>.aria2 control file is beside it).
import json, mmap, os, struct, subprocess, sys, time
from concurrent.futures import ProcessPoolExecutor

MODEL, ROWRANS, OUT, WORKERS = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])


def is_expert_weight(k, v):
    return '.mlp.experts.' in k and k.endswith('.weight') and v['dtype'] == 'F8_E4M3'


def do_shard(sh):
    path = os.path.join(MODEL, sh)
    dst = os.path.join(OUT, sh + '.jsonl')
    tmp = f'/dev/shm/fullcover-{os.getpid()}.raw'
    rows = []
    with open(path, 'rb') as f:
        n = struct.unpack('<Q', f.read(8))[0]
        hdr = json.loads(f.read(n))
        base = 8 + n
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        try:
            for k in sorted(hdr):
                if k == '__metadata__' or not is_expert_weight(k, hdr[k]):
                    continue
                v = hdr[k]
                a, b = v['data_offsets']
                r, c = v['shape']
                assert b - a == r * c, (k, v)
                with open(tmp, 'wb') as t:
                    t.write(mm[base + a:base + b])
                raw, coded, rt = map(int, subprocess.check_output([ROWRANS, tmp, str(r), str(c)]).split())
                raw2, coded2, rt2 = map(int, subprocess.check_output([ROWRANS, tmp, str(r), str(c), 'flip']).split())
                assert raw == r * c and raw2 == raw and coded2 == coded, k
                rows.append({'name': k, 'rows': r, 'cols': c, 'raw': raw, 'coded': coded,
                             'roundtrip': rt, 'flip_detected': int(rt2 == 0)})
        finally:
            mm.close()
            if os.path.exists(tmp):
                os.remove(tmp)
    with open(dst + '.part', 'w') as g:
        for row in rows:
            g.write(json.dumps(row, sort_keys=True) + '\n')
        g.write(json.dumps({'shard': sh, 'expert_matrices': len(rows), 'done': 1}) + '\n')
    os.replace(dst + '.part', dst)
    return sh, len(rows)


def main():
    os.makedirs(OUT, exist_ok=True)
    # INDEX may be given separately: the downloader fetches model.safetensors.index.json last.
    index = sys.argv[5] if len(sys.argv) > 5 else os.path.join(MODEL, 'model.safetensors.index.json')
    print('index_sha256', __import__('hashlib').sha256(open(index, 'rb').read()).hexdigest(), flush=True)
    ix = json.load(open(index))['weight_map']
    shards = sorted(set(ix.values()))
    pending = [s for s in shards if not os.path.exists(os.path.join(OUT, s + '.jsonl'))]
    print('shards', len(shards), 'pending', len(pending), flush=True)
    with ProcessPoolExecutor(WORKERS) as ex:
        running = {}
        while pending or running:
            for s in list(pending):
                p = os.path.join(MODEL, s)
                if len(running) < WORKERS * 2 and os.path.exists(p) and not os.path.exists(p + '.aria2'):
                    running[s] = ex.submit(do_shard, s)
                    pending.remove(s)
            for s, fut in list(running.items()):
                if fut.done():
                    sh, nrows = fut.result()
                    print('done', sh, nrows, 'left', len(pending) + len(running) - 1, flush=True)
                    del running[s]
            time.sleep(2)
    print('ALL_SHARDS_DONE', flush=True)


if __name__ == '__main__':
    main()
