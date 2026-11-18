cwd=/home/drakestapleton/work/lanes/flash-next/moe host=spark-b87b date=2026-11-18T17:09:26Z
bwrap --dev-bind / / --dev /dev --proc /proc -- taskset -c 15-19 nice -n 10 env -u OMEGA_OMC -u OMEGA_BRIDGE make test-moe-wide
