#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
src=$root/src
fixtures=$root/tests
out=$(mktemp -d "${TMPDIR:-/tmp}/ownship-tests.XXXXXXXX")
trap 'rm -rf -- "$out"' EXIT HUP INT TERM
flags='-std=c11 -Wall -Wextra -Werror'
gcc $flags "$src/ownship_core.c" "$fixtures/test_ownship_core.c" -I"$src" -lm -o "$out/core"
gcc $flags "$src/ownship_fanout.c" "$fixtures/test_ownship_fanout.c" -I"$src" -o "$out/fanout"
gcc $flags "$src/ownship_core.c" "$src/ownship_config.c" "$fixtures/test_ownship_config.c" -I"$src" -lm -o "$out/config"
gcc $flags -I"$src" -I"$fixtures" "$src/ownship_core.c" "$src/ownship_telemetry.c" "$fixtures/test_ownship_telemetry.c" \
  "$src/ascent_crsf.c" "$src/ascent_mavlink.c" "$src/ascent_geo.c" -lm -o "$out/telemetry"
gcc $flags -I"$src" -I"$fixtures" "$src/ownship_core.c" "$src/ownship_telemetry.c" "$fixtures/test_ownship_ring.c" \
  "$src/ascent_crsf.c" "$src/ascent_mavlink.c" "$src/ascent_geo.c" "$src/ascent_ring.c" -lm -o "$out/ring"
gcc $flags -I"$src" -I"$fixtures" "$src/ownship_core.c" "$src/ownship_telemetry.c" "$src/ownship_live_ring.c" "$fixtures/test_live_ring.c" \
  "$src/ascent_crsf.c" "$src/ascent_mavlink.c" "$src/ascent_geo.c" "$src/ascent_ring.c" -lm -o "$out/live-ring"
for test in core fanout config telemetry ring live-ring; do "$out/$test"; done
echo 'Ownship candidate tests passed.'
