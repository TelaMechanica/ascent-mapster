#!/bin/sh
# BUILD_ALL.sh - build every shipped AArch64 artifact.
#
# One source set, two targets:
#   bin/    AArch64, -nostdlib -ffreestanding, for the VRX
#   tests   host, normal libc + ASan/UBSan (see RUN_TESTS.sh)
# The SAME .c files are compiled both ways, which is what makes the host tests
# exercise production code rather than a reimplementation.
#
# Requires: aarch64-linux-gnu-gcc (tested with 13.3.0), binutils for aarch64.
# Override the toolchain with CROSS=... if yours is named differently.

set -eu
CROSS="${CROSS:-aarch64-linux-gnu-}"
CC="${CROSS}gcc"
SRC=src
OUT=bin
mkdir -p "$OUT"

# -nostdlib + a hand-written _start is deliberate and is carried over from the
# hardware-proven POC: it keeps the shipped binaries independent of the cross
# toolchain's crt objects and glibc version, which we cannot match against the
# VRX exactly. Do not "fix" this by linking normally without re-proving it.
#
# -mno-outline-atomics matters: without it GCC emits __aarch64_ldadd8_sync and
# friends from libgcc, which -nostdlib does not provide and which would leave
# the preload libraries with unresolvable symbols on the target.
COMMON="-O2 -std=gnu11 -ffreestanding -fno-builtin-memcpy \
        -mno-outline-atomics -fvisibility=hidden \
        -ffunction-sections -fdata-sections \
        -Wall -Wextra -Werror -Wno-unused-function"
# The executable links libc dynamically (as the hardware-proven POC did: it
# carried NEEDED libc.so.6 and the standard interpreter). The two preload
# libraries deliberately carry NO DT_NEEDED at all and resolve every symbol
# from the host process's own namespace, which is also what the proven build
# did - it is why they load into ar_ldy_gnd and GlassesUI unchanged.
LDCOMMON="-nostdlib -Wl,--gc-sections -Wl,-z,max-page-size=4096 -Wl,--build-id=none"

echo "== toolchain =="
$CC --version | head -1
echo

echo "== ascent_map_engine (AArch64 PIE executable) =="
# Persistent install paths. MAPSTATUS deliberately stays in /tmp: it is live
# state, and its ABSENCE after a reboot is what tells a reader the engine is not
# running. The map and the file naming it must persist; the status must not.
$CC $COMMON -fPIE \
    -DDB_PATH='"/opt/ascent/maps/map.sqlite"' \
    -DDATASET_PATH='"/opt/ascent/var/dataset"' \
    -o "$OUT/ascent_map_engine" \
    $SRC/ascent_map_engine.c \
    $SRC/ascent_geo.c $SRC/ascent_crsf.c $SRC/ascent_mavlink.c $SRC/ascent_msp.c $SRC/ascent_cot.c $SRC/ascent_cot_pb.c \
    $SRC/ascent_objects.c $SRC/ascent_symbols.c $SRC/ascent_render.c \
    $SRC/ascent_sqlite.c $SRC/ascent_ring.c $SRC/ascent_frame.c \
    $SRC/ascent_tiles.c $SRC/ascent_overlay.c $SRC/ascent_imghdr.c \
    $SRC/ascent_mapoverlay.c \
    $LDCOMMON -Wl,-pie -Wl,-e,_start -lc

echo "== ascent_picker_overlay (AArch64 PIE executable -- picker layer producer) =="
# Its OWN frame channel; the shim composites it as an independent overlay layer.
$CC $COMMON -fPIE \
    -o "$OUT/ascent_picker_overlay" \
    $SRC/ascent_picker_probe.c \
    $SRC/ascent_frame.c $SRC/ascent_pickerbar.c $SRC/ascent_render.c $SRC/ascent_symbols.c \
    $LDCOMMON -Wl,-pie -Wl,-e,_start -lc

echo "== ascent_picker_rt (AArch64 PIE executable -- headless Picker switch daemon) =="
# The one VRX-local switch engine: RC (ttyS2 0x16) + IPC SELECT -> proven core -> loopback RF
# (50000 RPC + 2767 standby). Thin glue over the host-unit-tested core; runtime behaviour is
# bench-gated. Reuses ascent_crsf/ascent_ring from the map runtime.
$CC $COMMON -fPIE \
    -o "$OUT/ascent_picker_rt" \
    $SRC/ascent_picker_rt.c $SRC/ascent_picker_ctl.c $SRC/ascent_cells.c $SRC/ascent_switch.c \
    $SRC/ascent_sw_rpc.c $SRC/ascent_rc_source.c $SRC/ascent_crsf.c $SRC/ascent_mavlink.c $SRC/ascent_geo.c $SRC/ascent_ring.c \
    $SRC/ascent_picker_cfg.c $SRC/ascent_picker_ipc.c $SRC/ascent_picker_osd.c \
    $LDCOMMON -Wl,-pie -Wl,-e,_start -lc

echo "== libascent_frame_overlay.so (GlassesUI blit shim) =="
$CC $COMMON -fPIC -shared -o "$OUT/libascent_frame_overlay.so" \
    $SRC/ascent_frame_overlay.c \
    $SRC/ascent_frame.c $SRC/ascent_render.c $SRC/ascent_symbols.c \
    $SRC/ascent_overlay.c $SRC/ascent_surface.c $SRC/ascent_vis_policy.c \
    $LDCOMMON

echo "== libascent_uart_mirror_tap.so (non-consuming UART mirror) =="
$CC $COMMON -fPIC -shared -o "$OUT/libascent_uart_mirror_tap.so" \
    $SRC/ascent_uart_mirror_tap.c \
    $SRC/ascent_tap_core.c $SRC/ascent_ring.c \
    $LDCOMMON

echo
echo "== capability surface (must hold) =="
fail=0
for f in "$OUT/ascent_map_engine" "$OUT/libascent_frame_overlay.so" "$OUT/libascent_uart_mirror_tap.so"; do
    echo "--- $f"
    ${CROSS}readelf -hW "$f" | awk '/Machine|Type:/{print "    "$0}'
    und=$(${CROSS}readelf -sW --dyn-syms "$f" | awk '$7=="UND"{print $8}' | sed 's/@.*//' | sort -u | tr '\n' ' ')
    echo "    imports: $und"
    for bad in sendto connect send sendmsg ioctl tcsetattr tcgetattr cfsetospeed cfsetispeed; do
        if echo " $und " | grep -q " $bad "; then
            echo "    *** FORBIDDEN IMPORT: $bad"; fail=1
        fi
    done
    if strings -a "$f" | grep -qE '^/dev/tty'; then
        if [ "$f" = "$OUT/libascent_uart_mirror_tap.so" ]; then
            echo "    /dev/ttyS2 present (expected: readlink/open comparison string only)"
        else
            echo "    *** UNEXPECTED /dev/tty REFERENCE"; fail=1
        fi
    fi
done

echo
echo "== Qt symbol surface (must hold) =="
# The ENGINE FAIL Qt symbols regression, 2026-09-17.
#
# On the real Ascent MAX (Qt 5.15.10) the const-qualified QImage accessors
# _ZNK6QImage5widthEv / 6heightEv / 13bytesPerLineEv are NOT in
# libQt5Gui.so.5.15.10's dynamic symbol table. Requiring them made the engine
# exit before rendering. Every symbol that DOES resolve on that device is
# non-const (_ZN6QImage...).
#
# This gate fails the build if any artifact asks for a const-qualified QImage
# accessor again, and pins the engine's QImage set to exactly the five the
# hardware-proven POC used. It runs on the linked ELF, not on the source, so a
# symbol reintroduced through any path is caught.
ENGINE_QIMAGE_EXPECTED="_ZN6QImage12loadFromDataEPKhiPKc
_ZN6QImage23convertToFormat_inplaceENS_6FormatE6QFlagsIN2Qt19ImageConversionFlagEE
_ZN6QImage4bitsEv
_ZN6QImageC1Ev
_ZN6QImageD1Ev"
for f in "$OUT/ascent_map_engine" "$OUT/libascent_frame_overlay.so" "$OUT/libascent_uart_mirror_tap.so"; do
    bad=$(strings -a "$f" | grep -c '^_ZNK6QImage' || true)
    if [ "$bad" != 0 ]; then
        echo "    *** FORBIDDEN const QImage accessor in $f:"
        strings -a "$f" | grep '^_ZNK6QImage' | sed 's/^/        /'
        fail=1
    fi
done
got=$(strings -a "$OUT/ascent_map_engine" | grep '^_ZN6QImage' | sort -u)
if [ "$got" != "$ENGINE_QIMAGE_EXPECTED" ]; then
    echo "    *** engine QImage symbol set CHANGED from the hardware-proven five:"
    printf '%s\n' "$got" | sed 's/^/        got:  /'
    printf '%s\n' "$ENGINE_QIMAGE_EXPECTED" | sed 's/^/        want: /'
    fail=1
else
    echo "    engine QImage symbols: the proven five, unchanged"
fi
echo "    no const-qualified QImage accessor in any artifact"

[ "$fail" = 0 ] || { echo; echo "CAPABILITY CHECK FAILED"; exit 1; }

echo
echo "== sizes =="
ls -l "$OUT"
echo
echo "== sha256 =="
( cd "$OUT" && sha256sum * )
echo
echo "BUILD OK"
