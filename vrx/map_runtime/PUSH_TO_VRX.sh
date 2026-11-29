#!/bin/sh
# PUSH_TO_VRX.sh -- put the current build on the unit and restart what it is safe
# to restart.
#
# This exists because /tmp is tmpfs and the unit has cleared it repeatedly, so
# the same six commands were being retyped from memory every time. Persistence is
# a separate, deliberately deferred piece of work; until it lands, this is the
# thing that should be one command instead of six.
#
# WHAT IT RESTARTS, AND WHAT IT WILL NOT.
#   ascent_map_engine        restarted. Ours, and losing it costs a blank widget.
#   ascent_runtime_bridge    restarted. Ours.
#   GlassesUI                NOT restarted unless --with-shim is passed, because
#                            restarting it takes the whole display with it and it
#                            is only needed when the SHIM ITSELF changed.
#   ar_ldy_gnd               never touched. Stopping it takes the video link.
#
# Usage:  ./PUSH_TO_VRX.sh [--with-shim] [--host 192.168.3.102]

set -eu

HOST=192.168.3.102
WITH_SHIM=0
while [ $# -gt 0 ]; do
    case "$1" in
        --with-shim) WITH_SHIM=1 ;;
        --host) shift; HOST="$1" ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
    shift
done

HERE=$(cd "$(dirname "$0")" && pwd)
BIN="$HERE/bin"
BRIDGE="$HERE/../../firmware/ascent_runtime_bridge/build/ascent_runtime_bridge"
SSH="ssh -o ConnectTimeout=8 -o StrictHostKeyChecking=no -i ${VRX_KEY:-$HOME/.ssh/ascent_vrx} root@$HOST"

for f in "$BIN/ascent_map_engine" "$BIN/libascent_frame_overlay.so" "$BRIDGE"; do
    [ -f "$f" ] || { echo "missing build artefact: $f" >&2; exit 1; }
done

echo "== reachability =="
$SSH true || { echo "cannot reach $HOST over ssh" >&2; exit 1; }

echo "== pushing =="
# Rename-into-place, never write onto a running binary: the kernel refuses
# (ETXTBSY) and a partial copy would be worse if it did not.
scp -O -o StrictHostKeyChecking=no -i ${VRX_KEY:-$HOME/.ssh/ascent_vrx} \
    "$BIN/ascent_map_engine" "root@$HOST:/tmp/.engine.new"
scp -O -o StrictHostKeyChecking=no -i ${VRX_KEY:-$HOME/.ssh/ascent_vrx} \
    "$BRIDGE" "root@$HOST:/tmp/.bridge.new"
[ "$WITH_SHIM" -eq 1 ] && scp -O -o StrictHostKeyChecking=no -i ${VRX_KEY:-$HOME/.ssh/ascent_vrx} \
    "$BIN/libascent_frame_overlay.so" "root@$HOST:/tmp/.shim.new"

echo "== verifying the transfer by hash, before anything is started =="
LOCAL_E=$(sha256sum "$BIN/ascent_map_engine" | cut -d' ' -f1)
LOCAL_B=$(sha256sum "$BRIDGE" | cut -d' ' -f1)
REMOTE=$($SSH 'sha256sum /tmp/.engine.new /tmp/.bridge.new')
echo "$REMOTE" | grep -q "$LOCAL_E" || { echo "engine hash mismatch" >&2; exit 1; }
echo "$REMOTE" | grep -q "$LOCAL_B" || { echo "bridge hash mismatch" >&2; exit 1; }
echo "  engine $LOCAL_E"
echo "  bridge $LOCAL_B"

echo "== restarting ours =="
# pkill -f is avoided throughout: this script's own command line contains the
# match strings, and on a busybox shell that has killed the session before.
$SSH '
    for p in $(ps | awk "/engine_ds|ascent_map_engine/ && !/awk/ {print \$1}"); do
        kill "$p" 2>/dev/null || true
    done
    for p in $(ps | awk "/bridge_map|ascent_runtime_bridge/ && !/awk/ {print \$1}"); do
        kill "$p" 2>/dev/null || true
    done
    sleep 1
    mv /tmp/.engine.new /tmp/engine_ds2 && chmod +x /tmp/engine_ds2
    mv /tmp/.bridge.new /tmp/bridge_map && chmod +x /tmp/bridge_map
    [ -f /tmp/.shim.new ] && mv /tmp/.shim.new /tmp/libascent_frame_overlay.so
    # -f keeps the bridge in the foreground under nohup. Daemonizing it without
    # -f has died silently with an empty log; do not "simplify" this.
    nohup /tmp/bridge_map -f >/tmp/bridge.log 2>&1 &
    nohup /tmp/engine_ds2  >/tmp/engine.log  2>&1 &
    sleep 2
    echo "  running:"
    ps | awk "/engine_ds2|bridge_map/ && !/awk/ {print \"    \" \$0}"
'

if [ "$WITH_SHIM" -eq 1 ]; then
    echo
    echo "SHIM PUSHED BUT NOT LOADED. It is an LD_PRELOAD into GlassesUI, so it"
    echo "takes effect only when GlassesUI restarts -- which blanks the display."
    echo "Do that deliberately, not as a side effect of a push."
fi

echo
echo "== status =="
$SSH 'cat /tmp/ascent_map_status 2>/dev/null || echo "  (engine has not published yet)"'
