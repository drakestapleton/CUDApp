#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Reads ONE routed expert of ONE layer of the Qwen3.8-Flash-Next FP8 checkpoint from disk and writes the raw bytes plus an independent
reference computation. Host only; an outside reference instrument (Python float64), not part of CUDA++.

  reference.py MODEL_DIR OUT_DIR [LAYER EXPERT]

Writes to OUT_DIR: gate_w.bin up_w.bin down_w.bin (E4M3 bytes), gate_s.bin up_s.bin down_s.bin (BF16 weight_scale_inv, 128 x 128 blocks),
x.f32 (the input row, 2560 floats), gu_ref.f64 and gu_mag.f64 (y = [gate; up] x and sum |terms|, 1280 values each), a.f32 (silu(gate) * up
rounded to float32, 640 values: the down projection's input), dn_ref.f64 and dn_mag.f64 (2560 values), and manifest.txt (shard file, tensor
name, dtype, shape, byte range and SHA-256 of every byte read). Only shard files that have no .aria2 file beside them are read.
"""
import hashlib
import json
import struct
import sys
from pathlib import Path

import numpy as np

model, out = Path(sys.argv[1]), Path(sys.argv[2])
layer = int(sys.argv[3]) if len(sys.argv) > 3 else 0
expert = int(sys.argv[4]) if len(sys.argv) > 4 else 3
out.mkdir(parents=True, exist_ok=True)
prefix = f"model.language_model.layers.{layer}.mlp.experts.{expert}."
want = {name: prefix + name for name in (
    "gate_proj.weight", "gate_proj.weight_scale_inv", "up_proj.weight", "up_proj.weight_scale_inv",
    "down_proj.weight", "down_proj.weight_scale_inv")}

found = {}
for shard in sorted(model.glob("model-*.safetensors")):
    if (shard.parent / (shard.name + ".aria2")).exists():
        continue                                   # a shard still downloading is never read
    with open(shard, "rb") as f:
        n = struct.unpack("<Q", f.read(8))[0]
        header = json.loads(f.read(n))
        base = 8 + n
        for short, full in want.items():
            if full in header and short not in found:
                meta = header[full]
                lo, hi = meta["data_offsets"]
                f.seek(base + lo)
                data = f.read(hi - lo)
                assert len(data) == hi - lo
                found[short] = (shard.name, full, meta["dtype"], meta["shape"], base + lo, hi - lo, data)
missing = [k for k in want if k not in found]
if missing:
    print(f"NOT_RUN: tensors not in a complete shard: {missing}", file=sys.stderr)
    sys.exit(3)

expect = {"gate_proj.weight": ("F8_E4M3", [640, 2560]), "up_proj.weight": ("F8_E4M3", [640, 2560]), "down_proj.weight": ("F8_E4M3", [2560, 640]),
          "gate_proj.weight_scale_inv": ("BF16", [5, 20]), "up_proj.weight_scale_inv": ("BF16", [5, 20]), "down_proj.weight_scale_inv": ("BF16", [20, 5])}
for short, (dtype, shape) in expect.items():
    assert found[short][2] == dtype and found[short][3] == shape, (short, found[short][2:4])

lines = []
files = {"gate_proj.weight": "gate_w.bin", "up_proj.weight": "up_w.bin", "down_proj.weight": "down_w.bin",
         "gate_proj.weight_scale_inv": "gate_s.bin", "up_proj.weight_scale_inv": "up_s.bin", "down_proj.weight_scale_inv": "down_s.bin"}
for short, name in files.items():
    shard, full, dtype, shape, offset, size, data = found[short]
    (out / name).write_bytes(data)
    lines.append(f"{name} shard={shard} tensor={full} dtype={dtype} shape={shape} file_offset={offset} bytes={size} sha256={hashlib.sha256(data).hexdigest()}")

# e4m3fn decode: sign, 4 exponent bits (bias 7), 3 mantissa bits; exponent 0 is subnormal (m/8 * 2^-6); 0x7f / 0xff are NaN
lut = np.zeros(256, dtype=np.float64)
for b in range(256):
    s, e, m = b >> 7, (b >> 3) & 15, b & 7
    v = np.nan if (e == 15 and m == 7) else (m / 8.0) * 2.0 ** -6 if e == 0 else (1 + m / 8.0) * 2.0 ** (e - 7)
    lut[b] = -v if s else v


def weights(name, rows, cols):
    return lut[np.frombuffer(found[name][6], dtype=np.uint8).reshape(rows, cols)]


def scales(name, rows, cols):
    bits = np.frombuffer(found[name][6], dtype="<u2").astype(np.uint32) << 16
    return bits.view(np.float32).astype(np.float64).reshape(rows, cols)


def gemv(w, s, x):
    n, k = w.shape
    y = np.zeros(n)
    mag = np.zeros(n)
    for jb in range(k // 128):
        sb = np.repeat(s[:, jb], 128)                 # block scale of rows 128*i .. 128*i+127
        term = w[:, jb * 128:(jb + 1) * 128] * x[jb * 128:(jb + 1) * 128][None, :]
        y += term.sum(axis=1) * sb
        mag += np.abs(term).sum(axis=1) * np.abs(sb)
    return y, mag


x32 = (((np.arange(2560, dtype=np.int64) * 37 + 11) % 251 - 125) / 64.0).astype(np.float32)     # exact in float32
x = x32.astype(np.float64)
g, gm = gemv(weights("gate_proj.weight", 640, 2560), scales("gate_proj.weight_scale_inv", 5, 20), x)
u, um = gemv(weights("up_proj.weight", 640, 2560), scales("up_proj.weight_scale_inv", 5, 20), x)
a32 = (g / (1.0 + np.exp(-g)) * u).astype(np.float32)
d, dm = gemv(weights("down_proj.weight", 2560, 640), scales("down_proj.weight_scale_inv", 20, 5), a32.astype(np.float64))
assert not np.isnan(g).any() and not np.isnan(u).any() and not np.isnan(d).any(), "NaN code in the bytes read"
# Pick two detectable changes at the same weight in the final 128-column block.
# Prefer the original measured location. Other experts have different weights and activations.
raw = np.frombuffer(found["down_proj.weight"][6], dtype=np.uint8).reshape(2560, 640)[:128, 512:]
gain = scales("down_proj.weight_scale_inv", 20, 5)[0, 4] * a32[512:].astype(np.float64) / dm[:128, None]
small = np.abs((lut[raw ^ 8] - lut[raw]) * gain)
large = np.abs((lut[0x7e] - lut[raw]) * gain)
eligible = (small > 1.1e-6) & (small < 2.99e-5) & (large > 3.1e-5)
if eligible[100, 88]:
    row, col = 100, 600
else:
    matches = np.argwhere(eligible)
    if not len(matches):
        raise ValueError("no tail weight meets both sensitivity controls")
    row, offset = matches[0]
    col = 512 + offset
(out / "control.u32").write_bytes(struct.pack("<II", row, col))
lines.append(f"tail control row={row} col={col}")

(out / "x.f32").write_bytes(x32.tobytes())
(out / "gu_ref.f64").write_bytes(np.concatenate([g, u]).astype("<f8").tobytes())
(out / "gu_mag.f64").write_bytes(np.concatenate([gm, um]).astype("<f8").tobytes())
(out / "a.f32").write_bytes(a32.tobytes())
(out / "dn_ref.f64").write_bytes(d.astype("<f8").tobytes())
(out / "dn_mag.f64").write_bytes(dm.astype("<f8").tobytes())
for name in ("x.f32", "gu_ref.f64", "gu_mag.f64", "a.f32", "dn_ref.f64", "dn_mag.f64"):
    lines.append(f"{name} sha256={hashlib.sha256((out / name).read_bytes()).hexdigest()}")
lines.append(f"layer={layer} expert={expert} numpy={np.__version__}")
lines.append(f"gate_y_range=[{g.min():.6g},{g.max():.6g}] up_y_range=[{u.min():.6g},{u.max():.6g}] down_y_range=[{d.min():.6g},{d.max():.6g}]")
(out / "manifest.txt").write_text("\n".join(lines) + "\n")
print("\n".join(lines))
