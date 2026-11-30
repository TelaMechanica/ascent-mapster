"""Build the verified Classic engine and control files for AC+ reload staging."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from host.mapster_classic_load import ENGINE, LOADED_CHECKSUMS, LOADED_MANIFEST
from .verify_classic_receiver_package import LEGACY_CONTROL_FILES, supervisor_update_plan


RESTORE_FILES = {
    'ascent_map_engine': ENGINE,
    'manifest.json': LOADED_MANIFEST,
    'payload.sha256': LOADED_CHECKSUMS,
}


def build(reference: Path, output: Path) -> dict:
    root = Path(__file__).resolve().parents[1]
    supervisor = (root / 'receiver/classic-supervisor.sh').read_bytes()
    candidate = supervisor_update_plan(
        {name: (reference / name).read_bytes() for name in LEGACY_CONTROL_FILES}, supervisor,
    )
    data = {**candidate, 'ascent_map_engine': (reference / 'ascent_map_engine').read_bytes()}
    for name, digest in RESTORE_FILES.items():
        if sha256(data[name]).hexdigest() != digest:
            raise ValueError(f'Classic restore file differs: {name}')
    with ZipFile(output, 'x') as archive:
        for name in RESTORE_FILES:
            member = ZipInfo(name)
            member.create_system = 3
            member.external_attr = (0o100755 if name == 'ascent_map_engine' else 0o100644) << 16
            archive.writestr(member, data[name])
    return {'archive_digest': sha256(output.read_bytes()).hexdigest(), 'file_digests': RESTORE_FILES}


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(json.dumps(build(args.reference, args.output), indent=2))
