cwd=/home/drakestapleton/work/lanes/flash-next/moe host=spark-b87b date=2026-11-18T17:08:03Z
bwrap --dev-bind / / --dev /dev --proc /proc -- taskset -c 15-19 nice -n 10 make test-moe-wide-mutants
