"""Attach the exact Industrial passive Ground observer on Classic receivers."""

from shlex import quote

if __package__:
    from .mapster_classic_stock_install import FILES, ROOT
else:
    from mapster_classic_stock_install import FILES, ROOT


LAUNCHER = '/usrdata/fpv/fpv_gnd_run.sh'
GROUND = '/usrdata/fpv/ar_ldy_gnd'
SHELL = '/bin/sh'
STOCK_LAUNCHER = '4702a8049dfe33956610913d96b6f55386216333a419a991c58ceae3a2c818d7'
OBSERVER_LAUNCHER = 'f64dc6ba29f4118b2ff42ebe907ec0c71544a9890d9e5234df640442d235b93f'
GROUND_DIGESTS = (
    '1abc70673b05110c79833d85e9e066193f4c10f962c18e26805f1fe88699ae19',
    'c4594e260576b684aeef65ade0fcd86e1a91858645293ad5c3ce8aef3817b044',
)
ARGS = '--board_type $board_type --board_ver $board_ver --rf_board $RF_BOARD &'
ANCHOR = f'nice -n -2 ./ar_ldy_gnd {ARGS}'
REPLACEMENT = f'''# ascent-native-rc-observer-v1 (passive mirror, stock fallback)
if [ -x {ROOT}/uart-launch.sh ]; then
    nice -n -2 /bin/sh {ROOT}/uart-launch.sh {ARGS}
else
    {ANCHOR}
fi'''


def attachment_command():
    return f"""set -eu
umask 077
root={quote(ROOT)}
launcher={quote(LAUNCHER)}
ground={quote(GROUND)}
parent=${{launcher%/*}}
backup="$root/fpv_gnd_run.original.sh"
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
    rm -f "$lock/replacement" "$lock/backup"
    rmdir "$lock"
    exit "$status"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
approved "$root/uart-launch.sh" {FILES['uart-launch.sh']}
approved "$root/libascent_native_uart_tap.so" {FILES['libascent_native_uart_tap.so']}
approved "$ground" {GROUND_DIGESTS[0]} || approved "$ground" {GROUND_DIGESTS[1]} || exit 1
[ -x "$launcher" ] && [ ! -L "$launcher" ] || exit 1
if approved "$launcher" {OBSERVER_LAUNCHER}; then
    approved "$backup" {STOCK_LAUNCHER}
    echo MAPSTER_CLASSIC_OBSERVER_ATTACHED
    exit 0
fi
approved "$launcher" {STOCK_LAUNCHER}
[ ! -L "$backup" ]
if [ ! -e "$backup" ]; then
    cp -p "$launcher" "$lock/backup"
    approved "$lock/backup" {STOCK_LAUNCHER}
    ln "$lock/backup" "$backup"
fi
approved "$backup" {STOCK_LAUNCHER}
cat > "$lock/replacement" <<'MAPSTER_OBSERVER_REPLACEMENT'
{REPLACEMENT}
MAPSTER_OBSERVER_REPLACEMENT
temporary=$(mktemp "$parent/.fpv_gnd_run.mapster.XXXXXX")
cp -p "$launcher" "$temporary"
awk -v anchor={quote(ANCHOR)} -v replacement="$lock/replacement" '
$0 == anchor {{
    count++
    while ((read_result = getline text < replacement) > 0) print text
    if (read_result < 0) exit 1
    close(replacement)
    next
}}
{{print}}
END {{if (count != 1) exit 1}}' "$launcher" > "$temporary"
approved "$temporary" {OBSERVER_LAUNCHER}
{quote(SHELL)} -n "$temporary"
approved "$launcher" {STOCK_LAUNCHER}
sync
mv -f "$temporary" "$launcher"
temporary=''
sync
approved "$launcher" {OBSERVER_LAUNCHER}
echo MAPSTER_CLASSIC_OBSERVER_ATTACHED
"""


def attach_observer(session):
    reply = session.transport.run(attachment_command(), timeout=45)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_OBSERVER_ATTACHED':
        return {'ok': True, 'effects': 'OBSERVER_ATTACHED', 'reboot_required': True}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_OBSERVER_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
