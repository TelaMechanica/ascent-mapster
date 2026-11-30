"""Verify the exact offline Classic Mapster component archive."""

from argparse import ArgumentParser
import json
from pathlib import Path

from ascent_core.widget_sdk import MAX_ARCHIVE_BYTES, verify_release_payload
from build_classic_receiver_package import COMPONENTS, SHARED_REFERENCE


ARCHIVE_SHA256 = 'ba8643f629754bd4cb5049c8264d97126af2f2d8d7ea96c068517eeca651bad6'
MANIFEST_SHA256 = '6e40f0a1b659a996fccb4a840e87ef055dafd5bffb441c0fa8cded6bcfa9c38d'
FILE_DIGESTS = {
    'receiver-components.json': MANIFEST_SHA256,
    **{f'payload/{name}': digest for name, digest in COMPONENTS.items()},
}


# The historical supervisor starts both widgets together. Require the reviewed
# marker-aware candidate before proposing any Mapster component writes.
SUPERVISOR_SHA256 = 'b81b9ae3432516a930c87d6aea66508d922861cc1c2530f2b7c454034e49d268'
SHARED_REQUIREMENTS = {**SHARED_REFERENCE, 'native-start.sh': SUPERVISOR_SHA256}


def receiver_install_plan(path: Path, identity: dict, observed: dict) -> dict:
    """Return ordered component writes from an inventory bound by the caller."""
    payload = verify(path)
    profile = json.loads(payload['receiver-components.json'])['receiver_profile']
    serial = identity.get('serial_number')
    if (not isinstance(serial, str) or not serial.strip()
            or any(identity.get(key) != value for key, value in profile.items())):
        raise ValueError('Classic Mapster receiver profile differs')
    if set(observed) != set(COMPONENTS) | set(SHARED_REQUIREMENTS):
        raise ValueError('Classic Mapster receiver inventory is incomplete')
    for name, digest in SHARED_REQUIREMENTS.items():
        if observed[name] != digest:
            raise ValueError(f'Classic shared runtime differs: {name}')
    for name, digest in COMPONENTS.items():
        if observed[name] not in (None, digest):
            raise ValueError(f'Unreviewed Classic receiver component: {name}')
    return {name: payload[f'payload/{name}'] for name in COMPONENTS if observed[name] is None}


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
