#!/bin/sh
# Isolated engineering candidate; no installation or receiver access.
set -eu
test "$#" -eq 1 || { echo 'usage: sh build-aarch64.sh OUTPUT' >&2; exit 2; }
output=$1
test ! -e "$output" && test ! -L "$output" || { echo 'output already exists' >&2; exit 2; }
src=$(CDPATH= cd -- "$(dirname -- "$0")/src" && pwd)
aarch64-linux-gnu-gcc -O2 -std=gnu11 -Wall -Wextra -Werror -fPIE -ffreestanding \
  -fno-builtin-memcpy -mno-outline-atomics -DASCENT_EMBEDDED -I"$src" \
  "$src/ownship_core.c" "$src/ownship_fanout.c" "$src/ownship_network.c" \
  "$src/ownship_config.c" "$src/ownship_telemetry.c" "$src/ownship_live_ring.c" \
  "$src/ownship_daemon.c" "$src/ascent_crsf.c" "$src/ascent_mavlink.c" \
  "$src/ascent_geo.c" "$src/ascent_ring.c" -nostdlib -Wl,-pie -Wl,-e,_start \
  -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--build-id=none -lc -lm -o "$output"
sha256sum "$output"
