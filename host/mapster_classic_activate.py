"""Activate and verify the migrated Classic native widget supervisor."""

from shlex import quote

if __package__:
    from .mapster_classic_migrate import SUPERVISOR_LEASE, SUPERVISOR_LOCK
    from .mapster_classic_unload import LOADED_CHECKSUMS, LOADED_MANIFEST, MARKER, PROC, ROOT, SUPERVISOR
else:
    from mapster_classic_migrate import SUPERVISOR_LEASE, SUPERVISOR_LOCK
    from mapster_classic_unload import LOADED_CHECKSUMS, LOADED_MANIFEST, MARKER, PROC, ROOT, SUPERVISOR


def activation_command():
    return f"""set -eu
umask 077
root={quote(ROOT)}
marker={quote(MARKER)}
lease={quote(SUPERVISOR_LEASE)}
supervisor_lock={quote(SUPERVISOR_LOCK)}
proc={quote(PROC)}
enabled="$root/.enabled"
lock="$root/.mapster-classic-unload"
approved() {{
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    actual=$(sha256sum "$1") || return 1
    [ "${{actual%% *}}" = "$2" ]
}}
runtime_ready() {{
    [ -f "$lease" ] && [ ! -L "$lease" ] || return 1
    map=no picker=no overlay=no bridge=no
    for entry in "$proc"/[0-9]*/exe; do
        target=$(readlink "$entry" 2>/dev/null) || continue
        case "$target" in
            "$root/ascent_map_engine") map=yes ;;
            "$root/ascent_picker_rt") picker=yes ;;
            "$root/ascent_picker_overlay") overlay=yes ;;
            "$root/ascent_runtime_bridge") bridge=yes ;;
        esac
    done
    [ "$map:$picker:$overlay:$bridge" = yes:yes:yes:yes ]
}}
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
mkdir "$lock"
started=no
committed=no
cleanup() {{
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$started" = yes ] && [ "$committed" = no ]; then
        sh "$root/native-start.sh" stop || exit 74
    fi
    rmdir "$lock"
    exit "$status"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
approved "$root/native-start.sh" {SUPERVISOR}
approved "$root/manifest.json" {LOADED_MANIFEST}
approved "$root/payload.sha256" {LOADED_CHECKSUMS}
(cd "$root" &&
 while read -r expected name; do approved "$name" "$expected" || exit 1; done < payload.sha256)
[ ! -e "$marker" ] && [ ! -L "$marker" ] || exit 1
[ ! -L "$enabled" ]
if [ -f "$enabled" ] && runtime_ready; then
    echo MAPSTER_CLASSIC_ACTIVATED
    exit 0
fi
for path in "$enabled" "$supervisor_lock" "$lease"; do
    [ ! -e "$path" ] && [ ! -L "$path" ] || exit 1
done
state=${{marker%/*}}
parent=${{state%/*}}
[ -d "$parent" ] && [ "$(readlink -f "$parent")" = "$parent" ] || exit 1
if [ ! -e "$state" ] && [ ! -L "$state" ]; then mkdir "$state"; fi
[ -d "$state" ] && [ "$(readlink -f "$state")" = "$state" ] || exit 1
(set -C; : > "$enabled")
started=yes
sh "$root/native-start.sh" start
attempt=0
until runtime_ready; do
    [ "$attempt" -lt 10 ] || exit 1
    sleep 1
    attempt=$((attempt+1))
done
sync
committed=yes
echo MAPSTER_CLASSIC_ACTIVATED
"""


def activate(session):
    reply = session.transport.run(activation_command(), timeout=45)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_ACTIVATED':
        return {'ok': True, 'effects': 'ACTIVATED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_ACTIVATION_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
