"""Check the per-shard result files against the independent checkpoint weight index."""
import json
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

index, results = map(Path, sys.argv[1:])
weights = json.loads(index.read_bytes())["weight_map"]
shards = defaultdict(set)
pattern = re.compile(r"(?:model\.language_model|mtp)\.layers\.\d+\.mlp\.experts\.\d+\.(down_proj|gate_proj|up_proj)\.weight")
for name, shard in weights.items():
    names = shards[shard]
    if pattern.fullmatch(name):
        names.add(name)

def require(ok, detail):
    if not ok:
        raise SystemExit(f"FAIL {detail}")

files = {p.name for p in results.glob("*.jsonl")}
require(files == {s + ".jsonl" for s in shards}, "shard set")
totals = defaultdict(Counter)
for shard, expected in shards.items():
    path = results / (shard + ".jsonl")
    seen = set()
    with path.open() as records:
        for line in records:
            row = json.loads(line)
            if "done" in row:
                require(row == {"shard": shard, "expert_matrices": len(seen), "done": 1}, shard)
                require(records.readline() == "", f"{shard} trailing record")
                break
            name = row["name"]
            require(name in expected and name not in seen, f"{shard} {name}")
            dims = (2560, 640) if ".down_proj." in name else (640, 2560)
            require((row["rows"], row["cols"]) == dims, name)
            require(row["raw"] == dims[0] * dims[1] and row["coded"] > 0, name)
            require(row["roundtrip"] == 1 and row["flip_detected"] in (0, 1), name)
            family = "mtp" if name.startswith("mtp.") else "text"
            counts = totals[family]
            counts["matrices"] += 1
            counts["unchanged_after_flip"] += 1 - row["flip_detected"]
            for field in ("raw", "coded", "rows"):
                counts[field] += row[field]
            seen.add(name)
        else:
            raise SystemExit(f"FAIL {shard} missing completion marker")
    require(seen == expected, f"{shard} missing rows")
require(len(shards) == 131, "shard count")
for family, count, raw in (("text", 73728, 120795955200), ("mtp", 1536, 2516582400)):
    require((totals[family]["matrices"], totals[family]["raw"]) == (count, raw), family)
    print(f"{family} {json.dumps(totals[family], sort_keys=True)}")
print("PASS inventory, shapes, and clean round trips for both populations")
