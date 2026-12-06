#!/bin/sh
# Mapster-owned supervisor. It never opens the serial port or modifies Picker.
# A lock directory prevents two Mapster startup invocations from starting two
# transmitters. After an unclean supervisor death, require a receiver restart
# or an explicit ownership check before removing its lock.
set -u
daemon=/usrdata/ascent/ownship/ascent_ownship
unloaded=/usrdata/ascent/widget_state/mapster.unloaded
lock=/tmp/ascent_ownship_supervisor.lock
child=
stopping=0
umask 077
mkdir "$lock" 2>/dev/null || exit 0
stop() {
    stopping=1
    if [ -n "$child" ]; then kill -TERM "$child" 2>/dev/null || :; fi
}
cleanup() {
    stop
    if [ -n "$child" ]; then wait "$child" 2>/dev/null || :; fi
    rm -f "$lock/pid"
    rmdir "$lock" 2>/dev/null || :
}
trap cleanup EXIT
trap 'stop' TERM INT HUP
printf '%s\n' "$$" > "$lock/pid" || exit 1
while [ "$stopping" -eq 0 ]; do
    [ ! -e "$unloaded" ] && [ ! -L "$unloaded" ] || break
    "$daemon" & child=$!
    while kill -0 "$child" 2>/dev/null; do
        if [ -e "$unloaded" ] || [ -L "$unloaded" ]; then stop; break; fi
        sleep 1
    done
    wait "$child" 2>/dev/null || :
    child=
    [ "$stopping" -eq 0 ] || break
    sleep 2
done
