"""Build the verified Classic reload or Industrial migration staging archive."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from host.mapster_classic_load import ENGINE, LOADED_CHECKSUMS, LOADED_MANIFEST, SUPERVISOR
from .verify_classic_receiver_package import LEGACY_CONTROL_FILES, supervisor_update_plan


RESTORE_FILES = {
    'ascent_map_engine': ENGINE,
    'manifest.json': LOADED_MANIFEST,
    'payload.sha256': LOADED_CHECKSUMS,
}

MIGRATION_FILES = {
    'native-start.sh': SUPERVISOR,
    'manifest.json': LOADED_MANIFEST,
    'payload.sha256': LOADED_CHECKSUMS,
}


def build(reference: Path, output: Path, *, migration: bool = False) -> dict:
    root = Path(__file__).resolve().parents[1]
    supervisor = (root / 'receiver/classic-supervisor.sh').read_bytes()
    candidate = supervisor_update_plan(
        {name: (reference / name).read_bytes() for name in LEGACY_CONTROL_FILES}, supervisor,
    )
    data = dict(candidate)
    if not migration:
        data['ascent_map_engine'] = (reference / 'ascent_map_engine').read_bytes()
    files = MIGRATION_FILES if migration else RESTORE_FILES
    for name, digest in files.items():
        if sha256(data[name]).hexdigest() != digest:
            raise ValueError(f'Classic staging file differs: {name}')
    with ZipFile(output, 'x') as archive:
        for name in files:
            member = ZipInfo(name)
            member.create_system = 3
            member.external_attr = (0o100755 if name in ('ascent_map_engine', 'native-start.sh') else 0o100644) << 16
            archive.writestr(member, data[name])
    return {'archive_digest': sha256(output.read_bytes()).hexdigest(), 'file_digests': files}


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--migration', action='store_true')
    args = parser.parse_args()
    print(json.dumps(build(args.reference, args.output, migration=args.migration), indent=2))
