"""Stage the exact stock Classic Mapster runtime without enabling it."""

from shlex import quote

if __package__:
    from .mapster_classic_inventory import ROOT
else:
    from mapster_classic_inventory import ROOT


STAGING = '/usrdata/ascent/.mapster-classic-stock'
FILES = {
    'ascent_map_engine': '914fec10502d3eeb99cee9b99f5b7fd31535ef59b07038d15cbb471316881ebe',
    'ascent_runtime_bridge': '894f2c9a55eb0d56f37363778bd8ca488628a8a5f71cda84a5deda649c9eb47c',
    'gui_run.native.sh': 'fa6968282c7e80835f079beceed6f5b793ea0bd2754ed5a10bd8408ad02d9eef',
    'libascent_native_qt_overlay.so': '98937757b2017602be22f140f3df3b6baf54ec37812436505d7ed4ea4f483373',
    'libascent_native_uart_tap.so': '00b050f4e5d3b71423ddc8cb2cb3ef4cd76ce1c039d5eccfed6e7fa6e3ec9381',
    'manifest.json': '8608ebf7d13ac49e58a33700e256104b9a4a6d6fb99a71da986d1a03d5e675b2',
    'native-start.sh': '08c9ee3306af76acedd9529779b0176f6d91e29f30b0cbe16d8f026e3d446473',
    'payload.sha256': 'f62a78c2a5b32cc18910a0e78bf4653bfb0108c569fbba90f311a506ac23b508',
    'uart-launch.sh': '1ac2f1dd52f7be9313896195ee8105c2686ae45ffefe9ff34cb5a01944ec23b7',
    'ui-launch.sh': '9ab8d5f8fad620ee87eae2438872b08ca78b42886a8962cd52136192c079adb7',
}
EXECUTABLES = ('ascent_map_engine', 'ascent_runtime_bridge', 'native-start.sh',
               'gui_run.native.sh', 'ui-launch.sh', 'uart-launch.sh')


def install_command():
    checksums = '\n'.join(f'{digest}  {name}' for name, digest in FILES.items())
    return f"""set -eu
umask 077
root={quote(ROOT)}
stage={quote(STAGING)}
parent=${{root%/*}}
[ -d "$parent" ] && [ "$(readlink -f "$parent")" = "$parent" ] || exit 1
[ -d "$stage" ] && [ "$(readlink -f "$stage")" = "$stage" ] || exit 1
verify() (
    cd "$1" || exit 1
    for name in {' '.join(FILES)}; do [ -f "$name" ] && [ ! -L "$name" ] || exit 1; done
    for entry in ./* ./.[!.]* ./..?*; do
        [ -e "$entry" ] || [ -L "$entry" ] || continue
        case "${{entry#./}}" in {'|'.join(FILES)}) ;; *) exit 1 ;; esac
    done
    sha256sum -c - >/dev/null 2>&1 <<'MAPSTER_CLASSIC_PINS'
{checksums}
MAPSTER_CLASSIC_PINS
)
verify "$stage"
if [ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] &&
    [ ! -e "$root/.enabled" ] && [ ! -L "$root/.enabled" ] && verify "$root"; then
    echo MAPSTER_CLASSIC_STOCK_STAGED
    exit 0
fi
mkdir "$root"
committed=no
cleanup() {{
    status=$?
    trap - EXIT HUP INT TERM
    if [ "$committed" = no ]; then
        for name in {' '.join(FILES)}; do rm -f "$root/$name" || exit 74; done
        rmdir "$root" || exit 74
    fi
    exit "$status"
}}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
for name in {' '.join(FILES)}; do cp "$stage/$name" "$root/$name"; done
for name in {' '.join(EXECUTABLES)}; do chmod 755 "$root/$name"; done
verify "$root"
sync
committed=yes
echo MAPSTER_CLASSIC_STOCK_STAGED
"""


def install(session):
    reply = session.transport.run(install_command(), timeout=45)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_STOCK_STAGED':
        return {'ok': True, 'effects': 'STAGED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_STOCK_STAGE_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
