# Flash-Next host integration on Spark

The public FP8 checkpoint is Qwen/Qwen3.8-Flash-Next-FP8 at 7fb48d708ca6cd8eeed8f4db0433be18af96984f. These runs used CPU cores on the AArch64 Spark with a device-free namespace. GPU execution and full text generation were not run.

The tests replayed the emitted gate, up and down projections on real weights from layer 0 expert 3 and layer 47 expert 511. Each comparison used a separately implemented float64 oracle. The simulator runs at most eight warps per CTA. The numeric checks cover these projections, the routing and scheduling units have separate host tests, and the 512-expert router and residual combine still refuse the complete model shape. The native coder is a CPU tool. No GPU decompressor or disk-backed n-gram loader was used.

Run from the source tree on Spark with the repository's pinned compilers and bridge, its host library in OUT_DIR, and FLASH_NEXT_MODEL_DIR pointing to the checkpoint. Wrap these commands in the device-free namespace described in AGENTS.md.

    make test-codegen-moe-ragged test-fp8-ragged-api test-flash-expert-real
    FLASH_EXPERT_BIN="$OUT_DIR/flash_expert_real_test" sh tests/flash_expert/run.sh "$FLASH_NEXT_MODEL_DIR" 47 511
    python3 om/codegen/moe_ragged_mutants.py
    make test-expert-coder-mutants

The coder runner caps each deliberately altered process's individual file size and requires a specific failed assertion. The code-generation runner checks the reported cause and process status, including the operation-25 oracle diagnostic when it aborts on a mismatch. The event logs retain every observed status.

The broad host run initially hit a 404 while retrieving the specification encoder's compiler. We extracted the Git blob recorded in tools/c5/omc.pin from the authoritative omega-mv repository, verified its SHA-256, and reran make test-om-spec-encoder with OMC pointing to it. The full specification encoder/decoder test passed. See spec-oracle.log.
