"""Verify the reviewed private Mapster MAX package without opening a receiver."""

from argparse import ArgumentParser
import json
from pathlib import Path

from ascent_core.widget_sdk import MAX_ARCHIVE_BYTES, verify_release_payload
from build_max_receiver_package import SOURCES


ARCHIVE_SHA256 = '1467b46004c83e306ef12845b36a836eced35eb32eea35cb3a7933b95613f1d4'
MANIFEST_SHA256 = '2eff671083d5f2b34326f899fc7fad3b8051b93f00470b8dc0926bbb40244749'
FILE_DIGESTS = {f'payload/{Path(name).name}': digest for name, digest in SOURCES.items()}


def verify(path):
    with Path(path).open('rb') as archive:
        data = archive.read(MAX_ARCHIVE_BYTES + 1)
    return verify_release_payload(
        data, archive_digest=ARCHIVE_SHA256,
        file_digests={'receiver-package.json': MANIFEST_SHA256, **FILE_DIGESTS},
    )


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('archive', type=Path)
    args = parser.parse_args()
    payload = verify(args.archive)
    print(json.dumps(json.loads(payload['receiver-package.json']), indent=2))
