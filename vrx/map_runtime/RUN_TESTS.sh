#!/bin/sh
# RUN_TESTS.sh — one command, clear PASS/FAIL.
#
# Every suite links the SAME .c files under src/ that the shipped AArch64
# binaries are built from. There are no mocks of production code: the test
# doubles are input generators (tests/frames.h) and forked producer processes,
# never reimplementations of the logic under test.
#
#   ./RUN_TESTS.sh              unit + integration + stress + fuzz (a few minutes)
#   ./RUN_TESTS.sh quick        unit + integration only
#   ./RUN_TESTS.sh full         adds the long soak and a longer fuzz
#
# Requires: host gcc with ASan/UBSan. No hardware, no network, no root.

set -u
MODE="${1:-default}"
CC="${CC:-gcc}"
OUT="${OUT:-build/host}"
mkdir -p "$OUT" test_corpus/crashes

SAN="-fsanitize=address,undefined -fno-omit-frame-pointer"
CFLAGS="-O1 -g -std=gnu11 -Wall -Wextra -D_GNU_SOURCE -DASCENT_HOSTED"
MODULES="src/ascent_geo.c src/ascent_crsf.c src/ascent_mavlink.c src/ascent_msp.c src/ascent_cot.c src/ascent_cot_pb.c \
         src/ascent_objects.c src/ascent_symbols.c src/ascent_render.c \
         src/ascent_ring.c src/ascent_frame.c src/ascent_tap_core.c \
         src/ascent_sqlite.c src/ascent_tiles.c src/ascent_overlay.c \
         src/ascent_imghdr.c src/ascent_surface.c src/ascent_vis_policy.c \
         src/ascent_mapoverlay.c src/ascent_pickerbar.c"

pass=0; fail=0; failed=""

run() {                     # run <name> <extra-cflags> <sources...>
    name="$1"; shift
    extra="$1"; shift
    printf '\n\033[1m### %s\033[0m\n' "$name"
    # shellcheck disable=SC2086
    if ! $CC $CFLAGS $SAN $extra -o "$OUT/$name" "$@" -lm 2>"$OUT/$name.buildlog"; then
        echo "  BUILD FAILED (see $OUT/$name.buildlog)"; sed 's/^/    /' "$OUT/$name.buildlog" | head -20
        fail=$((fail+1)); failed="$failed $name(build)"; return
    fi
    if "$OUT/$name" $EXTRA_ARGS > "$OUT/$name.log" 2>&1; then
        tail -1 "$OUT/$name.log"
        pass=$((pass+1))
    else
        grep -E 'FAIL|ERROR|runtime error|AddressSanitizer' "$OUT/$name.log" | head -20 | sed 's/^/    /'
        tail -1 "$OUT/$name.log"
        fail=$((fail+1)); failed="$failed $name"
    fi
}

# The Phase 2 tile fixtures are deterministic and are shipped in test_corpus/.
# Regenerate them only if they are absent, so a fresh clone still runs and a
# normal run never rewrites files the manifest covers.
if [ ! -f test_corpus/sqlite_tiles_multizoom.sqlite ]; then
    echo "regenerating Phase 2 tile fixtures..."
    python3 tests/make_tile_corpus.py >/dev/null || {
        echo "FAILED to build tile fixtures (python3 with sqlite3 required)"; exit 1; }
fi

echo "Ascent moving-map Phase 2 build — host regression suite"
echo "compiler: $($CC --version | head -1)"
echo "sanitizers: AddressSanitizer + UndefinedBehaviorSanitizer"

EXTRA_ARGS=""
run test_crsf        "" tests/test_crsf.c        $MODULES
run test_mavlink     "" tests/test_mavlink.c     $MODULES
run aircraft_rc "" tests/test_aircraft_rc.c src/ascent_crsf.c src/ascent_mavlink.c src/ascent_geo.c
run aircraft_rc_status "" tests/test_aircraft_rc_status.c $MODULES
run map_rc_control "" tests/test_map_rc_control.c $MODULES
run test_msp         "" tests/test_msp.c         $MODULES
run test_vis_policy  "" tests/test_vis_policy.c  src/ascent_vis_policy.c
run test_argb_compose "" tests/test_argb_compose.c src/ascent_argb_compose.c
run test_cot         "" tests/test_cot.c         $MODULES
run test_cot_pb      "" tests/test_cot_pb.c      $MODULES
run test_cot_dual    "" tests/test_cot_dual_path.c $MODULES
run test_objects     "" tests/test_objects.c     $MODULES
run test_mapoverlay  "" tests/test_mapoverlay.c  $MODULES
run test_pickerbar   "" tests/test_pickerbar.c   $MODULES
run test_switch      "" tests/test_switch.c      src/ascent_switch.c
run test_cells       "" tests/test_cells.c       src/ascent_cells.c
run test_pctl        "" tests/test_pctl.c        src/ascent_picker_ctl.c src/ascent_cells.c src/ascent_switch.c
run test_picker_rc_source "" tests/test_picker_rc_source.c src/ascent_rc_source.c src/ascent_ring.c src/ascent_crsf.c src/ascent_mavlink.c src/ascent_geo.c
run test_cot_network "" tests/test_cot_network.c
run test_picker_glue "" tests/test_picker_glue.c src/ascent_picker_cfg.c src/ascent_picker_ipc.c src/ascent_picker_osd.c src/ascent_picker_ctl.c src/ascent_cells.c src/ascent_switch.c
run test_symbols     "" tests/test_symbols.c     $MODULES
run test_render      "" tests/test_render.c      $MODULES
run test_tap         "" tests/test_tap.c         $MODULES
run test_frame       "" tests/test_frame.c       $MODULES
run test_sqlite       "" tests/test_sqlite.c       $MODULES
run test_tiles       "" tests/test_tiles.c       $MODULES
run test_overlay     "" tests/test_overlay.c     $MODULES
run test_imghdr      "" tests/test_imghdr.c      $MODULES
run test_portable_decode "-Wno-unused-function" tests/test_portable_decode.c codecs/ascent_stb_decode.c src/ascent_imghdr.c
run test_surface     "" tests/test_surface.c     $MODULES
run test_integration "" tests/test_integration.c $MODULES
run test_corpus_replay "" tests/test_corpus_replay.c $MODULES

if [ "$MODE" != "quick" ]; then
    EXTRA_ARGS="400"
    run stress_frame "" tests/stress_frame.c $MODULES
    EXTRA_ARGS="20000"
    run fuzz_parsers "" tests/fuzz_parsers.c $MODULES
    EXTRA_ARGS=""
fi

if [ "$MODE" = "full" ]; then
    # ThreadSanitizer, and ONLY for the ring: it is the only genuinely
    # concurrent code here. ASan and TSan cannot be combined, so this is a
    # separate build. TSan needs ASLR off on some kernels, hence setarch.
    printf '\n\033[1m### tsan_ring (ThreadSanitizer, separate build)\033[0m\n'
    if $CC -O1 -g -std=gnu11 -Wall -Wextra -D_GNU_SOURCE -DASCENT_HOSTED \
        -fsanitize=thread -o "$OUT/tsan_ring" tests/tsan_ring.c src/ascent_ring.c \
        -lpthread 2>"$OUT/tsan_ring.buildlog"; then
        ok=1
        for a in "3 1" "4 200"; do
            # shellcheck disable=SC2086
            if setarch "$(uname -m)" -R "$OUT/tsan_ring" $a > "$OUT/tsan_ring_$(echo $a|tr ' ' _).log" 2>&1; then
                w=$(grep -c 'WARNING: ThreadSanitizer' "$OUT/tsan_ring_$(echo $a|tr ' ' _).log")
                printf '  args "%-6s" %s  tsan_warnings=%s\n' "$a" \
                    "$(tail -1 "$OUT/tsan_ring_$(echo $a|tr ' ' _).log")" "$w"
                [ "$w" -eq 0 ] || ok=0
            else ok=0; fi
        done
        if [ "$ok" = 1 ]; then pass=$((pass+1)); else fail=$((fail+1)); failed="$failed tsan_ring"; fi
    else
        echo "  BUILD FAILED (TSan unavailable?)"; echo "  skipped, not counted"
    fi

    # The soak is built WITHOUT sanitizers: it is a throughput and
    # resource-growth measurement, and ASan's own arena would dominate the
    # RSS figures it reports.
    printf '\n\033[1m### soak (no sanitizer: it measures RSS)\033[0m\n'
    if $CC -O2 -g -std=gnu11 -Wall -Wextra -D_GNU_SOURCE -DASCENT_HOSTED \
        -o "$OUT/soak" tests/soak.c $MODULES -lm 2>"$OUT/soak.buildlog"; then
        if "$OUT/soak" 200000 > "$OUT/soak.log" 2>&1; then
            sed -n '2,8p;$p' "$OUT/soak.log"; pass=$((pass+1))
        else
            grep -E 'FAIL' "$OUT/soak.log" | sed 's/^/    /'; tail -1 "$OUT/soak.log"
            fail=$((fail+1)); failed="$failed soak"
        fi
    else
        echo "  BUILD FAILED"; fail=$((fail+1)); failed="$failed soak(build)"
    fi

    printf '\n\033[1m### extended fuzz (6 seeds)\033[0m\n'
    for s in 1 0xA5A5A5 0xDEADBEEF 0x1337 0xFFFFFFFF 0x2A; do
        if "$OUT/fuzz_parsers" 40000 "$s" > "$OUT/fuzz_$s.log" 2>&1; then
            printf '  seed %-12s %s\n' "$s" "$(tail -1 "$OUT/fuzz_$s.log")"
            pass=$((pass+1))
        else
            printf '  seed %-12s FAILED\n' "$s"; fail=$((fail+1)); failed="$failed fuzz($s)"
        fi
    done
fi

echo
echo "================================================================"
if [ -n "$(ls -A test_corpus/crashes 2>/dev/null)" ]; then
    echo "FUZZ CRASH CASES PRESENT in test_corpus/crashes:"
    ls -1 test_corpus/crashes | sed 's/^/  /'
    fail=$((fail+1)); failed="$failed crash-cases-present"
fi
if [ "$fail" -eq 0 ]; then
    echo "RESULT: PASS   ($pass suites, 0 failures)"
    echo "Logs: $OUT/*.log"
    exit 0
else
    echo "RESULT: FAIL   ($pass suites passed, $fail failed:$failed)"
    echo "Logs: $OUT/*.log"
    exit 1
fi
