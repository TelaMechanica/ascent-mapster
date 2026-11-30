"""Build a verified, Mapster-only Classic runtime for stock installation work."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from .build_classic_mapster_only_supervisor import build as build_supervisor
from .build_classic_receiver_package import COMPONENTS, SHARED_REFERENCE


REFERENCE_FILES = {
    **COMPONENTS,
    **{name: digest for name, digest in SHARED_REFERENCE.items() if name != 'native-start.sh'},
}


def build(reference: Path, output: Path) -> dict:
    files = {name: (reference / name).read_bytes() for name in REFERENCE_FILES}
    for name, digest in REFERENCE_FILES.items():
        if sha256(files[name]).hexdigest() != digest:
            raise ValueError(f'Classic stock reference file differs: {name}')
    files['native-start.sh'] = build_supervisor()
    digests = {name: sha256(data).hexdigest() for name, data in sorted(files.items())}
    manifest = {'schema': 'ascent.mapster.classic-stock.v1', 'engine_version': '1.2.5', 'files': digests}
    files['manifest.json'] = (json.dumps(manifest, indent=2, sort_keys=True) + '\n').encode()
    files['payload.sha256'] = ''.join(f'{digest}  {name}\n' for name, digest in digests.items()).encode()
    with ZipFile(output, 'x') as archive:
        for name, data in sorted(files.items()):
            member = ZipInfo(name)
            member.create_system = 3
            executable = name.endswith('.sh') or name in COMPONENTS
            member.external_attr = (0o100755 if executable else 0o100644) << 16
            archive.writestr(member, data)
    return {
        'archive_digest': sha256(output.read_bytes()).hexdigest(),
        'file_digests': {name: sha256(data).hexdigest() for name, data in sorted(files.items())},
    }


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(json.dumps(build(args.reference, args.output), indent=2))
