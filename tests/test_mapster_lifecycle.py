"""Mapster engine removal against an isolated receiver filesystem fixture."""
from hashlib import sha256
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'host'))
import mapster_lifecycle as lifecycle  # noqa: E402


@pytest.mark.parametrize('condition', ['clear', 'running', 'foreign-process', 'unapproved', 'locked', 'interrupted', 'foreign-flag'])
def test_unload_removes_the_approved_engine_and_map_state(tmp_path, monkeypatch, condition):
    root = tmp_path / 'ascent'
    bin_dir = root / 'bin'
    bin_dir.mkdir(parents=True)
    state = tmp_path / 'widget-state'
    state.mkdir()
    boot = tmp_path / 'startup'
    boot.write_bytes(b'fixture boot hook')
    engine = bin_dir / 'ascent_map_engine'
    starter = root / 'ascent-start.sh'
    bridge = bin_dir / 'ascent_runtime_bridge'
    overlay = bin_dir / 'libascent_frame_overlay.so'
    for path in (engine, starter, bridge, overlay):
        path.write_bytes(path.name.encode())
    flag = root / 'var' / 'show_map'
    flag.parent.mkdir()
    flag.write_bytes(b'foreign' if condition == 'foreign-flag' else b'')
    marker = state / 'mapster.unloaded'
    picker = state / 'ascent_picker_geom'
    picker.write_bytes(b'layout fixture')
    manifest = root / 'ascent.manifest'
    original = ''.join(f'{sha256(path.read_bytes()).hexdigest()}  {path.relative_to(root)}\n'
                       for path in (engine, starter, bridge, overlay))
    manifest.write_text(original)
    for name, value in {
        'ROOT': root, 'STATE': state, 'BOOT_HOOK': boot,
        'ENGINE_DIGEST': sha256(engine.read_bytes()).hexdigest(),
        'STARTER_DIGEST': sha256(starter.read_bytes()).hexdigest(),
        'BOOT_HOOK_DIGEST': sha256(boot.read_bytes()).hexdigest(),
    }.items():
        monkeypatch.setattr(lifecycle, name, str(value))
    if condition == 'unapproved':
        engine.write_text('unknown fixture engine')
    if condition == 'locked':
        (root / '.mapster-unload-lock').mkdir()

    def run(command, timeout):
        prefix = 'pidof() { return 1; }; '
        if condition in ('running', 'foreign-process') and 'owned_pids()' in command:
            proc_dir = tmp_path / 'proc' / '321'
            proc_dir.mkdir(parents=True)
            target = engine if condition == 'running' else bridge
            (proc_dir / 'exe').symlink_to(target)
            stopped = tmp_path / 'stopped'
            prefix = (
                f'pidof() {{ if [ ! -f {stopped} ]; then echo 321; else return 1; fi; }}; '
                f'kill() {{ test "$1" = 321 && touch {stopped}; }}; '
            )
            command = command.replace('/proc/', str(proc_dir.parent) + '/')
        if condition == 'interrupted':
            prefix += 'mv() { case "$1" in */remaining) return 9;; esac; command mv "$@"; }; '
        proc = subprocess.run(['sh', '-c', prefix + command], capture_output=True,
                              text=True, timeout=5)
        return {'rc': proc.returncode, 'stdout': proc.stdout}

    session = SimpleNamespace(transport=SimpleNamespace(run=run))
    initial = lifecycle.status(session)
    if condition == 'unapproved':
        assert initial['error'] == 'MAPSTER_OWNERSHIP_UNVERIFIED'
    else:
        assert initial == {'ok': True, 'installed_version': '1.2.3', 'files_present': True}
    assert not marker.exists()
    result = lifecycle.unload(session)
    assert bridge.exists()
    assert overlay.exists()
    assert starter.exists()
    assert boot.read_bytes() == b'fixture boot hook'
    assert picker.read_bytes() == b'layout fixture'
    if condition in ('clear', 'running'):
        assert result == {'ok': True, 'effects': 'REMOVED'}
        assert not engine.exists() and not flag.exists()
        assert marker.is_file()
        assert lifecycle.status(session) == {'ok': True, 'installed_version': None, 'files_present': False}
        assert manifest.read_text() == ''.join(line for line in original.splitlines(keepends=True)
                                                if 'bin/ascent_map_engine' not in line)
    else:
        assert not result['ok']
        assert engine.exists()
        assert flag.read_bytes() == (b'foreign' if condition == 'foreign-flag' else b'')
        assert not marker.exists()
        assert manifest.read_text() == original
    assert (root / '.mapster-unload-lock').exists() == (condition == 'locked')
    assert (tmp_path / 'stopped').exists() == (condition == 'running')
    if condition == 'interrupted':
        assert result['error'] == 'MAPSTER_REMOVAL_UNCONFIRMED'


def test_standalone_archive_supplies_the_receiver_lifecycle_module(tmp_path):
    import os
    from zipfile import ZipFile

    from tools.build_mapster_widget import build

    bundle = tmp_path / 'mapster.zip'
    build(bundle, source_tree=True)
    with ZipFile(bundle) as archive:
        archive.extractall(tmp_path / 'package')
    host = tmp_path / 'package' / 'host'
    result = subprocess.run([
        sys.executable, '-I', '-B', '-c',
        'import sys; sys.path.insert(0, sys.argv[1]); import widget_server', str(host),
    ], env={**os.environ, 'MAPSTER_DATA_DIR': str(tmp_path / 'data')}, capture_output=True, timeout=10)
    assert result.returncode == 0, result.stderr.decode()


@pytest.mark.parametrize('case', ['fresh', 'reload', 'bad-upload', 'foreign-file', 'interrupted'])
def test_receiver_install_transaction(tmp_path, case):
    project = Path(__file__).resolve().parents[1]
    script = (project / 'receiver/install-max.sh').read_text()
    root = tmp_path / 'opt/ascent'
    runtime = tmp_path / 'usrdata/ascent/runtime'
    state = tmp_path / 'usrdata/ascent/widget_state'
    boot = tmp_path / 'etc/init.d/S99zascent'
    for remote, path in {'/opt/ascent': root, '/usrdata/ascent/runtime': runtime,
                         '/usrdata/ascent/widget_state': state, '/etc/init.d/S99zascent': boot}.items():
        script = script.replace(remote, str(path))
    destinations = {
        'ascent_map_engine': [root / 'bin/ascent_map_engine'],
        'ascent_runtime_bridge': [root / 'bin/ascent_runtime_bridge', runtime / 'ascent_runtime_bridge'],
        'libascent_frame_overlay.so': [root / 'bin/libascent_frame_overlay.so'],
        'ascent-start.sh': [root / 'ascent-start.sh'],
        'S99zascent': [boot],
    }
    payload = tmp_path / 'payload'
    payload.mkdir()
    import re
    for name in destinations:
        content = name.encode()
        (payload / name).write_bytes(content)
        script = re.sub(r'(\b' + re.escape(name) + r'\|[^|\n]+\|)[0-9a-f]{64}',
                        lambda match: match[1] + sha256(content).hexdigest(), script)
    manifest = root / 'ascent.manifest'
    engine = destinations['ascent_map_engine'][0]
    if case == 'reload':
        shared = root / 'bin/ascent_picker_overlay'
        shared.parent.mkdir(parents=True)
        shared.write_bytes(b'shared')
        manifest.write_text(f'{sha256(b"shared").hexdigest()} bin/ascent_picker_overlay\n')
    if case == 'foreign-file':
        boot.parent.mkdir(parents=True)
        boot.write_bytes(b'foreign hook')
    if case == 'bad-upload':
        (payload / 'S99zascent').write_bytes(b'corrupt')
    if case == 'interrupted':
        script = 'ln() { case "$2" in */S99zascent) return 9;; esac; command ln "$@"; };\n' + script
    result = subprocess.run(['sh', '-c', script, 'fixture', str(payload)], capture_output=True,
                            text=True, timeout=5)
    assert not (root / '.mapster-unload-lock').exists()
    if case in ('fresh', 'reload'):
        assert result.returncode == 0, result.stderr
        assert result.stdout.strip() == 'MAPSTER_FILES_VERIFIED'
        assert (state / 'mapster.unloaded').is_file()
        for name, paths in destinations.items():
            assert all(path.read_bytes() == name.encode() for path in paths)
        if case == 'reload':
            assert 'bin/ascent_picker_overlay' in manifest.read_text()
        again = subprocess.run(['sh', '-c', script, 'fixture', str(payload)], capture_output=True,
                               check=True, timeout=5)
        assert again.stdout.strip() == b'MAPSTER_FILES_VERIFIED'
    else:
        assert result.returncode != 0
        assert not engine.exists() and not manifest.exists()
        assert not (state / 'mapster.unloaded').exists()
        if case == 'foreign-file':
            assert boot.read_bytes() == b'foreign hook'
        if case == 'bad-upload':
            assert not root.exists()
        assert not list(tmp_path.rglob('*.stage.*'))
