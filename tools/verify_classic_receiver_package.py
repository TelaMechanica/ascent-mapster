"""Verify the exact offline Classic Mapster component archive."""

from argparse import ArgumentParser
import json
from pathlib import Path

from ascent_core.widget_sdk import MAX_ARCHIVE_BYTES, verify_release_payload
from build_classic_receiver_package import COMPONENTS


ARCHIVE_SHA256 = 'ba8643f629754bd4cb5049c8264d97126af2f2d8d7ea96c068517eeca651bad6'
MANIFEST_SHA256 = '6e40f0a1b659a996fccb4a840e87ef055dafd5bffb441c0fa8cded6bcfa9c38d'
FILE_DIGESTS = {
    'receiver-components.json': MANIFEST_SHA256,
    **{f'payload/{name}': digest for name, digest in COMPONENTS.items()},
}


def verify(path: Path) -> dict:
    with path.open('rb') as stream:
        archive = stream.read(MAX_ARCHIVE_BYTES + 1)
    return verify_release_payload(
        archive, archive_digest=ARCHIVE_SHA256, file_digests=FILE_DIGESTS,
    )


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    args = parser.parse_args()
    files = verify(args.archive)
    print(json.dumps(json.loads(files['receiver-components.json']), indent=2))
