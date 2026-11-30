"""Classic Mapster engine removal under the reviewed shared supervisor."""

import shlex

if __package__:
    from .mapster_classic_inventory import MARKER, PROC, ROOT
else:
    from mapster_classic_inventory import MARKER, PROC, ROOT


ENGINE = '914fec10502d3eeb99cee9b99f5b7fd31535ef59b07038d15cbb471316881ebe'
SUPERVISOR = 'b81b9ae3432516a930c87d6aea66508d922861cc1c2530f2b7c454034e49d268'
LOADED_MANIFEST = '8b80d27be572bbb425e6f822d31ee76e24c7c46ba560ee4f7adb2fae337e1545'
LOADED_CHECKSUMS = '4dde77b14f9da7b6c84ed61dd70bd63f38546964b7664bb9e176bf617fcd0c82'
UNLOADED_MANIFEST = 'fe5edcb574cba9a61453cee39bd165db264db3e539a757cc52ca3f4bdb21e048'
UNLOADED_CHECKSUMS = '8f6c6086fcf4d693cc5f2c1b192032451b1e7cbcb7c9925e7db37f0ca7febf67'


def unload_command():
    root, marker, proc = map(shlex.quote, (ROOT, MARKER, PROC))
    return f"""set -eu
umask 077
root={root}
marker={marker}
proc={proc}
engine="$root/ascent_map_engine"
state=${{marker%/*}}
lock="$root/.mapster-classic-unload"
approved() {{
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    digest=$(sha256sum "$1") || return 1
    [ "${{digest%% *}}" = "$2" ]
}}
control_matches() {{
    approved "$root/native-start.sh" {SUPERVISOR} &&
    approved "$root/manifest.json" "$1" &&
    approved "$root/payload.sha256" "$2" &&
    (cd "$root" &&
     while read -r expected name; do approved "$name" "$expected" || exit 1; done < payload.sha256)
}}
engine_stopped() {{
    for entry in "$proc"/[0-9]*/exe; do
        target=$(readlink "$entry" 2>/dev/null) || continue
        case "$target" in "$engine"|"$engine (deleted)") return 1 ;; esac
    done
    return 0
}}
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
[ -d "$state" ] && [ "$(readlink -f "$state")" = "$state" ] || exit 1
mkdir "$lock" || exit 1
committed=no
marked=no
cleanup() {{
    result=$?
    trap - EXIT HUP INT TERM
    if [ "$committed" = no ]; then
        set +e
        restored=yes
        for name in ascent_map_engine manifest.json payload.sha256; do
            if [ -f "$lock/original-$name" ]; then
                mv -f "$lock/original-$name" "$root/$name" || restored=no
            fi
        done
        [ "$restored" = yes ] || exit 74
        if [ "$marked" = yes ]; then rm -f "$marker" || exit 74; fi
    fi
    rm -rf "$lock"
    exit "$result"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
[ ! -L "$marker" ]
if [ -f "$marker" ] && [ ! -e "$engine" ] && [ ! -L "$engine" ] &&
    control_matches {UNLOADED_MANIFEST} {UNLOADED_CHECKSUMS} && engine_stopped; then
    echo MAPSTER_CLASSIC_REMOVED
    exit 0
fi
[ ! -e "$marker" ]
approved "$engine" {ENGINE}
control_matches {LOADED_MANIFEST} {LOADED_CHECKSUMS}
awk '!/^    "ascent_map_engine": /' "$root/manifest.json" > "$lock/manifest"
awk '$2 != "ascent_map_engine"' "$root/payload.sha256" > "$lock/checksums"
approved "$lock/manifest" {UNLOADED_MANIFEST}
approved "$lock/checksums" {UNLOADED_CHECKSUMS}
(set -C; : > "$marker")
marked=yes
attempt=0
until engine_stopped; do
    [ "$attempt" -lt 12 ] || exit 1
    sleep 1
    attempt=$((attempt+1))
done
control_matches {LOADED_MANIFEST} {LOADED_CHECKSUMS}
cp -p "$root/manifest.json" "$lock/original-manifest.json"
cp -p "$root/payload.sha256" "$lock/original-payload.sha256"
mv "$engine" "$lock/original-ascent_map_engine"
mv "$lock/manifest" "$root/manifest.json"
mv "$lock/checksums" "$root/payload.sha256"
control_matches {UNLOADED_MANIFEST} {UNLOADED_CHECKSUMS}
engine_stopped
sync
committed=yes
echo MAPSTER_CLASSIC_REMOVED
"""


def unload(session):
    reply = session.transport.run(unload_command(), timeout=35)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_REMOVED':
        return {'ok': True, 'effects': 'REMOVED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_REMOVAL_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
