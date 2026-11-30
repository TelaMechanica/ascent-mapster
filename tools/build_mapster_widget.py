"""Build an independent ASCENT Mapster bench bundle from a committed revision.

Deterministic ZIP: fixed member order, zeroed timestamps, per-file sha256 in a
manifest (schema 'ascent.mapster.bench-bundle.v1'). Two runs of the same input
produce byte-identical archives.

Default mode reads each member from a committed Git revision (like the standalone
Tracker builder). ``--source-tree DIR`` reads the members from a checkout on disk
instead, for local pre-commit verification where no commit exists yet; given
identical file contents both modes emit the identical archive.
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import subprocess
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]

# Standalone monitor runtime set (host + widget + receiver + docs). The vendored
# map_sources/*.xml catalogue is appended dynamically, sorted, so new source
# definitions are picked up without editing this list.
FILES = (
    'host/caddx_cot.py',
    'host/caddx_display_profiles.py',
    'host/caddx_kmz.py',
    'host/caddx_map_composite.py',
    'host/caddx_map_feed.py',
    'host/caddx_map_tiles.py',
    'host/caddx_mgrs.py',
    'host/caddx_rc_actions.py',
    'host/caddx_tile_image.py',
    'host/caddx_vrx_runtime.py',
    'host/caddx_widget_config.py',
    'host/map_rc_control.py',
    'host/map_rc_source.py',
    'host/map_service.py',
    'host/mapster_lifecycle.py',
    'host/mapster_storage.py',
    'host/native_rc_observer.py',
    'host/runtime_readiness.py',
    'host/stored_map_names.py',
    'host/widget_server.py',
    'host/device_tools/map_compositor.cs',
    'host/device_tools/map_compositor.ps1',
    'host/requirements.txt',
    'widget/index.html',
    'widget/mapster.css',
    'widget/mapster.js',
    'widget/vendor/leaflet/leaflet.css',
    'widget/vendor/leaflet/leaflet.js',
    'receiver/S99zascent',
    'receiver/ascent-start.sh',
    'receiver/install-max.sh',
    'docs/mapster-widget.md',
)


def _map_sources():
    base = ROOT / 'host' / 'map_sources'
    return tuple(sorted(
        p.relative_to(ROOT).as_posix() for p in base.rglob('*') if p.is_file()))


def git(*args):
    return subprocess.check_output(('git', '-C', str(ROOT), *args))


def _read_git(commit, name):
    return git('show', f'{commit}:{name}')


def _read_tree(_commit, name):
    return (ROOT / name).read_bytes()


def build(output, revision='HEAD', source_tree=False):
    names = FILES + _map_sources()
    if source_tree:
        read, commit = _read_tree, 'WORKTREE'
    else:
        commit = git('rev-parse', '--verify', '--end-of-options',
                     revision + '^{commit}').decode().strip()
        read = _read_git
    payload = {name: read(commit, name) for name in names}
    manifest = {
        'id': 'mapster',
        'schema': 'ascent.mapster.bench-bundle.v1',
        'source_commit': commit,
        'files': {name: sha256(blob).hexdigest() for name, blob in payload.items()},
    }
    members = (*payload.items(),
               ('mapster-bundle.json', json.dumps(manifest, indent=2).encode() + b'\n'))
    with ZipFile(output, 'x', compression=ZIP_DEFLATED) as archive:
        for name, blob in members:
            archive.writestr(ZipInfo(name), blob, compress_type=ZIP_DEFLATED)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--revision', default='HEAD')
    parser.add_argument('--source-tree', action='store_true',
                        help='Read members from the working tree instead of Git')
    options = parser.parse_args()
    build(options.output, options.revision, options.source_tree)
