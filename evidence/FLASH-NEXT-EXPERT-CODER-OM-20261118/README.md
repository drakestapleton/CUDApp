# ERC1 expert-weight coder in seeded Omega: receipts (ledger L1331)

Host only, CPU only. No `/dev/nvidia*` was opened, no chip lock taken, port 18091 and every service untouched.
Chip status: NOT_RUN. Nothing here is a GPU number or a tokens-per-second number.

What ran: `om/coder/erc.om` compiled by the compiler `PIN` names, from a fresh clone of the lane at the code head
recorded on the first line of `commands.txt`. The receipt files were written by `commands.txt`'s commands and are
copied here unchanged. Nothing in this folder is typed by hand except this file and `commands.txt`'s header.

| File | What it shows |
|---|---|
| `PIN.txt`, `omc.sha256`, `omc-source.txt` | the compiler: PIN, sha256 of the binary used, where it was extracted from |
| `sources.sha256`, `erc.sha256` | sha256 of the sources and of the compiled `erc` |
| `commands.txt` | every command, start times, exit codes |
| `machine.txt` | kernel, load at the start |
| `synthetic.log` | `make test-expert-coder`: generated matrices, round trips, size identity, CRC known answers, every negative control, row independence, random damage, flip scan |
| `mutants.log` | `make test-expert-coder-mutants`: each check broken once; the suite must fail each time |
| `real.log`, `real/matrices.tsv` | `make test-expert-coder-real`: real routed-expert matrices (tensor, shard, offset, SHA-256 of the bytes read, ERC1 bytes, prototype bytes, difference) |
| `real/summary.txt` | totals and ratios (aien-calc receipts quoted) |
| `real/flipscan-real.txt` | every stream bit of real rows flipped once: rANS checks alone versus with the row CRC-16 |
| `real/shard-sha256.txt`, `real/shards-used.txt`, `real/inventory.txt` | the shards used verified against `expected.sha256`; size and hash of the full tensor listing |
| `bench-core17/`, `bench-core12/`, `bench-core17.log`, `bench-core12.log` | host decode rate on one Cortex-X925 core (17) and one Cortex-A725 core (12): all runs, min/median/max, MB/s by aien-calc, load and per-core busy figures before and after. Core 6 was tried first and its pool lock was held by another lane, so the bench blocked and was stopped (noted in `commands.txt`) |
| `drift-pin.log` | `make test-drift test-pin-sync` at the same head (existing repository gates, unchanged) |
| `calc.txt` | aien-calc evaluations: sample ratios, the row-CRC cost, and the whole-model projection (MODELED, scaled from the 36-matrix sample) |
