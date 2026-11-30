"""Package the verified Classic Mapster components for offline integration."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo


COMPONENTS = {
    'ascent_map_engine': '914fec10502d3eeb99cee9b99f5b7fd31535ef59b07038d15cbb471316881ebe',
    'ascent_runtime_bridge': '894f2c9a55eb0d56f37363778bd8ca488628a8a5f71cda84a5deda649c9eb47c',
}
SHARED_REFERENCE = {
    'native-start.sh': 'd8be723e98867b1bfbdde09817ca44de7b2fa577add6070634d5059cc3a2fde8',
    'ui-launch.sh': '9ab8d5f8fad620ee87eae2438872b08ca78b42886a8962cd52136192c079adb7',
    'gui_run.native.sh': 'fa6968282c7e80835f079beceed6f5b793ea0bd2754ed5a10bd8408ad02d9eef',
    'uart-launch.sh': '1ac2f1dd52f7be9313896195ee8105c2686ae45ffefe9ff34cb5a01944ec23b7',
    'libascent_native_qt_overlay.so': '98937757b2017602be22f140f3df3b6baf54ec37812436505d7ed4ea4f483373',
    'libascent_native_uart_tap.so': '00b050f4e5d3b71423ddc8cb2cb3ef4cd76ce1c039d5eccfed6e7fa6e3ec9381',
}


def build(source: Path, output: Path) -> str:
    files = {}
    for name, expected in {**COMPONENTS, **SHARED_REFERENCE}.items():
        data = (source / name).read_bytes()
        if sha256(data).hexdigest() != expected:
            raise ValueError(f'Classic reference hash differs: {name}')
        if name in COMPONENTS:
            files[f'payload/{name}'] = data

    manifest = {
        'schema': 'ascent.mapster.classic-components.v1',
        'id': 'mapster',
        'engine_version': '1.2.5',
        'source_revision': 12,
        'receiver_profile': {
            'device_name': 'Ascent_VRX',
            'firmware': 'Ascent_G_Gnd_19_2_14',
            'hardware': 'FPV-Ascent-Gnd-485-V1.1-1.0',
        },
        'files': {f'payload/{name}': digest for name, digest in COMPONENTS.items()},
        'historical_shared_reference': SHARED_REFERENCE,
    }
    files['receiver-components.json'] = (json.dumps(manifest, sort_keys=True) + '\n').encode()
    with ZipFile(output, 'x') as archive:
        for name, data in sorted(files.items()):
            member = ZipInfo(name)
            member.create_system = 3
            member.external_attr = (0o100644 if name.endswith('.json') else 0o100755) << 16
            archive.writestr(member, data)
    return sha256(output.read_bytes()).hexdigest()


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='Verified revision 12 native_gnd485 directory')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(build(args.source, args.output))
