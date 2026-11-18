OMEGA_OMC=${OMEGA_OMC_GIT:-$HOME/workspace/omega-review/seed/out/omc} bwrap --dev-bind / / --dev /dev --proc /proc -- taskset -c 10-14 nice -n 10 sh om/units.sh --check | tail -3
