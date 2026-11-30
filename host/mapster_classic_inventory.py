"""Read-only Classic Mapster inventory for the reviewed receiver program."""

import re

PROC = '/proc'
ROOT = '/usrdata/ascent/native-widgets-v1'
MARKER = '/usrdata/ascent/widget_state/mapster.unloaded'

FILES = (
    'native-start.sh', 'ui-launch.sh', 'gui_run.native.sh', 'uart-launch.sh',
    'libascent_native_qt_overlay.so', 'libascent_native_uart_tap.so',
    'ascent_map_engine', 'ascent_runtime_bridge',
)


def inventory_command():
    """Emit a bounded snapshot with explicit absence and unsafe-path checks."""
    return f"""set -eu
root={ROOT}
marker={MARKER}
[ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] || exit 1
for name in {' '.join(FILES)}; do
    path="$root/$name"
    [ ! -L "$path" ]
    if [ -f "$path" ]; then
        digest=$(sha256sum "$path")
        printf '%s %s\\n' "$name" "${{digest%% *}}"
    else
        [ ! -e "$path" ]
        printf '%s absent\\n' "$name"
    fi
done
state=${{marker%/*}}
if [ -e "$state" ] || [ -L "$state" ]; then
    [ -d "$state" ] && [ "$(readlink -f "$state")" = "$state" ] || exit 1
fi
[ ! -L "$marker" ]
if [ -f "$marker" ]; then
    echo 'marker present'
else
    [ ! -e "$marker" ]
    echo 'marker absent'
fi
engine="$root/ascent_map_engine"
running=no
for entry in {PROC}/[0-9]*/exe; do
    target=$(readlink "$entry" 2>/dev/null) || continue
    case "$target" in
        "$engine")
            [ "$running" = no ] || exit 1
            running=yes
            ;;
        "$engine (deleted)") exit 1 ;;
    esac
done
printf 'engine_running %s\\n' "$running"
"""


def parse_inventory(output):
    """Require exactly the expected rows before accepting an inventory."""
    rows = {}
    for line in output.splitlines():
        fields = line.split()
        if len(fields) != 2 or fields[0] in rows:
            raise ValueError('Invalid Classic Mapster inventory row')
        name, value = fields
        rows[name] = value
    if (set(rows) != {*FILES, 'marker', 'engine_running'}
            or rows['marker'] not in ('present', 'absent')
            or rows['engine_running'] not in ('yes', 'no')):
        raise ValueError('Incomplete Classic Mapster inventory')
    unload_marker = rows.pop('marker') == 'present'
    engine_running = rows.pop('engine_running') == 'yes'
    for name, value in rows.items():
        if value == 'absent':
            rows[name] = None
        elif not re.fullmatch(r'[0-9a-f]{64}', value):
            raise ValueError('Invalid Classic Mapster file digest')
    return rows, unload_marker, engine_running


def status(session):
    """Collect the raw receipt through the AC reviewed-program transport."""
    reply = session.transport.run(inventory_command(), timeout=20)
    if reply.get('rc') == 0 and isinstance(reply.get('stdout'), str):
        try:
            files, marker, running = parse_inventory(reply['stdout'])
        except ValueError:
            pass
        else:
            return {'ok': True, 'files': files, 'unload_marker': marker, 'engine_running': running}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_INVENTORY_UNVERIFIED'}
