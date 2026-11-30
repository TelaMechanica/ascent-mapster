"""Verify the reviewed private Mapster MAX package without opening a receiver."""

from argparse import ArgumentParser
import json
from pathlib import Path

from ascent_core.widget_sdk import MAX_ARCHIVE_BYTES, verify_release_payload
from build_max_receiver_package import SOURCES


ARCHIVE_SHA256 = '1467b46004c83e306ef12845b36a836eced35eb32eea35cb3a7933b95613f1d4'
MANIFEST_SHA256 = '2eff671083d5f2b34326f899fc7fad3b8051b93f00470b8dc0926bbb40244749'
FILE_DIGESTS = {f'payload/{Path(name).name}': digest for name, digest in SOURCES.items()}
# The industrial runtime expects both bridge paths. File ownership for the
# bridge, overlay and boot hooks remains shared across widget operations.
RECEIVER_FILES = {
    '/opt/ascent/bin/ascent_map_engine': 'payload/ascent_map_engine',
    '/opt/ascent/bin/ascent_runtime_bridge': 'payload/ascent_runtime_bridge',
    '/usrdata/ascent/runtime/ascent_runtime_bridge': 'payload/ascent_runtime_bridge',
    '/opt/ascent/bin/libascent_frame_overlay.so': 'payload/libascent_frame_overlay.so',
    '/opt/ascent/ascent-start.sh': 'payload/ascent-start.sh',
    '/etc/init.d/S99zascent': 'payload/S99zascent',
}


def receiver_install_plan(package, observed):
    """Plan against a complete, target-bound inventory supplied by the host."""
    payload = verify(package)
    if set(observed) != set(RECEIVER_FILES):
        raise ValueError('Mapster receiver file inventory is incomplete')
    expected = {path: FILE_DIGESTS[member] for path, member in RECEIVER_FILES.items()}
    conflicts = [path for path, digest in observed.items()
                 if digest is not None and digest != expected[path]]
    if conflicts:
        raise ValueError('Unreviewed receiver files: ' + ', '.join(sorted(conflicts)))
    return {path: payload[member] for path, member in RECEIVER_FILES.items()
            if observed[path] is None}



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
