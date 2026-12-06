"""Build the reviewed additive MAX Mapster Ownship assets (no activation)."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]
SOURCES = {
    'ascent_ownship': '3632cc8c361b53206dfff128693611a6afb5c496b542127a03577f072be4d8df',
    'supervisor.sh': '279f488f46f58a85b9d46345452d7369fcfbe197ae4ae53330272be1ae0da504',
    'S99zmapster-ownship': 'be578ed25c51ab8b6dfbd00d6bfbf3645a6c5db881285af6aad8b1791411afa7',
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
        'receiver_profile': 'max', 'transmission': 'selection-unqualified',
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
