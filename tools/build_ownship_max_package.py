"""Build the reviewed additive MAX Mapster Ownship assets (no activation)."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]
SOURCES = {
    'ascent_ownship': '7fe3ef77e51a8801389f10f6be890ef4b2065b2d2cbc149978d73bd391d86f9b',
    'supervisor.sh': '279f488f46f58a85b9d46345452d7369fcfbe197ae4ae53330272be1ae0da504',
    'S99zmapster-ownship': '1949c7390853b5f8c2433be7914e9fb9ebf06e1f8e0a97a87dfc53809605a388',
}


def build(binary, output):
    paths = {'ascent_ownship': binary, 'supervisor.sh': ROOT / 'receiver/ownship-supervisor.sh',
             'S99zmapster-ownship': ROOT / 'receiver/S99zmapster-ownship'}
    payload = {}
    for name, digest in SOURCES.items():
        data = paths[name].read_bytes()
        if sha256(data).hexdigest() != digest:
            raise ValueError(f'Ownship input changed: {name}')
        payload['payload/' + name] = data
    installer = (ROOT / 'receiver/install-ownship-max.sh').read_bytes()
    payload['install-ownship-max.sh'] = installer
    payload['receiver-package.json'] = (json.dumps({
        'schema': 'ascent.mapster.ownship.receiver.v1', 'widget': 'mapster',
        'receiver_profile': 'max', 'transmission': 'requires-config-clock-and-telemetry',
        'files': {name: sha256(data).hexdigest() for name, data in payload.items()},
    }, sort_keys=True) + '\n').encode()
    with ZipFile(output, 'x') as archive:
        for name, data in sorted(payload.items()):
            member = ZipInfo(name)
            member.create_system = 3
            member.external_attr = (0o100644 if name.endswith('.json') else 0o100755) << 16
            archive.writestr(member, data)
    return sha256(output.read_bytes()).hexdigest()


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(build(args.binary, args.output))
