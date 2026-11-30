"""Restore stock Classic startup after verifying Mapster is unloaded."""

from shlex import quote

if __package__:
    from . import mapster_classic_boot as display
    from . import mapster_classic_observer_boot as observer
    from .mapster_classic_inventory import MARKER, ROOT
    from .mapster_classic_stock_lifecycle import UNLOADED_CHECKSUMS, UNLOADED_MANIFEST
else:
    import mapster_classic_boot as display
    import mapster_classic_observer_boot as observer
    from mapster_classic_inventory import MARKER, ROOT
    from mapster_classic_stock_lifecycle import UNLOADED_CHECKSUMS, UNLOADED_MANIFEST


def detach_command():
    return f"""set -eu
umask 077
root={quote(ROOT)}
marker={quote(MARKER)}
gui={quote(display.GUI)}
ground={quote(observer.LAUNCHER)}
parent=${{gui%/*}}
lock="$root/.mapster-classic-unload"
stage=''
change_gui=no
change_ground=no
committed=no
approved() {{
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    digest=$(sha256sum "$1") || return 1
    [ "${{digest%% *}}" = "$2" ]
}}
cleanup() {{
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$committed" = no ]; then
        set +e
        restored=yes
        if [ "$change_gui" = yes ]; then mv -f "$stage/old-gui" "$gui" || restored=no; fi
        if [ "$change_ground" = yes ]; then mv -f "$stage/old-ground" "$ground" || restored=no; fi
        sync
        [ "$restored" = yes ] || exit 74
    fi
    if [ -n "$stage" ]; then rm -rf "$stage" || exit 74; fi
    rmdir "$lock"
    exit "$status"
}}
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
[ -d "$parent" ] && [ "$(readlink -f "$parent")" = "$parent" ] &&
[ "${{ground%/*}}" = "$parent" ] || exit 1
mkdir "$lock"
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
[ -f "$marker" ] && [ ! -L "$marker" ]
[ ! -e "$root/ascent_map_engine" ] && [ ! -L "$root/ascent_map_engine" ]
approved "$root/manifest.json" {UNLOADED_MANIFEST}
approved "$root/payload.sha256" {UNLOADED_CHECKSUMS}
(cd "$root" &&
 while read -r expected name; do approved "$name" "$expected" || exit 1; done < payload.sha256)
[ -x "$gui" ] && [ -x "$ground" ]
stage=$(mktemp -d "$parent/.mapster-restore.XXXXXX")
prepare() {{
    name=$1
    path=$2
    backup=$3
    original=$4
    patched=$5
    if approved "$path" "$original"; then return 0; fi
    approved "$path" "$patched" && approved "$backup" "$original" || return 1
    cp -p "$path" "$stage/old-$name"
    cp -p "$path" "$stage/next-$name"
    cat "$backup" > "$stage/next-$name"
    approved "$stage/next-$name" "$original"
}}
apply() {{
    name=$1
    path=$2
    patched=$3
    [ ! -e "$stage/next-$name" ] && return 0
    approved "$path" "$patched" || return 1
    case "$name" in gui) change_gui=yes ;; ground) change_ground=yes ;; esac
    mv -f "$stage/next-$name" "$path"
}}
prepare gui "$gui" "$root/gui_run.original.sh" {display.STOCK_GUI} {display.FILES['gui_run.native.sh']}
prepare ground "$ground" "$root/fpv_gnd_run.original.sh" {observer.STOCK_LAUNCHER} {observer.OBSERVER_LAUNCHER}
apply gui "$gui" {display.FILES['gui_run.native.sh']}
apply ground "$ground" {observer.OBSERVER_LAUNCHER}
approved "$gui" {display.STOCK_GUI}
approved "$ground" {observer.STOCK_LAUNCHER}
sync
committed=yes
echo MAPSTER_CLASSIC_STARTUP_RESTORED
"""


def detach_stock(session):
    reply = session.transport.run(detach_command(), timeout=45)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_STARTUP_RESTORED':
        return {'ok': True, 'effects': 'STARTUP_RESTORED', 'reboot_required': True}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_STARTUP_RESTORE_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
