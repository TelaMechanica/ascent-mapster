"""Verify the exact offline Classic Mapster component archive."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path

if __package__:
    from .build_classic_receiver_package import COMPONENTS, SHARED_REFERENCE
else:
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


LEGACY_CONTROL_FILES = {
    'native-start.sh': SHARED_REFERENCE['native-start.sh'],
    'manifest.json': '1ebf316e1b2c75683ed8cbf74a25cc0d929f58966fde4922c68ae088e6aab1b2',
    'payload.sha256': '3d5929425c601b5ea8096051a985effcaf991a43ff282b539f9d88574f67b232',
}


def supervisor_update_plan(observed: dict, supervisor: bytes) -> dict:
    """Prepare one coordinated update from exact legacy control-file bytes."""
    if set(observed) != set(LEGACY_CONTROL_FILES):
        raise ValueError('Classic supervisor control inventory is incomplete')
    for name, digest in LEGACY_CONTROL_FILES.items():
        if not isinstance(observed[name], bytes) or sha256(observed[name]).hexdigest() != digest:
            raise ValueError(f'Classic supervisor control file differs: {name}')
    if not isinstance(supervisor, bytes) or sha256(supervisor).hexdigest() != SUPERVISOR_SHA256:
        raise ValueError('Classic supervisor candidate differs')
    manifest = json.loads(observed['manifest.json'])
    manifest['files']['native-start.sh'] = SUPERVISOR_SHA256
    manifest['lifecycle_candidate'] = {'source_revision': 12, 'hardware_qualified': False}
    previous = f"{LEGACY_CONTROL_FILES['native-start.sh']}  native-start.sh".encode('ascii')
    updated = f'{SUPERVISOR_SHA256}  native-start.sh'.encode('ascii')
    return {
        'native-start.sh': supervisor,
        'manifest.json': (json.dumps(manifest, indent=2, sort_keys=True) + '\n').encode(),
        'payload.sha256': observed['payload.sha256'].replace(previous, updated),
    }


def engine_control_plan(reference: dict, supervisor: bytes, observed: dict, *, load: bool) -> dict:
    """Compute exact control-file replacements for a Classic engine transition."""
    candidate = supervisor_update_plan(reference, supervisor)
    loaded = {name: candidate[name] for name in ('manifest.json', 'payload.sha256')}
    engine = 'ascent_map_engine'
    digest = COMPONENTS[engine]
    manifest = json.loads(loaded['manifest.json'])
    if manifest['files'].pop(engine, None) != digest:
        raise ValueError('Classic engine manifest entry differs')
    entry = f'{digest}  {engine}\n'.encode('ascii')
    if loaded['payload.sha256'].splitlines(keepends=True).count(entry) != 1:
        raise ValueError('Classic engine checksum entry differs')
    unloaded = {
        'manifest.json': (json.dumps(manifest, indent=2, sort_keys=True) + '\n').encode(),
        'payload.sha256': loaded['payload.sha256'].replace(entry, b''),
    }
    if observed not in (loaded, unloaded):
        raise ValueError('Classic engine control files do not describe a complete state')
    desired = loaded if load else unloaded
    return {name: data for name, data in desired.items() if data != observed[name]}


def receiver_install_plan(path: Path, identity: dict, observed: dict) -> dict:
    """Return ordered component writes from an inventory bound by the caller."""
    payload = verify(path)
    _validate_receiver_inventory(payload, identity, observed)
    return {name: payload[f'payload/{name}'] for name in COMPONENTS if observed[name] is None}


def receiver_unload_plan(path: Path, identity: dict, observed: dict) -> tuple[str, ...]:
    """List only the installed Mapster-owned executable eligible for removal."""
    payload = verify(path)
    _validate_receiver_inventory(payload, identity, observed)
    engine = 'ascent_map_engine'
    return (engine,) if observed[engine] is not None else ()


def receiver_lifecycle_status(
    path: Path, identity: dict, observed: dict, *, unload_marker: bool, engine_running: bool,
) -> str:
    """Classify a verified Classic snapshot without inferring process state from files."""
    payload = verify(path)
    _validate_receiver_inventory(payload, identity, observed)
    if type(unload_marker) is not bool or type(engine_running) is not bool:
        raise ValueError('Classic lifecycle observation is incomplete')
    engine_present = observed['ascent_map_engine'] is not None
    if unload_marker and not engine_present and not engine_running:
        return 'unloaded'
    if (not unload_marker and engine_present and engine_running
            and observed['ascent_runtime_bridge'] is not None):
        return 'loaded'
    if not unload_marker and not engine_present and not engine_running:
        return 'absent'
    return 'unverified'


def _validate_receiver_inventory(payload: dict, identity: dict, observed: dict) -> None:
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


def verify(path: Path) -> dict:
    from ascent_core.widget_sdk import MAX_ARCHIVE_BYTES, verify_release_payload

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
