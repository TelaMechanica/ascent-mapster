"""Build the private Mapster MAX receiver qualification archive."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo


SOURCES = {
    'aarch64/ascent_map_engine': '1c3feb0d3549928e8f5e47b29665b09fc136354da9081cb245d4c7798081ac4d',
    'aarch64/ascent_runtime_bridge': '489d3c5785cc15b7db75e9f3bea196b2e3ed043e73cd1c34840d27486a126e3d',
    'aarch64/libascent_frame_overlay.so': 'b9a0ee64bd7213f94b9f366a2754a0c184fee8e1704d4930fa7e931931306128',
    'install/ascent-start.sh': 'ebf36e97c09b1ac0ef8aff57b25b4adea03b33b2a5baec81686da87cfe89535c',
    'install/S99zascent': '8ce5712663ea3f239bbe6345eaef967f237e6a66434f34affcfaf7e7ad4f2a49',
}


def build(source, output):
    payload = {}
    inventory = {}
    for name, expected in SOURCES.items():
        data = (source / name).read_bytes()
        if sha256(data).hexdigest() != expected:
            raise ValueError(f'Mapster MAX input changed: {name}')
        member = f'payload/{Path(name).name}'
        payload[member] = data
        inventory[member] = expected
    manifest = {
        'schema': 'ascent.mapster.receiver-qualification.v1',
        'id': 'mapster',
        'receiver_profile': 'max',
        'engine_version': '1.2.2',
        'files': inventory,
    }
    payload['receiver-package.json'] = (json.dumps(manifest, sort_keys=True) + '\n').encode()
    with ZipFile(output, 'x') as archive:
        for name, data in sorted(payload.items()):
            member = ZipInfo(name)
            member.create_system = 3
            mode = 0o100644 if name == 'receiver-package.json' else 0o100755
            member.external_attr = mode << 16
            archive.writestr(member, data)
    return sha256(output.read_bytes()).hexdigest()


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='Reviewed device_tools input directory')
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(build(args.source, args.output))
