# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Source mutants of the ragged-K FP8 GEMV (omega_blackwell_codegen_fp8_gemv_ragged_prog) and its host policy (op 25).

Host verification: each mutant alters ONE site in the seeded .om input (never generated C, never a test), is regenerated to C through the
pinned bridge, linked ahead of the prebuilt library and run through the test that must kill it. A mutant must compile, the baseline must
pass, and the kill must be the test's own failure (exit 1 and the expected failure text), not a build error or a crash.
Needs OMEGA_OMC and OMEGA_BRIDGE (om/units.sh pins) and a built build/libomega_gpu.a. Run through the device-free wrapper.
"""
import os
from pathlib import Path
import signal
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OMC = os.environ["OMEGA_OMC"]
BRIDGE = Path(os.environ["OMEGA_BRIDGE"])
CORE = ("cg_moe_emit.om", "cg_moe_core.om", "cg_moe.om")
SIM = ("codegen_moe_ragged_test", "CG_MOE_SRC", CORE, "om/codegen")
API = ("fp8_ragged_api_test", "RAGGED_API_OVERRIDE", ("hostrest.om",), "om/apiviews")
# (name, target, before, after, expected text in the test output). A value mutant (VALUE) must be killed by wrong results while the build of the
# positive twin still works: its output must not contain 'codegen refused' (a kill by refusing every ragged spec is not a kill of the tail logic).
VALUE = "codegen refused"
MUTANTS = (
    ("tail-lane-count-uses-8", SIM, "put z ulong 121 div rem get z ulong 0 mul ulong 32 get z ulong 1 get z ulong 1",
     "put z ulong 121 div rem get z ulong 0 mul ulong 32 get z ulong 1 ulong 8", "FAIL: ragged"),
    ("last-iteration-test-off-by-one", SIM, "put x ulong 6 ulong 4294967294\nput x ulong 4 get z ulong 63",
     "put x ulong 6 ulong 4294967295\nput x ulong 4 get z ulong 63", "FAIL: ragged"),
    ("last-flag-shift", SIM, "put x ulong 2 get z ulong 123\nput x ulong 6 ulong 31", "put x ulong 2 get z ulong 123\nput x ulong 6 ulong 30", "FAIL: ragged"),
    ("one-iteration-too-many", SIM, "put z ulong 122 add get z ulong 122 ulong 1", "put z ulong 122 add get z ulong 122 ulong 2", "FAIL: ragged"),
    ("loop-count-ignores-tail", SIM, "if and ne get z ulong 121 ulong 0 ne get z ulong 8 ulong 7", "if and ne get z ulong 121 ulong 0 ne get z ulong 8 ulong 99", "FAIL: ragged"),
    ("mask-branch-not-taken-polarity", SIM, "put x ulong 9 ulong 1\nput x ulong 6 ulong 1\nmoe_emit b m x ulong 8\nend\n\nfn moe_rclose",
     "put x ulong 9 ulong 1\nput x ulong 10 ulong 1\nput x ulong 6 ulong 1\nmoe_emit b m x ulong 8\nend\n\nfn moe_rclose", "FAIL: ragged"),
    ("deep-kernel-allowed", SIM, "if or or ne get z ulong 120 ulong 1 ne get z ulong 9 ulong 1 ne d ulong 0",
     "if or or ne get z ulong 120 ulong 1 ne get z ulong 9 ulong 1 gt d ulong 99", "FAIL: ragged with a deep kernel"),
    ("ragged-permission-never-granted", SIM, "if or or ne get z ulong 120 ulong 1 ne get z ulong 9 ulong 1 ne d ulong 0",
     "if or or ne get z ulong 120 ulong 2 ne get z ulong 9 ulong 1 ne d ulong 0", "FAIL: twin: ragged k=640 lb8 builds"),
    ("not-a-multiple-of-128-allowed", SIM, "if ne rem k ulong 128 ulong 0\nret false\nend\nif ne rem k mul ulong 32 lb ulong 0",
     "if ne rem k ulong 64 ulong 0\nret false\nend\nif ne rem k mul ulong 32 lb ulong 0", "FAIL: ragged k not a multiple of 128 is refused"),
    ("steps-forget-the-tail", SIM, "n = add n ulong 1\nend\nret n", "n = add n ulong 0\nend\nret n", "FAIL: k=640 lb8 runs 3 steps"),
    ("policy-op25-k-multiple-of-64", API, "if ne rem get p 0 128 0\nret 0\nend\nret 1", "if ne rem get p 0 64 0\nret 0\nend\nret 1", ("FAIL: op25", "hostrest differential op=25")),
    ("policy-op25-wrong-variant", API, "if or eq get p 2 0 ne get p 3 1\nret 0", "if or eq get p 2 0 ne get p 3 2\nret 0", ("FAIL: op25", "hostrest differential op=25")),
    ("policy-op25-deep-allowed", API, "if or eq get p 1 0 ne get p 4 0\nret 0", "if or eq get p 1 0 gt get p 4 9\nret 0", ("FAIL: op25", "hostrest differential op=25")),
    ("policy-op25-ignores-permission", API, "if or eq get p 2 0 ne get p 3 1\nret 0", "if or eq get p 2 9 ne get p 3 1\nret 0", ("FAIL: op25", "hostrest differential op=25")),
)


FORBID = {name: VALUE for name in (
    "tail-lane-count-uses-8", "last-iteration-test-off-by-one", "last-flag-shift", "one-iteration-too-many", "loop-count-ignores-tail",
    "mask-branch-not-taken-polarity")}


def run(argv, **kwargs):
    return subprocess.run(argv, cwd=ROOT, text=True, capture_output=True, **kwargs)


def build(out, test, variable, c_file):
    extra = [f"{variable}={c_file}"] if c_file else []
    result = run(["make", "-j3", "-o", str(out / "libomega_gpu.a"), f"OUT_DIR={out}", *extra,
                  "CFLAGS=-std=gnu11 -Wall -Wextra -Werror -O1 -D_GNU_SOURCE -Isrc -I./m16 -I./nvrm", str(out / test)])
    if result.returncode:
        raise RuntimeError(f"build {test} {variable}: rc={result.returncode}\n{result.stdout[-2000:]}{result.stderr[-2000:]}")


def main():
    prefixes = tuple(sys.argv[1:])
    unknown = [p for p in prefixes if not p or not any(m[0].startswith(p) for m in MUTANTS)]
    if unknown:
        raise SystemExit(f"unknown mutant prefixes: {unknown}")
    selected = [m for m in MUTANTS if not prefixes or m[0].startswith(prefixes)]
    lib = Path(os.environ.get("OUT_DIR", ROOT / "build")) / "libomega_gpu.a"
    if not lib.exists():
        raise RuntimeError(f"{lib} is missing: run make first")
    with tempfile.TemporaryDirectory(prefix="omega-ragged-base-") as directory:
        base = Path(directory)
        shutil.copy(lib, base / "libomega_gpu.a")
        for test in {m[1][0] for m in selected}:
            build(base, test, "", None)
            result = run([str(base / test)])
            if result.returncode:
                raise RuntimeError(f"baseline {test}: rc={result.returncode}\n{result.stdout}{result.stderr}")
    killed = 0
    for name, (test, variable, parts, folder), before, after, expect in selected:
        source = "\n".join((ROOT / folder / part).read_text() for part in parts)
        if source.count(before) != 1:
            raise RuntimeError(f"{name}: mutation site is not unique ({source.count(before)})")
        with tempfile.TemporaryDirectory(prefix="omega-ragged-mutant-") as directory:
            tmp = Path(directory)
            om = tmp / "mutant.om"
            om.write_text(source.replace(before, after))
            env = dict(os.environ, OMEGA_SEEDED_OMC=OMC)
            result = run(["sh", str(BRIDGE / "tools/bridge-seeded"), "c", str(om)], env=env)
            if result.returncode:
                raise RuntimeError(f"{name}: mutant must compile: rc={result.returncode}\n{result.stderr}")
            c = tmp / "mutant.c"
            c.write_text(result.stdout)
            out = tmp / "build"
            out.mkdir()
            shutil.copy(lib, out / "libomega_gpu.a")
            build(out, test, variable, c)
            result = run([str(out / test)])
            text = result.stdout + result.stderr
            forbid = FORBID.get(name)
            witness = expect if isinstance(expect, str) else expect[0]
            allowed_status = (1,)
            if isinstance(expect, tuple) and expect[1] in text:
                witness = expect[1]
                allowed_status = (-signal.SIGABRT, 128 + signal.SIGABRT)
            if result.returncode not in allowed_status or witness not in text or (forbid and forbid in text):
                raise RuntimeError(f"{name}: mutant survived, crashed or failed for another reason (wanted '{expect}', forbidden '{forbid}'): rc={result.returncode}\n{text[-3000:]}")
            print(f"KILLED {name} rc={result.returncode} ('{witness}')", flush=True)
            killed += 1
    scope = " SUBSET" if len(selected) < len(MUTANTS) else ""
    print(f"CODEGEN MOE RAGGED MUTANTS{scope} PASS ({killed} source-mutant controls)")


if __name__ == "__main__":
    main()
