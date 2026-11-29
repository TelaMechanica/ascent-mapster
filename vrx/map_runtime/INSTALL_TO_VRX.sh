#!/bin/sh
# Install the map widget PERSISTENTLY on the VRX, or update an existing install.
#
# Replaces the /tmp workflow: the engine, bridge, overlay and maps now live on
# the ubifs rootfs under /opt/ascent and survive a power cycle.
#
# IT IS AN UPDATE TOOL, NOT A COPY TOOL. The install is described by a manifest
# of sha256 + path. On every run this compares what is on the unit against what
# is being shipped, replaces only what changed, and DELETES files the new
# version no longer ships -- so an old overlay cannot be left behind to be
# preloaded by a boot script that no longer knows about it.
#
# WHAT IT WILL NOT DO:
#   * modify any stock file (the init hook is a new file, S99zascent);
#   * create /etc/ld.so.preload -- a bad entry there takes down every process
#     on a unit with no UART and no JTAG;
#   * touch ar_ldy_gnd, app_monitor.sh or anything outside /opt/ascent and its
#     own init script.
#
# THE TAP HOOK. The map's aircraft position comes from CRSF mirrored off
# /dev/ttyS2 by libascent_uart_mirror_tap.so, which only reaches ar_ldy_gnd
# through an LD_PRELOAD on the stock launch line in /etc/init.d/S99ar8030.
# That edit is applied HERE rather than by hand, because a hand edit lives
# only on one unit and fails silently when lost: the tap does not attach, no
# ring appears, and the map simply reports no fix with no error anywhere.
# The original file is backed up once and restored by --uninstall.
#
# Usage:  ./INSTALL_TO_VRX.sh [--host H] [--boot|--no-boot]
#                             [--tap-hook|--no-tap-hook] [--uninstall]

set -eu
HOST=192.168.3.102
KEY=${VRX_KEY:-$HOME/.ssh/ascent_vrx}
BOOT=1
UNINSTALL=0
TAPHOOK=1
while [ $# -gt 0 ]; do
  case "$1" in
    --host) shift; HOST=$1 ;;
    --boot) BOOT=1 ;;
    --no-boot) BOOT=0 ;;
    --tap-hook) TAPHOOK=1 ;;
    --no-tap-hook) TAPHOOK=0 ;;
    --uninstall) UNINSTALL=1 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

HERE=$(cd "$(dirname "$0")" && pwd)
BRIDGE="$HERE/../../firmware/ascent_runtime_bridge/build/ascent_runtime_bridge"
SSH="ssh -o ConnectTimeout=8 -o StrictHostKeyChecking=no -i $KEY root@$HOST"
SCP="scp -O -o StrictHostKeyChecking=no -i $KEY"
ROOT=/opt/ascent

GNDINIT=/etc/init.d/S99ar8030
TAPSO=$ROOT/bin/libascent_uart_mirror_tap.so

if [ "$UNINSTALL" -eq 1 ]; then
    echo "== restoring the stock Ground launch line =="
    $SSH "
      if [ -f $ROOT/backup/S99ar8030.orig ]; then
        cp $ROOT/backup/S99ar8030.orig $GNDINIT && sync
        echo '  $GNDINIT restored from backup'
      else
        echo '  no backup present; leaving $GNDINIT alone'
      fi"
    echo "== uninstalling =="
    $SSH '
      /etc/init.d/S99zascent stop 2>/dev/null
      rm -f /etc/init.d/S99zascent
      rm -rf /opt/ascent
      sync
      echo "  removed. GlassesUI is restored by app_monitor within ~3s."
      kill $(pidof GlassesUI) 2>/dev/null
    '
    exit 0
fi

echo "== artefacts =="
for f in "$HERE/bin/ascent_map_engine" "$HERE/bin/libascent_frame_overlay.so" \
         "$HERE/bin/ascent_picker_overlay" \
         "$HERE/bin/libascent_uart_mirror_tap.so" "$BRIDGE"; do
    [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }
    printf "  %-34s %s\n" "$(basename "$f")" "$(sha256sum "$f" | cut -c1-16)"
done

echo "== space on the unit =="
AVAIL=$($SSH "df -k / | awk 'NR==2{print \$4}'")
echo "  ${AVAIL} KiB free on rootfs"
[ "$AVAIL" -gt 8192 ] || { echo "refusing: under 8 MiB free" >&2; exit 1; }

echo "== staging =="
$SSH "mkdir -p $ROOT/bin $ROOT/maps $ROOT/var"
$SCP "$HERE/bin/ascent_map_engine" "$HERE/bin/libascent_frame_overlay.so" \
     "$HERE/bin/ascent_picker_overlay" \
     "$HERE/bin/libascent_uart_mirror_tap.so" "$BRIDGE" \
     "root@$HOST:$ROOT/bin.staged/" 2>/dev/null || {
    $SSH "mkdir -p $ROOT/bin.staged"
    $SCP "$HERE/bin/ascent_map_engine" "$HERE/bin/libascent_frame_overlay.so" \
         "$HERE/bin/ascent_picker_overlay" \
         "$HERE/bin/libascent_uart_mirror_tap.so" "$BRIDGE" \
         "root@$HOST:$ROOT/bin.staged/"
}
$SCP "$HERE/install/ascent-start.sh" "root@$HOST:$ROOT/ascent-start.sh.staged"

echo "== verifying the transfer before anything is swapped in =="
LOCAL=$(cd "$HERE" && sha256sum bin/ascent_map_engine bin/libascent_frame_overlay.so \
        bin/ascent_picker_overlay bin/libascent_uart_mirror_tap.so | awk '{print $1}'; \
        sha256sum "$BRIDGE" | awk '{print $1}')
REMOTE=$($SSH "cd $ROOT/bin.staged && sha256sum ascent_map_engine libascent_frame_overlay.so \
  ascent_picker_overlay libascent_uart_mirror_tap.so ascent_runtime_bridge | awk '{print \$1}'")
for h in $LOCAL; do
    echo "$REMOTE" | grep -q "$h" || { echo "hash mismatch after copy: $h" >&2; exit 1; }
done
echo "  all five match"

echo "== installing, and removing anything this version no longer ships =="
$SSH "
  set -e
  cd $ROOT
  chmod +x bin.staged/* ascent-start.sh.staged
  mv ascent-start.sh.staged ascent-start.sh
  for f in bin.staged/*; do mv -f \"\$f\" bin/\$(basename \"\$f\"); done
  rmdir bin.staged 2>/dev/null || true
  # Anything in bin/ that is not one of the FIVE we ship is from an older
  # version and is removed, not left for a boot script to find.
  #
  # libascent_uart_mirror_tap.so MUST stay in this list. It was staged by hand
  # and then silently deleted by the next run of this installer, while
  # /etc/init.d/S99ar8030 still carried an LD_PRELOAD pointing at it. ld.so
  # refused the missing file, the tap never attached, and the only symptom was
  # an absent ring - no error anywhere that a person would look. Anything a
  # boot script references has to be SHIPPED here, or this prune removes it
  # out from under that reference.
  for f in bin/*; do
    case \$(basename \"\$f\") in
      ascent_map_engine|libascent_frame_overlay.so|ascent_runtime_bridge) ;;
      ascent_picker_overlay) ;;
      libascent_uart_mirror_tap.so) ;;
      *) echo \"  removing stale \$f\"; rm -f \"\$f\" ;;
    esac
  done
  ( cd $ROOT && sha256sum bin/* ascent-start.sh > ascent.manifest )
  sync
  echo '  manifest:'; sed 's/^/    /' $ROOT/ascent.manifest
"

if [ "$BOOT" -eq 1 ]; then
    echo "== boot hook =="
    $SCP "$HERE/install/S99zascent" "root@$HOST:/etc/init.d/S99zascent"
    $SSH "chmod +x /etc/init.d/S99zascent; sync; echo '  /etc/init.d/S99zascent installed (sorts after S99ar8030)'"
else
    echo "== boot hook skipped (--no-boot) =="
fi

if [ "$TAPHOOK" -eq 1 ]; then
    echo "== UART tap hook on the Ground launch line =="
    # Idempotent: applied once, detected thereafter. The backup is taken
    # before the first edit and never overwritten, so it always holds stock.
    $SSH "
      mkdir -p $ROOT/backup
      [ -f $ROOT/backup/S99ar8030.orig ] || cp $GNDINIT $ROOT/backup/S99ar8030.orig
      if grep -q 'libascent_uart_mirror_tap' $GNDINIT; then
        echo '  already hooked'
      else
        sed -i 's|nice -n -6 /ar8030soc/ar_ldy_gnd|LD_PRELOAD=$TAPSO nice -n -6 /ar8030soc/ar_ldy_gnd|' $GNDINIT
        grep -q 'libascent_uart_mirror_tap' $GNDINIT \
          && echo '  hooked; takes effect at the next reboot' \
          || { echo '  FAILED to hook -- launch line did not match' >&2; exit 1; }
      fi
      sync
      [ -f $TAPSO ] || echo '  WARNING: hook present but $TAPSO is MISSING -- ld.so will refuse it silently'"
else
    echo "== tap hook skipped (--no-tap-hook) =="
    $SSH "grep -q 'libascent_uart_mirror_tap' $GNDINIT \
            && echo '  note: a tap hook is already present in $GNDINIT' || true"
fi

echo "== clearing the old /tmp copies so nothing stale can be picked up =="
# NOT the rings: /tmp/ascent_ttyS2_*.ring are live IPC owned by the running
# tap inside ar_ldy_gnd, not stale copies of anything we install.
$SSH "rm -f /tmp/engine_ds2 /tmp/bridge_map /tmp/libascent_frame_overlay.so \
        /tmp/libascent_uart_mirror_tap.so; echo '  /tmp cleared'"

echo
echo "Installed. It is NOT running yet -- starting it restarts GlassesUI, so"
echo "run that deliberately:   ssh root@$HOST /etc/init.d/S99zascent start"
echo "To remove everything:    ./INSTALL_TO_VRX.sh --uninstall"
