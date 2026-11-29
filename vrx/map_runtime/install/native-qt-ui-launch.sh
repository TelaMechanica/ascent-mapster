#!/bin/sh
# Exact pinned native UI only. Vendor supervisor retains mode/reload ownership.
ROOT=/usrdata/ascent/native-widgets-v1
STATUS=/tmp/ascent_native_overlay_bridge_status
FAIL=/tmp/ascent_native_overlay_failed
native() { exec "$@"; }
[ -f "$ROOT/.enabled" ] && [ ! -e "$FAIL" ] || native "$@"
[ "$PWD" = /tmp/fpvdata/bin ] && [ "$1" = ./GlassesUI ] || native "$@"
[ "$(sha256sum ./GlassesUI | cut -d ' ' -f 1)" = 4da6a97374139187246fd7b0869720ccafb5c8cf531951d72a5c1c03b5022b06 ] || native "$@"
(cd "$ROOT" && sha256sum -c payload.sha256 >/dev/null 2>&1) || native "$@"
child=''
stop_child() {
    [ -n "$child" ] || return 0
    kill -TERM "$child" 2>/dev/null || true
    sleep 1
    kill -KILL "$child" 2>/dev/null || true
    wait "$child" 2>/dev/null || true
    child=''
}
trap 'stop_child; exit 143' TERM
trap 'stop_child; exit 130' INT
trap 'stop_child; exit 129' HUP
LD_PRELOAD="$ROOT/libascent_native_qt_overlay.so" "$@" &
child=$!
last='';stalled=0;startup=0;live=0
while kill -0 "$child" 2>/dev/null; do
    state=$(awk '/^State:/ {print $2}' /proc/$child/status 2>/dev/null)
    [ "$state" != Z ] || break
    pid=$(awk -F= '$1=="pid" {print $2}' "$STATUS" 2>/dev/null)
    tick=$(awk -F= '$1=="native_overlay_ms" {print $2}' "$STATUS" 2>/dev/null)
    if [ "$pid" = "$child" ] && [ -n "$tick" ] && [ "$tick" != "$last" ]; then
        last=$tick;stalled=0;live=1
    else
        stalled=$((stalled+1))
    fi
    startup=$((startup+1))
    if { [ "$live" = 0 ] && [ "$startup" -ge 12 ]; } ||
       { [ "$live" = 1 ] && [ "$stalled" -ge 6 ]; }; then
        echo 'ASCENT_NATIVE_FALLBACK heartbeat unavailable' >&2
        stop_child
        touch "$FAIL"
        native "$@"
    fi
    sleep 2
done
wait "$child";result=$?;child=''
[ "$result" -ne 0 ] || exit 0
# One failure disables injection for the rest of this boot. Original executable,
# arguments, fonts, mode requests and vendor supervisor remain authoritative.
echo "ASCENT_NATIVE_FALLBACK child_exit=$result" >&2
touch "$FAIL"
native "$@"
