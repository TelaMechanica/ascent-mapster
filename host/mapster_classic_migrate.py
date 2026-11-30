"""Switch verified Classic startup files while the legacy runtime is stopped."""

from shlex import quote

if __package__:
    from .mapster_classic_unload import LOADED_CHECKSUMS, LOADED_MANIFEST, ROOT, SUPERVISOR
else:
    from mapster_classic_unload import LOADED_CHECKSUMS, LOADED_MANIFEST, ROOT, SUPERVISOR


STAGING = '/usrdata/ascent/.mapster-classic-migration'
SUPERVISOR_LOCK = '/tmp/ascent-native-supervisor'
SUPERVISOR_LEASE = '/tmp/ascent_native_widgets.enable'
LEGACY_SUPERVISOR = 'd8be723e98867b1bfbdde09817ca44de7b2fa577add6070634d5059cc3a2fde8'
LEGACY_MANIFEST = '1ebf316e1b2c75683ed8cbf74a25cc0d929f58966fde4922c68ae088e6aab1b2'
LEGACY_CHECKSUMS = '3d5929425c601b5ea8096051a985effcaf991a43ff282b539f9d88574f67b232'


def migrate_command():
    return f"""set -eu
umask 077
root={quote(ROOT)}
stage={quote(STAGING)}
supervisor_lock={quote(SUPERVISOR_LOCK)}
lease={quote(SUPERVISOR_LEASE)}
lock="$root/.mapster-classic-unload"
files='native-start.sh manifest.json payload.sha256'
approved() {{
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    actual=$(sha256sum "$1") || return 1
    [ "${{actual%% *}}" = "$2" ]
}}
inactive() {{
    for path in "$root/.enabled" "$supervisor_lock" "$lease"; do
        [ ! -e "$path" ] && [ ! -L "$path" ] || return 1
    done
}}
records() {{
    approved "$1/native-start.sh" "$2" &&
    approved "$1/manifest.json" "$3" &&
    approved "$1/payload.sha256" "$4"
}}
payload_matches() {{
    (cd "$root" &&
     while read -r expected name; do approved "$name" "$expected" || exit 1; done < payload.sha256)
}}
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
inactive
mkdir "$lock"
committed=no
changing=no
cleanup() {{
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$committed" = no ] && [ "$changing" = yes ]; then
        set +e
        restored=yes
        for name in $files; do
            mv -f "$lock/original-$name" "$root/$name" || restored=no
        done
        [ "$restored" = yes ] || exit 74
        sync
    fi
    rm -rf "$lock"
    exit "$status"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
if records "$root" {SUPERVISOR} {LOADED_MANIFEST} {LOADED_CHECKSUMS} && payload_matches; then
    echo MAPSTER_CLASSIC_MIGRATED
    exit 0
fi
[ -d "$stage" ] && [ "$(readlink -f "$stage")" = "$stage" ]
records "$stage" {SUPERVISOR} {LOADED_MANIFEST} {LOADED_CHECKSUMS}
records "$root" {LEGACY_SUPERVISOR} {LEGACY_MANIFEST} {LEGACY_CHECKSUMS}
payload_matches
for name in $files; do
    cp -p "$root/$name" "$lock/original-$name"
    cp "$stage/$name" "$lock/next-$name"
done
chmod 755 "$lock/next-native-start.sh"
approved "$lock/next-native-start.sh" {SUPERVISOR}
approved "$lock/next-manifest.json" {LOADED_MANIFEST}
approved "$lock/next-payload.sha256" {LOADED_CHECKSUMS}
inactive
records "$root" {LEGACY_SUPERVISOR} {LEGACY_MANIFEST} {LEGACY_CHECKSUMS}
changing=yes
for name in $files; do mv "$lock/next-$name" "$root/$name"; done
records "$root" {SUPERVISOR} {LOADED_MANIFEST} {LOADED_CHECKSUMS}
payload_matches
sync
committed=yes
echo MAPSTER_CLASSIC_MIGRATED
"""


def migrate(session):
    reply = session.transport.run(migrate_command(), timeout=35)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_MIGRATED':
        return {'ok': True, 'effects': 'MIGRATED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_MIGRATION_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
