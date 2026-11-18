# Superseded receipts (kept, not deleted)

`13-real-expert-FAILED-stale-measure.*`: the run of `tests/flash_expert/run.sh` at code head 06450995 ended `FLASH EXPERT REAL FAIL: 17 checks, 1 failed`
(exit 1). The failing check was a test bug, not a kernel result: the one-flipped-bit sensitivity check took the kernel's own error on row 100
("kernel noise") from the output buffer AFTER the mutant-7 control had overwritten it, so it printed 8.310e-02 (the mutant's error) instead of the
unmodified kernel's 3.453e-09. The same bytes, the same kernels, the same 2.859e-05 flipped-bit effect. The fix reads the figure right after the
passing run, before any control; the next commit carries it and the receipts of that commit replace this one. The flipped-bit effect (2.859e-05 of
sum |terms|) is below the parity tolerance (3e-05): that is a documented sensitivity limit of a relative-to-sum tolerance, asserted as such, not a pass of
a detection test.
