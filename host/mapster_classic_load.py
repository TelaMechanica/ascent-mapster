"""Restore the Classic Mapster engine from a verified receiver staging directory."""

import shlex

if __package__:
    from .mapster_classic_unload import (
        ENGINE, LOADED_CHECKSUMS, LOADED_MANIFEST, MARKER, ROOT, SUPERVISOR,
        UNLOADED_CHECKSUMS, UNLOADED_MANIFEST,
    )
else:
    from mapster_classic_unload import (
        ENGINE, LOADED_CHECKSUMS, LOADED_MANIFEST, MARKER, ROOT, SUPERVISOR,
        UNLOADED_CHECKSUMS, UNLOADED_MANIFEST,
    )

STAGING = '/usrdata/ascent/.mapster-classic-load'


def restore_command():
    root, marker, staging = map(shlex.quote, (ROOT, MARKER, STAGING))
    return f"""set -eu
umask 077
root={root}
marker={marker}
stage={staging}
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
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
[ -d "$state" ] && [ "$(readlink -f "$state")" = "$state" ] || exit 1
mkdir "$lock" || exit 1
installed=no
cleanup() {{
    result=$?
    trap - EXIT HUP INT TERM
    if [ -f "$marker" ] && [ ! -L "$marker" ]; then
        set +e
        restored=yes
        if [ "$installed" = yes ]; then rm -f "$engine" || restored=no; fi
        for name in manifest.json payload.sha256; do
            if [ -f "$lock/original-$name" ]; then
                mv -f "$lock/original-$name" "$root/$name" || restored=no
            fi
        done
        [ "$restored" = yes ] || exit 74
    fi
    rm -rf "$lock"
    exit "$result"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
if [ ! -e "$marker" ] && [ ! -L "$marker" ] &&
    control_matches {LOADED_MANIFEST} {LOADED_CHECKSUMS}; then
    echo MAPSTER_CLASSIC_RESTORED
    exit 0
fi
[ -f "$marker" ] && [ ! -L "$marker" ] || exit 1
[ ! -e "$engine" ] && [ ! -L "$engine" ] || exit 1
[ -d "$stage" ] && [ "$(readlink -f "$stage")" = "$stage" ] || exit 1
approved "$stage/ascent_map_engine" {ENGINE}
approved "$stage/manifest.json" {LOADED_MANIFEST}
approved "$stage/payload.sha256" {LOADED_CHECKSUMS}
cp "$stage/ascent_map_engine" "$lock/engine"
cp "$stage/manifest.json" "$lock/manifest"
cp "$stage/payload.sha256" "$lock/checksums"
approved "$lock/engine" {ENGINE}
approved "$lock/manifest" {LOADED_MANIFEST}
approved "$lock/checksums" {LOADED_CHECKSUMS}
control_matches {UNLOADED_MANIFEST} {UNLOADED_CHECKSUMS}
cp -p "$root/manifest.json" "$lock/original-manifest.json"
cp -p "$root/payload.sha256" "$lock/original-payload.sha256"
chmod 755 "$lock/engine"
installed=yes
mv "$lock/engine" "$engine"
mv "$lock/manifest" "$root/manifest.json"
mv "$lock/checksums" "$root/payload.sha256"
control_matches {LOADED_MANIFEST} {LOADED_CHECKSUMS}
sync
rm "$marker"
echo MAPSTER_CLASSIC_RESTORED
"""


def load(session):
    reply = session.transport.run(restore_command(), timeout=35)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_RESTORED':
        return {'ok': True, 'effects': 'RESTORED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_RESTORE_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
