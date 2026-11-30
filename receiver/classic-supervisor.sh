#!/bin/sh
# Classic revision 12 supervisor candidate. Keep the shared runtime active
# when Mapster is suppressed. Bench fixtures exercise the supervise path.
ROOT=/usrdata/ascent/native-widgets-v1
LOCK=/tmp/ascent-native-supervisor
LEASE=/tmp/ascent_native_widgets.enable
MAPSTER_UNLOADED=/usrdata/ascent/widget_state/mapster.unloaded
case "$1" in
 stop)
    rm -f "$ROOT/.enabled" "$LEASE"
    [ -d "$LOCK" ] || exit 0
    old=$(cat "$LOCK/pid" 2>/dev/null)
    case "$old" in ''|*[!0-9]*) exit 1;; esac
    kill -0 "$old" 2>/dev/null || exit 0
    cmd=$(tr '\000' ' ' < /proc/$old/cmdline 2>/dev/null)
    [ "$cmd" = "/bin/sh $ROOT/native-start.sh supervise " ] || exit 1
    kill -TERM "$old"
    i=0
    while kill -0 "$old" 2>/dev/null && [ "$i" -lt 10 ]; do
        [ "$(awk '/^State:/ {print $2}' /proc/$old/status 2>/dev/null)" != Z ] || exit 0
        sleep 1;i=$((i+1))
    done
    kill -0 "$old" 2>/dev/null && exit 1
    exit 0 ;;
 start)
    [ -f "$ROOT/.enabled" ] || exit 0
    [ "$(sha256sum /tmp/fpvdata/bin/GlassesUI | cut -d ' ' -f 1)" = 4da6a97374139187246fd7b0869720ccafb5c8cf531951d72a5c1c03b5022b06 ] || exit 1
    (cd "$ROOT" && sha256sum -c payload.sha256 >/dev/null 2>&1) || exit 1
    if [ -d "$LOCK" ]; then
        old=$(cat "$LOCK/pid" 2>/dev/null)
        case "$old" in ''|*[!0-9]*) exit 0;; esac
        if kill -0 "$old" 2>/dev/null; then exit 0; fi
        rm -f "$LOCK/pid";rmdir "$LOCK" || exit 1
    fi
    mkdir "$LOCK" || exit 0
    /bin/sh "$ROOT/native-start.sh" supervise </dev/null >/tmp/ascent_native_supervisor.log 2>&1 &
    exit 0 ;;
 supervise) ;;
 *) exit 2 ;;
esac
echo $$ > "$LOCK/pid"
rt='';picker='';map='';bridge=''
stop_owned() {
    [ -n "$1" ] || return 0
    kill -TERM "$1" 2>/dev/null || true
    sleep 1
    kill -KILL "$1" 2>/dev/null || true
    wait "$1" 2>/dev/null || true
}
cleanup() {
    trap - EXIT HUP INT TERM
    rm -f "$LEASE"
    stop_owned "$picker";stop_owned "$rt";stop_owned "$map";stop_owned "$bridge"
    rm -f "$LOCK/pid";rmdir "$LOCK" 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 143' TERM
trap 'exit 130' INT
trap 'exit 129' HUP
mkdir -p "$ROOT/layout"
for f in ascent_picker_geom ascent_picker_size ascent_overlay_geom ascent_map_size ascent_overlay_visible ascent_map_opacity ascent_map_zoom; do
    [ ! -f "$ROOT/layout/$f" ] || cp "$ROOT/layout/$f" "/tmp/$f"
done
[ -f /tmp/ascent_picker_geom ] || echo '80 500' > /tmp/ascent_picker_geom
[ -f /tmp/ascent_picker_size ] || echo '960 96' > /tmp/ascent_picker_size
[ -f /tmp/ascent_overlay_geom ] || echo '50 50' > /tmp/ascent_overlay_geom
[ -f /tmp/ascent_map_size ] || echo '560 340' > /tmp/ascent_map_size
while [ -f "$ROOT/.enabled" ]; do
    for role in rt picker map bridge; do
        eval 'pid=$'"$role"
        if [ "$role" = map ] && [ -f "$MAPSTER_UNLOADED" ]; then
            stop_owned "$map"
            map=''
            continue
        fi
        if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null &&
           [ "$(awk '/^State:/ {print $2}' /proc/$pid/status 2>/dev/null)" != Z ]; then continue; fi
        [ -z "$pid" ] || wait "$pid" 2>/dev/null || true
        case "$role" in
          rt) "$ROOT/ascent_picker_rt" >>/tmp/ascent_picker_native.log 2>&1 & rt=$!;;
          picker) "$ROOT/ascent_picker_overlay" >>/tmp/ascent_picker_overlay_native.log 2>&1 & picker=$!;;
          map) ASCENT_MAP_W=560 ASCENT_MAP_H=340 ASCENT_TILE_SLOTS=24 "$ROOT/ascent_map_engine" >>/tmp/ascent_map_native.log 2>&1 & map=$!;;
          bridge) "$ROOT/ascent_runtime_bridge" -b 192.168.3.102 -p 50140 -f >>/tmp/ascent_bridge_native.log 2>&1 & bridge=$!;;
        esac
    done
    touch "$LEASE"
    for f in ascent_picker_geom ascent_picker_size ascent_overlay_geom ascent_map_size ascent_overlay_visible ascent_map_opacity ascent_map_zoom; do
        if [ -f "/tmp/$f" ] && ! cmp -s "/tmp/$f" "$ROOT/layout/$f"; then
            cp "/tmp/$f" "$ROOT/layout/$f.new" && mv "$ROOT/layout/$f.new" "$ROOT/layout/$f"
        fi
    done
    sleep 3
done
