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
# Only this migration can create this link. All older writers use mkdir.
# Serialize recovery even when the previous writer died with the link in place.
guard=
if command -v flock >/dev/null; then
    exec 9<"$root"
    flock -n 9 || exit 4
else
    # Without flock, a killed writer requires a reboot to release this tmpfs guard.
    guard="$supervisor_lock.mapster-migration"
    mkdir "$guard" || exit 4
    trap 'rmdir "$guard"' EXIT
fi
gate="$lock"
target=.mapster-transition-v1
lock="$root/$target"
old() {{ records "$root" {LEGACY_SUPERVISOR} {LEGACY_MANIFEST} {LEGACY_CHECKSUMS}; }}
new() {{ records "$root" {SUPERVISOR} {LOADED_MANIFEST} {LOADED_CHECKSUMS}; }}
valid_stage() {{
    [ -d "$stage" ] && [ "$(readlink -f "$stage")" = "$stage" ] &&
    records "$stage" {SUPERVISOR} {LOADED_MANIFEST} {LOADED_CHECKSUMS}
}}
originals() {{
    approved "$lock/original-native-start.sh" {LEGACY_SUPERVISOR} &&
    approved "$lock/original-manifest.json" {LEGACY_MANIFEST} &&
    approved "$lock/original-payload.sha256" {LEGACY_CHECKSUMS}
}}
known() {{ approved "$1" "$2" || approved "$1" "$3"; }}
restore() {{
    inactive && originals &&
    known "$root/native-start.sh" {LEGACY_SUPERVISOR} {SUPERVISOR} &&
    known "$root/manifest.json" {LEGACY_MANIFEST} {LOADED_MANIFEST} &&
    known "$root/payload.sha256" {LEGACY_CHECKSUMS} {LOADED_CHECKSUMS} || return 1
    (cd "$root" &&
     while read -r expected name; do
        [ "$name" = native-start.sh ] || approved "$name" "$expected" || exit 1
     done < "$lock/original-payload.sha256") || return 1
    for name in $files; do
        rm -f "$lock/next-$name" &&
        cp -p "$lock/original-$name" "$lock/next-$name" &&
        inactive && mv -f "$lock/next-$name" "$root/$name" || return 1
    done
    old && payload_matches && sync
}}
clear_transaction() {{
    for name in $files; do
        rm -f "$lock/original-$name" "$lock/next-$name" || return 1
    done
    rmdir "$lock" && sync && rm "$gate"
}}
inactive
if [ -L "$gate" ]; then
    [ "$(readlink "$gate")" = "$target" ]
else
    [ ! -e "$gate" ] && [ ! -e "$lock" ] && [ ! -L "$lock" ] || exit 4
    if new; then payload_matches; else old && payload_matches && valid_stage || exit 1; fi
    ln -sT "$target" "$gate"
fi
[ ! -L "$lock" ]
if [ ! -e "$lock" ]; then mkdir "$lock"; fi
[ -d "$lock" ]
for path in "$lock"/* "$lock"/.[!.]* "$lock"/..?*; do
    if [ ! -e "$path" ] && [ ! -L "$path" ]; then continue; fi
    [ -f "$path" ] && [ ! -L "$path" ]
    case "${{path##*/}}" in
      original-native-start.sh|original-manifest.json|original-payload.sha256|next-native-start.sh|next-manifest.json|next-payload.sha256) ;;
      *) exit 4 ;;
    esac
done
inactive
if new; then
    payload_matches
    sync
    clear_transaction
    echo MAPSTER_CLASSIC_MIGRATED
    exit 0
fi
if ! old; then restore || exit 74; fi
payload_matches
sync
for name in $files; do rm -f "$lock/original-$name" "$lock/next-$name"; done
changing=no
cleanup() {{
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$changing" = yes ]; then restore || status=74; fi
    if [ "$status" != 74 ]; then clear_transaction || status=74; fi
    if [ -n "$guard" ]; then rmdir "$guard"; fi
    exit "$status"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
valid_stage
for name in $files; do
    cp -p "$root/$name" "$lock/original-$name"
    cp "$stage/$name" "$lock/next-$name"
done
originals
chmod 755 "$lock/next-native-start.sh"
approved "$lock/next-native-start.sh" {SUPERVISOR}
approved "$lock/next-manifest.json" {LOADED_MANIFEST}
approved "$lock/next-payload.sha256" {LOADED_CHECKSUMS}
sync
inactive
old
changing=yes
for name in $files; do inactive; mv "$lock/next-$name" "$root/$name"; done
new
payload_matches
sync
changing=no
echo MAPSTER_CLASSIC_MIGRATED
"""


def migrate(session):
    reply = session.transport.run(migrate_command(), timeout=35)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_MIGRATED':
        return {'ok': True, 'effects': 'MIGRATED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_MIGRATION_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
