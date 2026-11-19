"""Build the private Mapster+ host payload from the reviewed source inventory."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from mapster_plus_operations import MANIFEST


def build_package(root, archive):
    source = json.loads((root / 'STANDALONE_SOURCE.json').read_bytes())
    payload = {}
    for name, digest in source['files'].items():
        path = Path(name)
        if not path.parts or path.parts[0] != 'runtime':
            continue
        if '..' in path.parts or path.is_absolute():
            raise ValueError('Invalid private package source path')
        data = (root / path).read_bytes()
        if sha256(data).hexdigest() != digest:
            raise ValueError(f'Private package source differs: {name}')
        payload[name] = data
    if 'runtime/mapster_plus_operations.py' not in payload:
        raise ValueError('Mapster+ host provider is missing from the source inventory')
    payload['package.json'] = (json.dumps(MANIFEST, sort_keys=True) + '\n').encode()
    with ZipFile(archive, 'x') as package:
        for name, data in sorted(payload.items()):
            entry = ZipInfo(name)
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            package.writestr(entry, data)
    return {'package_id': MANIFEST['package_id'], 'version': MANIFEST['version'],
            'sha256': sha256(archive.read_bytes()).hexdigest(),
            'files': {name: sha256(data).hexdigest() for name, data in sorted(payload.items())}}


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    print(json.dumps(build_package(root, args.archive), indent=2))


if __name__ == '__main__':
    main()
