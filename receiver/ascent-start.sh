#!/bin/sh
# Ascent map widget -- boot start. Runs ON the VRX, from /etc/init.d/S99zascent.
#
# WHAT THIS REPLACES. Everything used to live in /tmp, which is tmpfs: every
# reboot wiped the engine, the bridge, the overlay and the map, and the operator
# re-pushed four files by hand. This makes the install survive a power cycle.
#
# IT IS DESIGNED TO FAIL BACK TO STOCK. Nothing here is required for the VRX to
# work. Every step checks before it acts, and if ANY check fails the script
# exits without touching the display -- `app_monitor.sh` then finds GlassesUI
# missing or already running and the unit behaves exactly as it does today.
# That matters more than the feature: this box has no UART and no JTAG.
#
# WHY IT RELAUNCHES GlassesUI. The overlay is an LD_PRELOAD, so it can only be
# applied at process start, and S99ar8030 starts GlassesUI itself on line 244.
# Editing that stock file is not allowed, so this waits for the stock process,
# stops it once, and starts it again with the preload. `app_monitor.sh` only
# restarts GlassesUI when `pidof` finds nothing, so a running one is left alone.
# If our relaunch fails, app_monitor puts the stock one back within three
# cycles -- the worst outcome is a stock VRX.

ROOT=${ASCENT_ROOT_DIR:-/opt/ascent}
LOG=$ROOT/var/start.log
BIN=$ROOT/bin
MANIFEST=$ROOT/ascent.manifest

log() { echo "$(date '+%H:%M:%S') $*" >> "$LOG" 2>/dev/null; }

# ---- widget layout persistence ---------------------------------------------
# The bridge writes widget position, size, opacity, zoom and visibility to small
# control files under /tmp, which the overlay and engine poll. /tmp is tmpfs, so
# EVERY power cycle wipes them and the map overlay comes back at its built-in
# default -- top-left corner, fully opaque -- ignoring the operator's saved
# layout. Nothing re-pushed them: APPLY is a live /tmp write and a reboot with
# no PC attached had no way to recover the layout.
#
# These helpers mirror the control files to the persistent install tree
# (/usrdata/ascent/widget_state, retained independently of rootfs firmware files)
# and restore them into /tmp on boot, before the producers start. It is
# general over the whole widget set and purely file copies -- no device command,
# no stock file touched. Missing files are skipped, so it is safe on a unit that
# has never had a layout applied.
ASCENT_TMP=${ASCENT_TMP:-/tmp}
STATE=${ASCENT_WIDGET_STATE:-/usrdata/ascent/widget_state}
PERSIST_PID=$ROOT/var/widget-persist.pid
PERSIST_INTERVAL=${ASCENT_PERSIST_INTERVAL:-10}
# The map overlay (geom/size/opacity/zoom/visibility) and the picker overlay
# geometry. Adding a widget to the framework is adding its control file here.
WIDGET_CONTROL_FILES="ascent_overlay_geom ascent_map_size ascent_map_opacity ascent_map_zoom ascent_overlay_visible ascent_picker_geom"

# Copy only when the bytes differ, through a temp + atomic rename: a power cut
# mid-write cannot leave a half-written state file, and unchanged flash is not
# rewritten every tick.
copy_if_changed() {
    src=$1; dst=$2
    [ -f "$src" ] || return 0
    new=$(cat "$src" 2>/dev/null)
    old=
    [ -f "$dst" ] && old=$(cat "$dst" 2>/dev/null)
    [ "$new" = "$old" ] && return 0
    cp "$src" "$dst.new" 2>/dev/null && mv -f "$dst.new" "$dst" 2>/dev/null
}

snapshot_widget_state() {
    mkdir -p "$STATE" 2>/dev/null || return 0
    for f in $WIDGET_CONTROL_FILES; do
        copy_if_changed "$ASCENT_TMP/$f" "$STATE/$f"
    done
}

restore_widget_state() {
    for f in $WIDGET_CONTROL_FILES; do
        if [ -f "$STATE/$f" ]; then
            copy_if_changed "$STATE/$f" "$ASCENT_TMP/$f"
        elif [ -f "$ROOT/var/widget_state/$f" ]; then
            # Read-through migration from previous installations, without
            # replacing a newer persistent preference.
            copy_if_changed "$ROOT/var/widget_state/$f" "$ASCENT_TMP/$f"
        fi
    done
}

# Test / maintenance entry points. S99zascent calls this script with no
# argument and falls through to the boot path below; the named forms let the
# snapshot loop and the test suite exercise one step with no boot side effects.
case "$1" in
  snapshot-once) snapshot_widget_state; exit 0 ;;
  restore-once)  restore_widget_state;  exit 0 ;;
esac

mkdir -p "$ROOT/var" 2>/dev/null
: > "$LOG" 2>/dev/null
log "ascent-start begin"

# ---- refuse to run a damaged install ---------------------------------------
# Every shipped file is hashed at install time. A truncated binary from a
# half-finished copy must not be LD_PRELOADed into the display process.
if [ ! -f "$MANIFEST" ]; then log "no manifest; nothing installed"; exit 0; fi
if ! command -v sha256sum >/dev/null 2>&1; then log "no sha256sum; refusing"; exit 0; fi
if ! ( cd "$ROOT" && sha256sum -c -s ascent.manifest ); then
    log "MANIFEST MISMATCH -- refusing to start anything; unit stays stock"
    exit 0
fi
log "manifest verified"

# ---- restore the saved widget layout BEFORE the producers start ------------
# So the map overlay's first geometry/size/opacity poll already reads the
# operator's saved values instead of the top-left/opaque default. Absent state
# (a unit that has never had a layout applied) simply leaves the defaults.
restore_widget_state
log "widget layout restored from $STATE"

# Keep the persistent copy in step with whatever the bridge (a PC APPLY) or the
# goggles themselves write to the control files, so the NEXT reboot restores the
# current layout. Single instance, guarded by a live pid -- no new process if an
# earlier run already left one going.
oldpid=$(cat "$PERSIST_PID" 2>/dev/null)
if [ -n "$oldpid" ] && [ -d "/proc/$oldpid" ]; then
    log "widget-persist already running (pid $oldpid)"
else
    # The installer captures stdout. A persistent child must not retain that
    # pipe, or command substitution waits forever after this script exits.
    ( while :; do snapshot_widget_state; sleep "$PERSIST_INTERVAL"; done ) </dev/null >> "$LOG" 2>&1 &
    echo $! > "$PERSIST_PID" 2>/dev/null
    log "widget-persist started (pid $!)"
fi

# ---- our own processes: free to start, nothing depends on them -------------
start_one() {
    started_pid=
    name=$1; shift
    if [ ! -x "$BIN/$name" ]; then log "missing $name"; return 1; fi
    if pidof "$name" >/dev/null 2>&1; then log "$name already running"; return 0; fi
    "$BIN/$name" "$@" >> "$ROOT/var/$name.log" 2>&1 &
    started_pid=$!
    log "started $name"
}

# The independent init hook can finish while this launcher is still starting.
# Notify that same verified hook after our engine has executed. Its supervisor
# owns duplicate prevention and the persistent unload marker remains authoritative.
notify_ownship() {
    hook=/etc/init.d/S99zmapster-ownship
    [ -f "$hook" ] && [ ! -L "$hook" ] && [ -x "$hook" ] || return 0
    if [ -n "$1" ]; then
        # This deadline starts after fork, independently of time spent in boot
        # before the renderer was launched. No wait is needed for an existing engine.
        remaining=30
        while [ "$(readlink "/proc/$1/exe" 2>/dev/null)" != "$BIN/ascent_map_engine" ]; do
            [ -d "/proc/$1" ] && [ "$remaining" -gt 0 ] || return 1
            [ ! -e "$STATE/mapster.unloaded" ] && [ ! -L "$STATE/mapster.unloaded" ] || return 0
            remaining=$((remaining - 1))
            sleep 1
        done
    fi
    [ ! -e "$STATE/mapster.unloaded" ] && [ ! -L "$STATE/mapster.unloaded" ] || return 0
    [ -f "$hook" ] && [ ! -L "$hook" ] && [ -x "$hook" ] || return 1
    digest=$(sha256sum "$hook") || return 1
    [ "${digest%% *}" = 1949c7390853b5f8c2433be7914e9fb9ebf06e1f8e0a97a87dfc53809605a388 ] || return 1
    sh "$hook" start
}

start_one ascent_runtime_bridge -f
if [ ! -e "$STATE/mapster.unloaded" ] && [ ! -L "$STATE/mapster.unloaded" ]; then
    if start_one ascent_map_engine; then
        ( notify_ownship "$started_pid" || log "Ownship startup handoff unavailable" ) </dev/null >> "$LOG" 2>&1 &
    fi
fi
start_one ascent_picker_overlay

# ---- the overlay, which needs the display process restarted ----------------
SHIM=$BIN/libascent_frame_overlay.so
[ ! -f "$STATE/mapster.unloaded" ] || { log "Mapster unloaded; shared service retained"; exit 0; }
if [ ! -f "$SHIM" ]; then log "no overlay; leaving the display alone"; exit 0; fi

# Do not attach the overlay until there is a map to show, or the operator has
# asked for it anyway. A fresh install has nothing loaded, and putting a blank
# overlay on the glasses the moment the service is installed was reported as
# confusing -- the operator wants it to appear once there is a map, or on
# demand via Ascent Control's SHOW MAP NOW. SD_DATASET is the pre-c81da64
# control-file location: a unit deployed before that fix may still have its
# control file there instead of under $ROOT/var.
SD_DATASET=/usrdata/record/ascent/mapster/dataset
if [ ! -f "$ROOT/var/dataset" ] && [ ! -f "$SD_DATASET" ] && [ ! -f "$ROOT/var/show_map" ] &&
   ! grep -qx show "$STATE/ascent_overlay_visible" 2>/dev/null; then
    log "no map loaded yet and no show_map override; leaving the display alone"
    echo "NO_MAP_YET"
    exit 0
fi

# Wait for the stock GlassesUI that S99ar8030 started. Bounded: if it never
# appears, something is wrong with the unit and we must not add to it.
i=0
while [ $i -lt 40 ]; do
    pidof GlassesUI >/dev/null 2>&1 && break
    i=$((i + 1)); sleep 1
done
if ! pidof GlassesUI >/dev/null 2>&1; then
    log "GlassesUI never appeared; leaving the display alone"; exit 0
fi

# Already running THE INSTALLED overlay? Then there is nothing to do.
#
# "An overlay is loaded" is not the same question, and treating it as the same
# is how an update silently failed to take: replacing the .so creates a NEW
# inode, the running process keeps the old one mapped, and /proc/PID/maps goes
# on printing the same PATH. The fix sat on disk for an hour while the old
# code ran. Compare INODES, not paths.
# busybox on this unit has no stat(1); ls -i is what is available.
want_inode=$(ls -i "$SHIM" 2>/dev/null | awk '{print $1}')
for p in $(pidof GlassesUI); do
    # maps lines are: addr perms offset dev INODE path
    have_inode=$(awk '/ascent_frame_overlay/ {print $5; exit}' "/proc/$p/maps" 2>/dev/null)
    [ -z "$have_inode" ] && continue
    if [ -n "$want_inode" ] && [ "$have_inode" = "$want_inode" ]; then
        log "overlay already loaded (inode $have_inode)"; exit 0
    fi
    log "overlay is STALE (running inode $have_inode, installed $want_inode) - relaunching"
done

ARGS=$(tr '\0' ' ' < "/proc/$(pidof GlassesUI | cut -d' ' -f1)/cmdline" 2>/dev/null)
ARGS=${ARGS#*GlassesUI }
log "relaunching GlassesUI with the overlay, args: $ARGS"
kill $(pidof GlassesUI) 2>/dev/null

# START AS SOON AS THE OLD ONE IS GONE, NOT AFTER A FIXED SLEEP.
# app_monitor.sh relaunches a STOCK GlassesUI after three one-second misses, and
# the old fixed `sleep 2` plus however long the old process took to exit was
# close enough to three that a bench run saw the stock copy slip into the gap
# (PHASE2F_RUNTIME_TRANSPORT.md). Polling for the exit and launching at once
# keeps the gap to about a second.
i=0
while [ $i -lt 5 ] && pidof GlassesUI >/dev/null 2>&1; do
    i=$((i + 1)); sleep 1
done

export QT_QPA_PLATFORM=linuxfb:size=1920x1080
export QT_QPA_FB_CUSTOM=1
LD_PRELOAD=$SHIM /ar8030soc/GlassesUI $ARGS >> "$ROOT/var/glassesui.log" 2>&1 &
sleep 5

# "A GlassesUI is running" is not "OURS is running". If app_monitor won the race
# the process is a stock one and the old message said "running with overlay"
# about it. Ask the process whether the overlay is mapped.
on=0
for p in $(pidof GlassesUI); do
    grep -q ascent_frame_overlay "/proc/$p/maps" 2>/dev/null && on=1
done
if [ $on = 1 ]; then
    log "GlassesUI running with overlay"
elif pidof GlassesUI >/dev/null 2>&1; then
    # A stock copy is up. Say so rather than retry: a retry loop against the
    # display is how a bad build blanks a unit. Running this script again is
    # the retry, and it is the operator's or the application's call.
    log "OVERLAY NOT ATTACHED -- a stock GlassesUI is running (app_monitor won the race?)"
else
    log "RELAUNCH FAILED -- app_monitor will restore stock GlassesUI"
fi
log "ascent-start done"
