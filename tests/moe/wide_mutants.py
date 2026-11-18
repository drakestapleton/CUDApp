# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
"""Host verification oracle: one-line mutants of the seeded _wide .om sources, never generated C.

Each mutant must still generate and compile, then fail a specific assertion of
tests/moe/run_wide.sh: a caller_wide.c CHECK (FAIL line N) or a nonzero admit-caller-wide.om code.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
WIDE = ("moe_plan_wide.om", "moe_group_wide.om", "moe_ids32_wide.om", "moe_maps32_wide.om",
        "moe_segs32_wide.om", "moe_windows_wide.om", "moe_admit_wide.om")
VERIFY = "moe_verify_wide.om"
MUTANTS = (
    ("plan-map-y-base", "moe_plan_wide.om",
     "put mp add 1416 p get w add mul p 9 7", "put mp add 1415 p get w add mul p 9 7"),
    ("plan-slots-cap-9", "moe_plan_wide.om", "gt get c 2 10", "gt get c 2 9"),
    ("plan-experts-cap-511", "moe_plan_wide.om", "gt get c 3 512", "gt get c 3 511"),
    ("plan-work-cap-1407", "moe_plan_wide.om", "gt get c 5 1408", "gt get c 5 1407"),
    ("plan-shared-flag", "moe_plan_wide.om", "put sg add b 3 1", "put sg add b 3 0"),
    ("plan-meta-version", "moe_plan_wide.om", "put m 4 2", "put m 4 1"),
    ("plan-destination-stride", "moe_plan_wide.om",
     "add mul t add get a 1539 1 s", "add mul t get a 1539 s"),
    ("ids32-cap-1279", "moe_ids32_wide.om", "if gt n 1280", "if gt n 1279"),
    ("maps32-y-base", "moe_maps32_wide.om", "p = add mul z 1416 i", "p = add mul z 1415 i"),
    ("segs32-expert-511", "moe_segs32_wide.om", "if gt e 512", "if gt e 511"),
    ("group-profile-511", "moe_group_wide.om", "if eq get r 15 512", "if eq get r 15 511"),
    ("group-min-stride-legacy", "moe_group_wide.om",
     "if lt get r 7 mul get r 11 16", "if lt get r 7 144"),
    ("group-ids-extent-legacy", "moe_group_wide.om", "width = mul sub k 1 4", "width = ulong 32"),
    ("windows-take-legacy", "moe_windows_wide.om",
     "take = div ulong 128 get c 4", "take = ulong 14"),
    ("windows-rows-legacy", "moe_windows_wide.om",
     "put m 2 mul get c 1 get c 4", "put m 2 mul get c 1 9"),
    ("windows-hidden-2561", "moe_windows_wide.om", "if eq get c 2 2560", "if eq get c 2 2561"),
    ("admit-group-code-offset", "moe_admit_wide.om", "ret long add rc 80", "ret long add rc 79"),
    ("verifier-map-y-base", VERIFY,
     "if ne get mp add 1416 p get w add b 7", "if ne get mp add 1415 p get w add b 7"),
)
GENERATED = "wrote checked portable Omega units"
CALLER_PASS = "MOE-WIDE HOST PASS"
ADMIT_PASS = "MOE-WIDE-ADMIT HOST PASS"


def tree(tmp):
    om = tmp / "om"
    om.mkdir()
    for name in WIDE:
        shutil.copyfile(ROOT / "om/moe" / name, om / name)
    shutil.copyfile(ROOT / "tests/moe" / VERIFY, tmp / VERIFY)
    return om, tmp / VERIFY


def run(om, verify):
    env = dict(os.environ, MOE_WIDE_OM=str(om), MOE_WIDE_VERIFY=str(verify))
    return subprocess.run(["sh", str(ROOT / "tests/moe/run_wide.sh")], cwd=ROOT, env=env,
                          text=True, capture_output=True)


def main():
    caller = (ROOT / "tests/moe/caller_wide.c").read_text().splitlines()
    with tempfile.TemporaryDirectory(prefix="omega-moe-wide-base-") as directory:
        om, verify = tree(Path(directory))
        result = run(om, verify)
        out = result.stdout + result.stderr
        if result.returncode or CALLER_PASS not in out or ADMIT_PASS not in out:
            raise RuntimeError(f"baseline: rc={result.returncode}\n{out}")
        print("BASELINE PASS unmutated copies", flush=True)
    killed = 0
    for name, part, before, after in MUTANTS:
        with tempfile.TemporaryDirectory(prefix="omega-moe-wide-mutant-") as directory:
            om, verify = tree(Path(directory))
            path = verify if part == VERIFY else om / part
            source = path.read_text()
            if source.count(before) != 1:
                raise RuntimeError(f"{name}: mutation site is not unique in {part}")
            path.write_text(source.replace(before, after))
            result = run(om, verify)
            out = result.stdout + result.stderr
            if GENERATED not in out or "omc: line" in out or " error: " in out:
                raise RuntimeError(f"{name}: mutant must generate and compile: rc={result.returncode}\n{out}")
            if result.returncode == 0:
                raise RuntimeError(f"{name}: mutant survived\n{out}")
            fails = [line for line in out.splitlines() if line.startswith("FAIL line ")]
            if fails:
                number = int(fails[0].split()[2].rstrip(":"))
                where = f"caller_wide.c:{number}: {caller[number - 1].strip()}"
            elif CALLER_PASS in out and ADMIT_PASS not in out:
                where = f"admit-caller-wide.om exit {result.returncode}"
            else:
                raise RuntimeError(f"{name}: mutant failed without a specific assertion: rc={result.returncode}\n{out}")
            print(f"KILLED Omega {name} ({part}: '{before}' -> '{after}') by {where}", flush=True)
            killed += 1
    print(f"MOE-WIDE OMEGA MUTANTS PASS ({killed} of {len(MUTANTS)} source mutants killed by a specific assertion)")


if __name__ == "__main__":
    main()
