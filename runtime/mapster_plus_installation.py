"""Private host package activation. The application owns the live context."""
import json
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
from threading import RLock

from ascent_core.packages import authorize_execution, plan_install
from ascent_core.widget_sdk import MAX_ARCHIVE_BYTES, verify_release_payload

if __package__:
    from . import mapster_plus_operations as operations
else:
    import mapster_plus_operations as operations

MANIFEST = operations.MANIFEST


class MapsterPackageChanged(PermissionError):
    code = 'MAPSTER_PACKAGE_CHANGED'

    def __init__(self):
        super().__init__('Mapster changed while AC+ was running. Restart AC+ to use the selected map software.')


_lock = RLock()


def _replace(path, data):
    """Publish a complete file in the same directory as the destination."""
    with NamedTemporaryFile(dir=path.parent, delete=False) as temporary:
        staged = Path(temporary.name)
        try:
            temporary.write(data)
            temporary.flush()
            os.fsync(temporary.fileno())
        except BaseException:
            temporary.close()
            staged.unlink(missing_ok=True)
            raise
    try:
        os.replace(staged, path)
    finally:
        staged.unlink(missing_ok=True)


def _verify_archive(archive_path, pins):
    with Path(archive_path).open('rb') as source:
        data = source.read(MAX_ARCHIVE_BYTES + 1)
    files = verify_release_payload(data, archive_digest=pins['sha256'],
                                   file_digests=pins['files'])
    if json.loads(files['package.json']) != MANIFEST:
        raise ValueError('Unexpected Mapster package manifest')
    return data


def review_private_archive(archive_path, pins, context):
    """Describe a verified Mapster package without changing package or map data."""
    plan = plan_install(MANIFEST, context)
    _verify_archive(archive_path, pins)
    return {'id': MANIFEST['family'], 'name': 'Mapster', 'version': MANIFEST['version'],
            'sha256': pins['sha256'], 'action': plan.action,
            'config_namespace': plan.config_namespace}


def activate_private_archive(package_root, archive_path, pins, context):
    """Activate approved bytes under the package root, separate from map data."""
    plan = plan_install(MANIFEST, context)
    data = _verify_archive(archive_path, pins)
    root = Path(package_root)
    with _lock:
        root.mkdir(parents=True, exist_ok=True)
        archive = root / (pins['sha256'] + '.zip')
        _replace(archive, data)
        marker = root / 'active.json'
        previous = json.loads(marker.read_bytes()) if marker.is_file() else None
        record = {'sha256': pins['sha256'], 'version': MANIFEST['version'],
                  'config_namespace': plan.config_namespace}
        if previous and previous.get('active') == record:
            return plan
        previous_active = previous.get('active') if previous else None
        state = {'active': record, 'previous': previous_active,
                 'legacy_available': previous_active is None and plan.previous_package == 'mapster'}
        _replace(marker, (json.dumps(state, sort_keys=True) + '\n').encode())
    return plan


def active_private_payload(package_root, pins, context):
    """Recheck application authority and the exact active payload before load."""
    authorize_execution(MANIFEST, context)
    root = Path(package_root)
    with _lock:
        marker = root / 'active.json'
        if not marker.is_file():
            return None
        record = json.loads(marker.read_bytes()).get('active')
        if record is None:
            return None
        if record['sha256'] != pins['sha256'] or record['config_namespace'] != 'mapster':
            raise ValueError('Active Mapster+ release differs from the approved inventory')
        with (root / (pins['sha256'] + '.zip')).open('rb') as archive:
            data = archive.read(MAX_ARCHIVE_BYTES + 1)
        return verify_release_payload(data, archive_digest=pins['sha256'],
                                      file_digests=pins['files'])


def restore_legacy_mapster(package_root, context):
    """Deactivate the private package after a first-time legacy upgrade."""
    authorize_execution(MANIFEST, context)
    marker = Path(package_root) / 'active.json'
    with _lock:
        state = json.loads(marker.read_bytes())
        if state['active'] is None or state['previous'] is not None or not state['legacy_available']:
            raise ValueError('Legacy rollback requires an active first-time Mapster+ upgrade')
        _replace(marker, b'{"active":null,"previous":null,"legacy_available":true}\n')

def bind_active_mapster(host, package_root, pins, context_provider):
    """Bind only the active approved package and its matching installed processors."""
    payload = active_private_payload(package_root, pins, context_provider())
    if payload is None:
        return False
    runtime = Path(operations.__file__).parent
    for name, data in payload.items():
        if name.startswith('runtime/'):
            installed = runtime / Path(name).relative_to('runtime')
            if installed.read_bytes() != data:
                raise ValueError('Installed Mapster+ host files differ from the active archive')
    processors = (operations, operations.caddx_kmz, operations.caddx_map_composite,
                  operations.caddx_cot, operations.caddx_map_composite.tiles)
    if any(Path(module.__file__).resolve().parent != runtime.resolve() for module in processors):
        raise ValueError('Mapster+ processors were loaded from a different installation')

    def active_context():
        context = context_provider()
        authorize_execution(MANIFEST, context)
        with _lock:
            marker = Path(package_root) / 'active.json'
            try:
                state = json.loads(marker.read_bytes())
                active = state.get('active')
            except (OSError, ValueError, AttributeError) as error:
                raise MapsterPackageChanged() from error
            if not isinstance(active, dict) or active.get('sha256') != pins['sha256']:
                raise MapsterPackageChanged()
        return context

    host.configure_mapster_plus_operations(operations.MapsterPlusOperations(active_context))
    return True


def start_installed_mapster(host, package_root, bundled_archive, pins, context_provider):
    """Activate the bundled release once and bind it before serving requests.

    A persisted inactive marker records an operator rollback. Startup must
    respect that state instead of reinstalling the bundled release.
    """
    root = Path(package_root)
    with _lock:
        marker = root / 'active.json'
        if not marker.exists():
            activate_private_archive(root, bundled_archive, pins, context_provider())
        return bind_active_mapster(host, root, pins, context_provider)
