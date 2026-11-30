"""Attach the reviewed Classic launcher while retaining an exact stock backup."""

from shlex import quote

if __package__:
    from .mapster_classic_stock_install import FILES, ROOT
else:
    from mapster_classic_stock_install import FILES, ROOT


GUI = '/usrdata/fpv/gui_run.sh'
STOCK_GUI = 'd6cba209b085430e7af8493ba19cbd09b6d15c23ae8169acde4a68afaf549de5'


def attachment_command():
    return f"""set -eu
umask 077
root={quote(ROOT)}
gui={quote(GUI)}
backup="$root/gui_run.original.sh"
patch="$root/gui_run.native.sh"
parent=${{gui%/*}}
lock="$root/.mapster-classic-unload"
approved() {{
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    actual=$(sha256sum "$1") || return 1
    [ "${{actual%% *}}" = "$2" ]
}}
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
[ -d "$parent" ] && [ "$(readlink -f "$parent")" = "$parent" ] || exit 1
mkdir "$lock"
temporary=''
cleanup() {{
    status=$?
    trap - EXIT HUP INT TERM
    if [ -n "$temporary" ]; then rm -f "$temporary" || exit 74; fi
    rmdir "$lock"
    exit "$status"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
approved "$root/native-start.sh" {FILES['native-start.sh']}
approved "$root/ui-launch.sh" {FILES['ui-launch.sh']}
approved "$root/manifest.json" {FILES['manifest.json']}
approved "$root/payload.sha256" {FILES['payload.sha256']}
(cd "$root" &&
 while read -r expected name; do approved "$name" "$expected" || exit 1; done < payload.sha256)
approved "$patch" {FILES['gui_run.native.sh']}
[ -x "$gui" ] && [ ! -L "$gui" ] || exit 1
if approved "$gui" {FILES['gui_run.native.sh']}; then
    approved "$backup" {STOCK_GUI}
    echo MAPSTER_CLASSIC_BOOT_ATTACHED
    exit 0
fi
approved "$gui" {STOCK_GUI}
[ ! -L "$backup" ]
if [ ! -e "$backup" ]; then
    temporary=$(mktemp "$root/.gui_run.backup.XXXXXX")
    cat "$gui" > "$temporary"
    chmod 700 "$temporary"
    approved "$temporary" {STOCK_GUI}
    ln "$temporary" "$backup"
    rm "$temporary"
    temporary=''
fi
approved "$backup" {STOCK_GUI}
temporary=$(mktemp "$parent/.gui_run.mapster.XXXXXX")
cp -p "$gui" "$temporary"
cat "$patch" > "$temporary"
sh -n "$temporary"
approved "$temporary" {FILES['gui_run.native.sh']}
approved "$gui" {STOCK_GUI}
sync
mv -f "$temporary" "$gui"
temporary=''
sync
approved "$gui" {FILES['gui_run.native.sh']}
echo MAPSTER_CLASSIC_BOOT_ATTACHED
"""


def attach_boot(session):
    reply = session.transport.run(attachment_command(), timeout=45)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_BOOT_ATTACHED':
        return {'ok': True, 'effects': 'BOOT_ATTACHED', 'reboot_required': True}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_BOOT_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
