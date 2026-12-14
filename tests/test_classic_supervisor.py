"""Classic Mapster suppression must leave the shared supervisor running."""

from pathlib import Path
import subprocess
import time

import pytest


@pytest.mark.parametrize('starts_unloaded', [False, True])
@pytest.mark.parametrize('mapster_only', [False, True])
def test_classic_supervisor_stops_only_mapster(tmp_path, starts_unloaded, mapster_only):
    from tools.build_classic_mapster_only_supervisor import build

    project = Path(__file__).resolve().parents[1]
    source = (build().decode() if mapster_only
              else (project / 'receiver' / 'classic-supervisor.sh').read_text())
    root = tmp_path / 'native'
    root.mkdir()
    volatile = tmp_path / 'volatile'
    volatile.mkdir()
    (volatile / 'ascent-native-supervisor').mkdir()
    marker = tmp_path / 'mapster.unloaded'
    candidate = root / 'native-start.sh'
    candidate.write_text(source.replace('/tmp/', str(volatile) + '/')
                         .replace('/usrdata/ascent/native-widgets-v1', str(root))
                         .replace('/usrdata/ascent/widget_state/mapster.unloaded', str(marker))
                         .replace('sleep 3', 'sleep 0.05').replace('sleep 1', 'sleep 0.15'))
    (root / '.enabled').touch()
    saved_visibility = 'hide\n' if starts_unloaded else 'show\n'
    (root / 'layout').mkdir()
    (root / 'layout/ascent_overlay_visible').write_text(saved_visibility)
    visibility = volatile / 'ascent_overlay_visible'
    visibility.write_text('show\n' if starts_unloaded else 'hide\n')
    names = ('ascent_picker_rt', 'ascent_picker_overlay', 'ascent_map_engine', 'ascent_runtime_bridge')
    for name in names if not mapster_only else names[2:]:
        file = root / name
        file.write_text(f'#!/bin/sh\necho "$$" > "{root / (name + ".pid")}"\n'
                        'trap "exit 0" TERM\nwhile :; do sleep 0.03; done\n')
        file.chmod(0o755)

    def pid(name):
        try:
            return int((root / (name + '.pid')).read_text())
        except (FileNotFoundError, ValueError):
            return None

    def wait_for(predicate):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(0.02)
        raise AssertionError('Supervisor did not settle')

    map_name = 'ascent_map_engine'
    picker_names = ('ascent_picker_rt', 'ascent_picker_overlay')
    shared = [name for name in names if name != map_name and (not mapster_only or name not in picker_names)]
    if starts_unloaded:
        marker.touch()
    supervisor = subprocess.Popen(['sh', str(candidate), 'supervise'])
    try:
        wait_for(lambda: all(pid(name) for name in shared))
        assert visibility.read_text() == saved_visibility
        original_shared = {name: pid(name) for name in shared}
        original_map = None
        if not starts_unloaded:
            wait_for(lambda: pid(map_name))
            original_map = pid(map_name)
            marker.touch()
            wait_for(lambda: not Path(f'/proc/{original_map}').exists())
        time.sleep(0.18)
        assert supervisor.poll() is None
        assert pid(map_name) == original_map
        assert all(Path(f'/proc/{value}').exists() for value in original_shared.values())
        engine = root / map_name
        staged_engine = tmp_path / map_name
        engine.rename(staged_engine)
        time.sleep(0.18)
        assert pid(map_name) == original_map
        assert {name: pid(name) for name in shared} == original_shared
        staged_engine.rename(engine)
        marker.unlink()
        wait_for(lambda: pid(map_name) not in (None, original_map))
        assert {name: pid(name) for name in shared} == original_shared
        if mapster_only:
            assert all(pid(name) is None for name in picker_names)
    finally:
        supervisor.terminate()
        supervisor.wait(timeout=5)


def test_classic_supervisor_update_keeps_control_records_in_sync(monkeypatch):
    import json
    from hashlib import sha256

    tools = Path(__file__).resolve().parents[1] / 'tools'
    monkeypatch.syspath_prepend(str(tools))
    import verify_classic_receiver_package as package

    legacy = b'legacy fixture'
    candidate = b'candidate fixture'
    previous_digest = sha256(legacy).hexdigest()
    candidate_digest = sha256(candidate).hexdigest()
    picker_digest = sha256(b'picker fixture').hexdigest()
    engine = 'ascent_map_engine'
    engine_digest = package.COMPONENTS[engine]
    files = {'native-start.sh': previous_digest, 'ascent_picker_rt': picker_digest, engine: engine_digest}
    checksums = f'{previous_digest}  native-start.sh\n{picker_digest}  ascent_picker_rt\n'
    checksums += f'{engine_digest}  {engine}\n'
    original = {
        'native-start.sh': legacy,
        'manifest.json': json.dumps({'files': files, 'revision': 12}).encode(),
        'payload.sha256': checksums.encode(),
    }
    monkeypatch.setattr(package, 'LEGACY_CONTROL_FILES',
                        {name: sha256(data).hexdigest() for name, data in original.items()})
    monkeypatch.setattr(package, 'SUPERVISOR_SHA256', candidate_digest)
    updated = package.supervisor_update_plan(original, candidate)

    assert updated['native-start.sh'] == candidate
    manifest = json.loads(updated['manifest.json'])
    assert manifest['files'] == dict(files, **{'native-start.sh': candidate_digest})
    assert manifest['lifecycle_candidate']['hardware_qualified'] is False
    assert updated['payload.sha256'].decode() == checksums.replace(previous_digest, candidate_digest)
    loaded = {name: updated[name] for name in ('manifest.json', 'payload.sha256')}
    unloaded = package.engine_control_plan(original, candidate, loaded, load=False)
    assert json.loads(unloaded['manifest.json'])['files'] == {
        'native-start.sh': candidate_digest, 'ascent_picker_rt': picker_digest,
    }
    assert unloaded['payload.sha256'] == loaded['payload.sha256'].split(engine_digest.encode())[0]
    assert package.engine_control_plan(original, candidate, unloaded, load=True) == loaded
    assert package.engine_control_plan(original, candidate, unloaded, load=False) == {}
    with pytest.raises(ValueError, match='complete state'):
        package.engine_control_plan(
            original, candidate, {**loaded, 'payload.sha256': unloaded['payload.sha256']}, load=False,
        )

    for name in original:
        with pytest.raises(ValueError, match=name):
            package.supervisor_update_plan({**original, name: b'tampered'}, candidate)
    with pytest.raises(ValueError, match='candidate differs'):
        package.supervisor_update_plan(original, b'tampered')


def test_classic_unload_plan_preserves_shared_bridge(monkeypatch):
    import json

    tools = Path(__file__).resolve().parents[1] / 'tools'
    monkeypatch.syspath_prepend(str(tools))
    import verify_classic_receiver_package as package

    profile = {'device_name': 'Ascent_VRX', 'firmware': 'Ascent_G_Gnd_19_2_14'}
    identity = {**profile, 'serial_number': 'fixture-classic'}
    manifest = json.dumps({'receiver_profile': profile}).encode()
    monkeypatch.setattr(package, 'verify', lambda _: {'receiver-components.json': manifest})
    inventory = {**package.SHARED_REQUIREMENTS, **package.COMPONENTS}
    assert package.receiver_unload_plan(Path('fixture.zip'), identity, inventory) == (
        'ascent_map_engine',
    )
    absent = {**inventory, 'ascent_map_engine': None}
    assert package.receiver_unload_plan(Path('fixture.zip'), identity, absent) == ()
    for name in ('ascent_map_engine', 'ascent_runtime_bridge', 'native-start.sh'):
        with pytest.raises(ValueError, match=name):
            package.receiver_unload_plan(Path('fixture.zip'), identity, {**inventory, name: 'foreign'})
    with pytest.raises(ValueError, match='profile differs'):
        package.receiver_unload_plan(Path('fixture.zip'), {**identity, 'serial_number': ''}, inventory)


def test_classic_status_requires_files_marker_and_process_to_agree(monkeypatch):
    import json

    tools = Path(__file__).resolve().parents[1] / 'tools'
    monkeypatch.syspath_prepend(str(tools))
    import verify_classic_receiver_package as package

    manifest = json.dumps({'receiver_profile': {'device_name': 'Ascent_VRX'}}).encode()
    monkeypatch.setattr(package, 'verify', lambda _: {'receiver-components.json': manifest})
    identity = {'device_name': 'Ascent_VRX', 'serial_number': 'fixture-classic'}
    installed = {**package.SHARED_REQUIREMENTS, **package.COMPONENTS}
    removed = {**installed, 'ascent_map_engine': None}

    def status(inventory, marker, running):
        return package.receiver_lifecycle_status(
            Path('fixture.zip'), identity, inventory, unload_marker=marker, engine_running=running,
        )

    assert status(installed, False, True) == 'loaded'
    assert status(removed, True, False) == 'unloaded'
    assert status(removed, False, False) == 'absent'
    assert status(installed, True, False) == 'unverified'
    assert status(removed, True, True) == 'unverified'
    assert status(installed, False, False) == 'unverified'
    assert status({**installed, 'ascent_runtime_bridge': None}, False, True) == 'unverified'
    with pytest.raises(ValueError, match='observation is incomplete'):
        status(removed, True, None)


def test_classic_read_only_inventory_rejects_symlinks(tmp_path, monkeypatch):
    from hashlib import sha256
    from host import mapster_classic_inventory as inventory

    root = tmp_path / 'native'
    root.mkdir()
    marker = tmp_path / 'state' / 'mapster.unloaded'
    monkeypatch.setattr(inventory, 'ROOT', str(root))
    monkeypatch.setattr(inventory, 'MARKER', str(marker))
    engine = root / 'ascent_map_engine'
    engine.write_bytes(b'fixture engine')
    command = ['sh', '-c', inventory.inventory_command()]
    snapshot = subprocess.check_output(command, text=True)
    rows, marked, running = inventory.parse_inventory(snapshot)
    assert running is False
    assert set(rows) == set(inventory.FILES)
    assert marked is False
    assert rows[engine.name] == sha256(engine.read_bytes()).hexdigest()
    assert rows['ascent_runtime_bridge'] is None
    with pytest.raises(ValueError, match='Invalid'):
        inventory.parse_inventory(snapshot + 'marker absent\n')
    with pytest.raises(ValueError, match='Incomplete'):
        inventory.parse_inventory(snapshot.replace('marker absent\n', ''))
    with pytest.raises(ValueError, match='digest'):
        inventory.parse_inventory(snapshot.replace(rows[engine.name], 'bad-digest'))

    marker.parent.mkdir()
    marker.touch()
    assert 'marker present' in subprocess.check_output(command, text=True)
    marker.unlink()
    marker.symlink_to(engine)
    assert subprocess.run(command, capture_output=True).returncode != 0
    marker.unlink()
    engine.unlink()
    engine.symlink_to(tmp_path / 'missing')
    assert subprocess.run(command, capture_output=True).returncode != 0


def test_classic_inventory_observes_the_exact_engine_process(tmp_path, monkeypatch):
    from host import mapster_classic_inventory as inventory

    root = tmp_path / 'native'
    root.mkdir()
    proc = tmp_path / 'proc'
    pid = proc / '42'
    pid.mkdir(parents=True)
    engine = root / 'ascent_map_engine'
    engine.touch()
    exe = pid / 'exe'
    exe.symlink_to(engine)
    monkeypatch.setattr(inventory, 'ROOT', str(root))
    monkeypatch.setattr(inventory, 'PROC', str(proc))
    monkeypatch.setattr(inventory, 'MARKER', str(tmp_path / 'mapster.unloaded'))
    command = ['sh', '-c', inventory.inventory_command()]
    assert inventory.parse_inventory(subprocess.check_output(command, text=True))[2] is True
    exe.unlink()
    exe.symlink_to(str(engine) + ' (deleted)')
    assert subprocess.run(command, capture_output=True).returncode != 0
    exe.unlink()
    exe.symlink_to(tmp_path / 'foreign' / engine.name)
    assert inventory.parse_inventory(subprocess.check_output(command, text=True))[2] is False


def test_classic_status_uses_reviewed_transport_and_rejects_failed_probe():
    from types import SimpleNamespace
    from unittest.mock import Mock

    from host import mapster_classic_inventory as inventory

    snapshot = ''.join(f'{name} absent\n' for name in inventory.FILES)
    snapshot += 'marker present\nengine_running no\n'
    run = Mock(return_value={'rc': 0, 'stdout': snapshot})
    session = SimpleNamespace(transport=SimpleNamespace(run=run))

    assert inventory.status(session) == {
        'ok': True, 'files': dict.fromkeys(inventory.FILES),
        'unload_marker': True, 'engine_running': False,
    }
    run.assert_called_once_with(inventory.inventory_command(), timeout=20)
    error = {'ok': False, 'error': 'MAPSTER_CLASSIC_INVENTORY_UNVERIFIED'}
    for reply in ({'rc': 1, 'stdout': snapshot}, {'rc': 0, 'stdout': ''},
                  {'rc': 0, 'stdout': None}):
        run.return_value = reply
        assert inventory.status(session) == error


def test_classic_status_worker_through_ac_reviewed_runner(tmp_path):
    from dataclasses import asdict, replace

    runner = pytest.importorskip('ascent_core.reviewed_receiver_program')
    ReceiverProgram, run_receiver_program = runner.ReceiverProgram, runner.run_receiver_program
    from ascent_core.service_access import AccessDenied
    from host import mapster_classic_inventory as inventory
    from tools.build_classic_status_program import build

    path = tmp_path / 'classic-status.zip'
    program = ReceiverProgram(**build(path))
    duplicate = tmp_path / 'duplicate.zip'
    assert build(duplicate) == asdict(program)
    assert duplicate.read_bytes() == path.read_bytes()

    def execute(command, timeout):
        assert command == inventory.inventory_command()
        assert timeout == 20
        snapshot = ''.join(f'{name} absent\n' for name in inventory.FILES)
        return {'rc': 0, 'stdout': snapshot + 'marker present\nengine_running no\n'}

    receipt = run_receiver_program(path.read_bytes(), program, execute)
    assert receipt['ok'] is True
    assert receipt['unload_marker'] is True
    assert receipt['engine_running'] is False
    with pytest.raises(AccessDenied, match='COMMAND_UNAPPROVED'):
        run_receiver_program(path.read_bytes(), replace(program, command_timeouts={}), execute)


def test_classic_unload_transaction_preserves_shared_payload(tmp_path, monkeypatch):
    from hashlib import sha256
    import json
    import os
    from shutil import which

    host = Path(__file__).resolve().parents[1] / 'host'
    monkeypatch.syspath_prepend(str(host))
    import mapster_classic_unload as unload
    import mapster_classic_load as load

    root = tmp_path / 'native'
    root.mkdir()
    state = tmp_path / 'state'
    state.mkdir()
    marker = state / 'mapster.unloaded'
    payload = {'ascent_map_engine': b'engine', 'ascent_picker_rt': b'picker', 'native-start.sh': b'supervisor'}
    digests = {name: sha256(data).hexdigest() for name, data in payload.items()}
    for name, data in payload.items():
        (root / name).write_bytes(data)

    def records(files):
        manifest = json.dumps({'files': files}, indent=2, sort_keys=True) + '\n'
        checksums = ''.join(f'{digest}  {name}\n' for name, digest in files.items())
        return manifest.encode(), checksums.encode()

    loaded = records(digests)
    unloaded = records({name: digest for name, digest in digests.items() if name != 'ascent_map_engine'})
    for key, value in {
        'ROOT': str(root), 'MARKER': str(marker), 'PROC': str(tmp_path / 'proc'),
        'ENGINE': digests['ascent_map_engine'], 'SUPERVISOR': digests['native-start.sh'],
        'LOADED_MANIFEST': sha256(loaded[0]).hexdigest(), 'LOADED_CHECKSUMS': sha256(loaded[1]).hexdigest(),
        'UNLOADED_MANIFEST': sha256(unloaded[0]).hexdigest(), 'UNLOADED_CHECKSUMS': sha256(unloaded[1]).hexdigest(),
    }.items():
        monkeypatch.setattr(unload, key, value)
        if key != 'PROC':
            monkeypatch.setattr(load, key, value)
    (root / 'manifest.json').write_bytes(loaded[0])
    (root / 'payload.sha256').write_bytes(loaded[1])
    command = ['sh', '-c', unload.unload_command()]
    picker = root / 'ascent_picker_rt'
    picker.write_bytes(b'unknown')
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert not marker.exists()
    assert (root / 'ascent_map_engine').exists()
    picker.write_bytes(payload[picker.name])
    tools = tmp_path / 'bin'
    tools.mkdir()
    real_mv = which('mv')
    fail_move = tools / 'mv'
    fail_move.write_text(
        '#!/bin/sh\ncase "$1" in */.mapster-classic-unload/checksums) exit 1 ;; esac\n'
        f'exec "{real_mv}" "$@"\n',
    )
    fail_move.chmod(0o755)
    env = {**os.environ, 'PATH': f"{tools}:{os.environ['PATH']}"}
    assert subprocess.run(command, capture_output=True, env=env).returncode != 0
    assert not marker.exists()
    assert (root / 'ascent_map_engine').read_bytes() == payload['ascent_map_engine']
    assert (root / 'manifest.json').read_bytes() == loaded[0]
    assert (root / 'payload.sha256').read_bytes() == loaded[1]
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_REMOVED'
    assert marker.is_file()
    assert not (root / 'ascent_map_engine').exists()
    assert picker.read_bytes() == payload[picker.name]
    assert (root / 'manifest.json').read_bytes() == unloaded[0]
    assert (root / 'payload.sha256').read_bytes() == unloaded[1]
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_REMOVED'

    staging = tmp_path / 'staging'
    staging.mkdir()
    monkeypatch.setattr(load, 'STAGING', str(staging))
    (staging / 'manifest.json').write_bytes(loaded[0])
    (staging / 'payload.sha256').write_bytes(loaded[1])
    engine = staging / 'ascent_map_engine'
    engine.write_bytes(b'tampered engine')
    restore = ['sh', '-c', load.restore_command()]
    assert subprocess.run(restore, capture_output=True).returncode != 0
    assert marker.exists()
    assert (root / 'payload.sha256').read_bytes() == unloaded[1]
    engine.write_bytes(payload['ascent_map_engine'])
    assert subprocess.run(restore, capture_output=True, env=env).returncode != 0
    assert marker.exists()
    assert not (root / 'ascent_map_engine').exists()
    assert (root / 'manifest.json').read_bytes() == unloaded[0]
    assert (root / 'payload.sha256').read_bytes() == unloaded[1]
    assert subprocess.check_output(restore, text=True).strip() == 'MAPSTER_CLASSIC_RESTORED'
    assert not marker.exists()
    assert (root / 'ascent_map_engine').read_bytes() == payload['ascent_map_engine']
    assert (root / 'ascent_map_engine').stat().st_mode & 0o111
    assert (root / 'manifest.json').read_bytes() == loaded[0]
    assert (root / 'payload.sha256').read_bytes() == loaded[1]
    assert picker.read_bytes() == payload[picker.name]
    assert subprocess.check_output(restore, text=True).strip() == 'MAPSTER_CLASSIC_RESTORED'


def test_classic_unload_worker_through_ac_reviewed_runner(tmp_path):
    from dataclasses import replace

    runner = pytest.importorskip('ascent_core.reviewed_receiver_program')
    ReceiverProgram, run_receiver_program = runner.ReceiverProgram, runner.run_receiver_program
    from ascent_core.service_access import AccessDenied
    from host.mapster_classic_unload import unload_command
    from tools.build_classic_status_program import build

    path = tmp_path / 'classic-unload.zip'
    program = ReceiverProgram(**build(path, 'unload'))

    def execute(command, timeout):
        assert command == unload_command()
        assert timeout == 35
        return {'rc': 0, 'stdout': 'MAPSTER_CLASSIC_REMOVED\n'}

    assert run_receiver_program(path.read_bytes(), program, execute) == {'ok': True, 'effects': 'REMOVED'}
    with pytest.raises(AccessDenied, match='COMMAND_UNAPPROVED'):
        run_receiver_program(path.read_bytes(), replace(program, command_timeouts={}), execute)


def test_classic_load_worker_through_ac_reviewed_runner(tmp_path):
    from dataclasses import replace

    runner = pytest.importorskip('ascent_core.reviewed_receiver_program')
    ReceiverProgram, run_receiver_program = runner.ReceiverProgram, runner.run_receiver_program
    from ascent_core.service_access import AccessDenied
    from host.mapster_classic_load import restore_command
    from tools.build_classic_status_program import build

    path = tmp_path / 'classic-load.zip'
    program = ReceiverProgram(**build(path, 'load'))

    def execute(command, timeout):
        assert command == restore_command()
        assert timeout == 35
        return {'rc': 0, 'stdout': 'MAPSTER_CLASSIC_RESTORED\n'}

    assert run_receiver_program(path.read_bytes(), program, execute) == {'ok': True, 'effects': 'RESTORED'}
    with pytest.raises(AccessDenied, match='COMMAND_UNAPPROVED'):
        run_receiver_program(path.read_bytes(), replace(program, command_timeouts={}), execute)


@pytest.fixture
def migration_case(tmp_path, monkeypatch):
    from hashlib import sha256
    from host import mapster_classic_migrate as migrate

    root = tmp_path / 'runtime'
    stage = tmp_path / 'stage'
    root.mkdir()
    stage.mkdir()
    picker = root / 'ascent_picker_rt'
    picker.write_bytes(b'picker')
    picker_digest = sha256(picker.read_bytes()).hexdigest()

    def write_payload(directory, supervisor):
        digest = sha256(supervisor).hexdigest()
        manifest = b'manifest ' + supervisor
        checksums = f'{digest}  native-start.sh\n{picker_digest}  {picker.name}\n'.encode()
        records = {'native-start.sh': supervisor, 'manifest.json': manifest, 'payload.sha256': checksums}
        for name, content in records.items():
            (directory / name).write_bytes(content)
        return records

    old = write_payload(root, b'legacy')
    new = write_payload(stage, b'marker-aware')
    for name, key in (('native-start.sh', 'SUPERVISOR'), ('manifest.json', 'MANIFEST'),
                      ('payload.sha256', 'CHECKSUMS')):
        monkeypatch.setattr(migrate, 'LEGACY_' + key, sha256(old[name]).hexdigest())
        monkeypatch.setattr(migrate, key if key == 'SUPERVISOR' else 'LOADED_' + key,
                            sha256(new[name]).hexdigest())
    supervisor_lock = tmp_path / 'supervisor-lock'
    lease = tmp_path / 'lease'
    for key, path in {'ROOT': root, 'STAGING': stage, 'SUPERVISOR_LOCK': supervisor_lock,
                      'SUPERVISOR_LEASE': lease}.items():
        monkeypatch.setattr(migrate, key, str(path))

    return root, old, new, migrate.migrate_command(), supervisor_lock, lease


def test_classic_supervisor_migration_rejects_active_runtime_and_rolls_back(tmp_path, migration_case):
    import os
    from shutil import which

    root, old, new, script, supervisor_lock, lease = migration_case
    picker = root / 'ascent_picker_rt'
    command = ['sh', '-c', script]
    for active in (root / '.enabled', supervisor_lock, lease):
        active.touch()
        assert subprocess.run(command, capture_output=True).returncode != 0
        assert {name: (root / name).read_bytes() for name in old} == old
        active.unlink()

    tools = tmp_path / 'bin'
    tools.mkdir()
    shim = tools / 'mv'
    shim.write_text('#!/bin/sh\ncase "$1" in */next-manifest.json) exit 1 ;; esac\n'
                    f'exec "{which("mv")}" "$@"\n')
    shim.chmod(0o755)
    env = {**os.environ, 'PATH': f"{tools}:{os.environ['PATH']}"}
    assert subprocess.run(command, capture_output=True, env=env).returncode != 0
    assert {name: (root / name).read_bytes() for name in old} == old
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_MIGRATED'
    assert {name: (root / name).read_bytes() for name in new} == new
    assert picker.read_bytes() == b'picker'
    assert not (root / '.enabled').exists()
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_MIGRATED'


def test_classic_migration_worker_through_ac_reviewed_runner(tmp_path):
    from dataclasses import replace

    runner = pytest.importorskip('ascent_core.reviewed_receiver_program')
    ReceiverProgram, run_receiver_program = runner.ReceiverProgram, runner.run_receiver_program
    from ascent_core.service_access import AccessDenied
    from host.mapster_classic_migrate import migrate_command
    from tools.build_classic_status_program import build

    path = tmp_path / 'classic-migrate.zip'
    program = ReceiverProgram(**build(path, 'migrate'))

    def execute(command, timeout):
        assert command == migrate_command()
        assert timeout == 35
        return {'rc': 0, 'stdout': 'MAPSTER_CLASSIC_MIGRATED\n'}

    assert run_receiver_program(path.read_bytes(), program, execute) == {'ok': True, 'effects': 'MIGRATED'}
    with pytest.raises(AccessDenied, match='COMMAND_UNAPPROVED'):
        run_receiver_program(path.read_bytes(), replace(program, command_timeouts={}), execute)


@pytest.mark.parametrize(('stock', 'previously_enabled'), [(False, False), (True, False), (True, True)])
def test_classic_activation_verifies_all_owned_widget_processes(tmp_path, monkeypatch, stock, previously_enabled):
    from hashlib import sha256

    from host import mapster_classic_activate as activate
    from host import mapster_classic_stock_activate as stock_activate

    root = tmp_path / 'native'
    root.mkdir()
    lease = tmp_path / 'lease'
    proc = tmp_path / 'proc'
    proc.mkdir()
    marker = tmp_path / 'state' / 'mapster.unloaded'
    names = ('ascent_map_engine', 'ascent_picker_rt', 'ascent_picker_overlay', 'ascent_runtime_bridge')
    if stock:
        names = ('ascent_map_engine', 'ascent_runtime_bridge')
    files = {'manifest.json': b'fixture'}
    for name in names:
        files[name] = name.encode()
    lines = ['#!/bin/sh', 'set -e', 'case "$1" in', 'start)']
    for pid, name in enumerate(names, start=42):
        lines.extend([f'mkdir -p "{proc / str(pid)}"', f'ln -s "{root / name}" "{proc / str(pid) / "exe"}"'])
    lines.extend([f'touch "{lease}";;', f'stop) rm -f "{root / ".enabled"}";;', 'esac'])
    files['native-start.sh'] = ('\n'.join(lines) + '\n').encode()
    files['payload.sha256'] = ''.join(
        f'{sha256(files[name]).hexdigest()}  {name}\n' for name in (*names, 'native-start.sh')
    ).encode()
    for name, data in files.items():
        (root / name).write_bytes(data)
    for key, value in {
        'ROOT': str(root), 'MARKER': str(marker), 'PROC': str(proc),
        'SUPERVISOR_LOCK': str(tmp_path / 'supervisor-lock'), 'SUPERVISOR_LEASE': str(lease),
        'SUPERVISOR': sha256(files['native-start.sh']).hexdigest(),
        'LOADED_MANIFEST': sha256(files['manifest.json']).hexdigest(),
        'LOADED_CHECKSUMS': sha256(files['payload.sha256']).hexdigest(),
    }.items():
        monkeypatch.setattr(activate, key, value)
    if stock:
        monkeypatch.setattr(stock_activate, 'FILES', {
            name: sha256(files[name]).hexdigest() for name in ('native-start.sh', 'manifest.json', 'payload.sha256')
        })
    command = ['sh', '-c', (stock_activate if stock else activate).activation_command()]
    checked_file = names[1]
    (root / checked_file).write_bytes(b'tampered')
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert not (root / '.enabled').exists()
    (root / checked_file).write_bytes(files[checked_file])
    if previously_enabled:
        (root / '.enabled').touch()
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_ACTIVATED'
    assert marker.parent.is_dir()
    assert (root / '.enabled').is_file()
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_ACTIVATED'
    (proc / '43/exe').unlink()
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert (root / '.enabled').is_file()


def test_classic_activation_worker_through_ac_reviewed_runner(tmp_path):
    from dataclasses import replace

    runner = pytest.importorskip('ascent_core.reviewed_receiver_program')
    ReceiverProgram, run_receiver_program = runner.ReceiverProgram, runner.run_receiver_program
    from ascent_core.service_access import AccessDenied
    from host.mapster_classic_activate import activation_command
    from tools.build_classic_status_program import build

    path = tmp_path / 'classic-activate.zip'
    program = ReceiverProgram(**build(path, 'activate'))

    def execute(command, timeout):
        assert command == activation_command()
        assert timeout == 45
        return {'rc': 0, 'stdout': 'MAPSTER_CLASSIC_ACTIVATED\n'}

    receipt = run_receiver_program(path.read_bytes(), program, execute)
    assert receipt == {'ok': True, 'effects': 'ACTIVATED'}
    with pytest.raises(AccessDenied, match='COMMAND_UNAPPROVED'):
        run_receiver_program(path.read_bytes(), replace(program, command_timeouts={}), execute)


def test_classic_stock_stage_is_create_only(tmp_path, monkeypatch):
    from hashlib import sha256

    from host import mapster_classic_stock_install as install

    root = tmp_path / 'runtime'
    stage = tmp_path / 'stage'
    stage.mkdir()
    data = {'ascent_map_engine': b'engine', 'native-start.sh': b'supervisor'}
    monkeypatch.setattr(install, 'ROOT', str(root))
    monkeypatch.setattr(install, 'STAGING', str(stage))
    monkeypatch.setattr(install, 'FILES', {name: sha256(body).hexdigest() for name, body in data.items()})
    monkeypatch.setattr(install, 'EXECUTABLES', tuple(data))
    for name, body in data.items():
        (stage / name).write_bytes(body)
    command = ['sh', '-c', install.install_command()]
    root.mkdir()
    foreign = root / 'picker'
    foreign.write_bytes(b'existing widget')
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert foreign.read_bytes() == b'existing widget'
    foreign.unlink()
    root.rmdir()
    (stage / 'ascent_map_engine').write_bytes(b'tampered')
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert not root.exists()
    (stage / 'ascent_map_engine').write_bytes(data['ascent_map_engine'])
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_STOCK_STAGED'
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_STOCK_STAGED'
    assert not (root / '.enabled').exists()
    assert all((root / name).stat().st_mode & 0o111 for name in data)
    foreign.touch()
    assert subprocess.run(command, capture_output=True).returncode != 0


@pytest.mark.parametrize(('action', 'marker', 'effect'), [
    ('install', 'MAPSTER_CLASSIC_STOCK_STAGED', 'STAGED'),
    ('activate_stock', 'MAPSTER_CLASSIC_ACTIVATED', 'ACTIVATED'),
    ('attach_boot', 'MAPSTER_CLASSIC_BOOT_ATTACHED', 'BOOT_ATTACHED'),
    ('attach_observer', 'MAPSTER_CLASSIC_OBSERVER_ATTACHED', 'OBSERVER_ATTACHED'),
    ('detach_stock', 'MAPSTER_CLASSIC_STARTUP_RESTORED', 'STARTUP_RESTORED'),
    ('unload_stock', 'MAPSTER_CLASSIC_REMOVED', 'REMOVED'),
    ('reload_stock', 'MAPSTER_CLASSIC_RESTORED', 'RESTORED'),
])
def test_classic_stock_workers_through_reviewed_runner(tmp_path, action, marker, effect):
    runner = pytest.importorskip('ascent_core.reviewed_receiver_program')
    ReceiverProgram, run_receiver_program = runner.ReceiverProgram, runner.run_receiver_program
    from tools.build_classic_status_program import build

    path = tmp_path / 'worker.zip'
    program = ReceiverProgram(**build(path, action))

    def execute(command, timeout):
        assert marker in command and timeout == (35 if action in ('unload_stock', 'reload_stock') else 45)
        return {'rc': 0, 'stdout': marker}

    receipt = run_receiver_program(path.read_bytes(), program, execute)
    expected = {'ok': True, 'effects': effect}
    if action in ('attach_boot', 'attach_observer', 'detach_stock'):
        expected['reboot_required'] = True
    assert receipt == expected


def test_classic_boot_attach_requires_exact_vendor_launcher(tmp_path, monkeypatch):
    from hashlib import sha256

    from host import mapster_classic_boot as boot

    root = tmp_path / 'runtime'
    root.mkdir()
    gui = tmp_path / 'gui_run.sh'
    original = b'#!/bin/sh\n# stock\n'
    patch = b'#!/bin/sh\n# mapster\n'
    data = {'gui_run.native.sh': patch, 'native-start.sh': b'supervisor',
            'manifest.json': b'manifest', 'ui-launch.sh': b'launcher'}
    data['payload.sha256'] = ''.join(
        f'{sha256(content).hexdigest()}  {name}\n' for name, content in data.items()
    ).encode()
    for name, content in data.items():
        (root / name).write_bytes(content)
    monkeypatch.setattr(boot, 'ROOT', str(root))
    monkeypatch.setattr(boot, 'GUI', str(gui))
    monkeypatch.setattr(boot, 'STOCK_GUI', sha256(original).hexdigest())
    monkeypatch.setattr(boot, 'FILES', {name: sha256(content).hexdigest() for name, content in data.items()})
    gui.write_bytes(b'foreign launcher')
    gui.chmod(0o755)
    command = ['sh', '-c', boot.attachment_command()]
    backup = root / 'gui_run.original.sh'
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert gui.read_bytes() == b'foreign launcher'
    assert not backup.exists()
    gui.write_bytes(original)
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_BOOT_ATTACHED'
    assert gui.read_bytes() == patch and gui.stat().st_mode & 0o111
    assert backup.read_bytes() == original
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_BOOT_ATTACHED'
    backup.write_bytes(b'incorrect backup')
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert gui.read_bytes() == patch



@pytest.mark.parametrize('profile', ['classic-industrial', 'classic-stock', 'max'])
def test_lifecycle_descriptor_matches_acplus(profile):
    from json import loads

    host = pytest.importorskip('ascent_core.mapster_widget_program')
    descriptor = Path(__file__).resolve().parents[1] / 'release' / (profile + '-lifecycle.json')
    assert loads(descriptor.read_text()) == host.mapster_receiver_lifecycle(profile)


def test_stock_classic_detach_preserves_foreign_launchers_and_rolls_back(tmp_path, monkeypatch):
    from hashlib import sha256
    import os
    from shutil import which

    from host import mapster_classic_stock_detach as detach

    root = tmp_path / 'runtime'
    vendor = tmp_path / 'vendor'
    root.mkdir()
    vendor.mkdir()
    marker = tmp_path / 'mapster.unloaded'
    marker.touch()
    gui, ground = vendor / 'gui_run.sh', vendor / 'fpv_gnd_run.sh'
    gui_old, gui_new = b'original gui', b'mapster gui'
    ground_old, ground_new = b'original ground', b'mapster ground'
    digest = lambda data: sha256(data).hexdigest()
    for path, data in ((gui, gui_new), (ground, ground_new)):
        path.write_bytes(data)
        path.chmod(0o755)
    for name, data in {
        'gui_run.original.sh': gui_old, 'fpv_gnd_run.original.sh': ground_old,
        'manifest.json': b'manifest', 'payload.sha256': b'',
    }.items():
        (root / name).write_bytes(data)
    monkeypatch.setattr(detach, 'ROOT', str(root))
    monkeypatch.setattr(detach, 'MARKER', str(marker))
    monkeypatch.setattr(detach, 'UNLOADED_MANIFEST', digest(b'manifest'))
    monkeypatch.setattr(detach, 'UNLOADED_CHECKSUMS', digest(b''))
    monkeypatch.setattr(detach.display, 'GUI', str(gui))
    monkeypatch.setattr(detach.display, 'FILES', {'gui_run.native.sh': digest(gui_new)})
    monkeypatch.setattr(detach.display, 'STOCK_GUI', digest(gui_old))
    monkeypatch.setattr(detach.observer, 'LAUNCHER', str(ground))
    monkeypatch.setattr(detach.observer, 'STOCK_LAUNCHER', digest(ground_old))
    monkeypatch.setattr(detach.observer, 'OBSERVER_LAUNCHER', digest(ground_new))
    command = ['sh', '-c', detach.detach_command()]
    ground.write_bytes(b'foreign')
    assert subprocess.run(command, capture_output=True).returncode != 0
    assert gui.read_bytes() == gui_new and ground.read_bytes() == b'foreign'
    ground.write_bytes(ground_new)
    tools = tmp_path / 'bin'
    tools.mkdir()
    shim = tools / 'mv'
    shim.write_text('#!/bin/sh\ncase "$2" in */next-ground) exit 1 ;; esac\n'
                    f'exec "{which("mv")}" "$@"\n')
    shim.chmod(0o755)
    env = {**os.environ, 'PATH': f"{tools}:{os.environ['PATH']}"}
    assert subprocess.run(command, capture_output=True, env=env).returncode != 0
    assert gui.read_bytes() == gui_new and ground.read_bytes() == ground_new
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_STARTUP_RESTORED'
    assert gui.read_bytes() == gui_old and ground.read_bytes() == ground_old
    assert subprocess.check_output(command, text=True).strip() == 'MAPSTER_CLASSIC_STARTUP_RESTORED'


def _interrupt_migration(script, name):
    move = 'mv "$lock/next-$name" "$root/$name";'
    assert script.count(move) == 1
    fault = move + f' if [ "$name" = "{name}" ]; then kill -KILL $$; fi;'
    assert subprocess.run(['sh', '-c', script.replace(move, fault)], timeout=10).returncode == -9


@pytest.mark.parametrize('name', ['native-start.sh', 'manifest.json', 'payload.sha256'])
def test_migration_resumes_after_process_loss(migration_case, name):
    root, old, new, script, _, _ = migration_case
    _interrupt_migration(script, name)
    assert subprocess.check_output(['sh', '-c', script], text=True).strip() == 'MAPSTER_CLASSIC_MIGRATED'
    assert {p.name: p.read_bytes() for p in root.iterdir()} == {**new, 'ascent_picker_rt': b'picker'}


def test_interruption_during_restore_keeps_originals(migration_case):
    root, old, new, script, _, _ = migration_case
    _interrupt_migration(script, 'manifest.json')
    move = 'mv -f "$lock/next-$name" "$root/$name" || return 1'
    assert script.count(move) == 1
    fault = script.replace(move, move + '; kill -KILL $$')
    assert subprocess.run(['sh', '-c', fault], timeout=10).returncode == -9
    txn = root / '.mapster-transition-v1'
    assert {name: (txn / ('original-' + name)).read_bytes() for name in old} == old
    subprocess.check_call(['sh', '-c', script])
    assert {p.name: p.read_bytes() for p in root.iterdir()} == {**new, 'ascent_picker_rt': b'picker'}


@pytest.mark.parametrize('change', ['original', 'current', 'picker', 'lease', 'unknown', 'link'])
def test_interrupted_migration_refuses_uncertain_state(migration_case, change):
    root, _, _, script, _, lease = migration_case
    _interrupt_migration(script, 'manifest.json')
    txn = root / '.mapster-transition-v1'
    if change == 'link':
        (txn / 'next-native-start.sh').symlink_to(root / 'ascent_picker_rt')
    else:
        path = {'original': txn / 'original-manifest.json', 'current': root / 'manifest.json',
                'picker': root / 'ascent_picker_rt', 'lease': lease, 'unknown': txn / '.other'}[change]
        path.write_bytes(b'foreign')
    def snapshot():
        return {p: p.read_bytes() for p in root.parent.rglob('*') if p.is_file()}
    before = snapshot()
    assert subprocess.run(['sh', '-c', script]).returncode != 0
    assert snapshot() == before
    assert (root / '.mapster-classic-unload').is_symlink()


def test_migration_does_not_claim_foreign_lock(migration_case):
    root, old, _, script, _, _ = migration_case
    gate = root / '.mapster-classic-unload'
    gate.mkdir()
    assert subprocess.run(['sh', '-c', script]).returncode != 0
    assert gate.is_dir() and not list(gate.iterdir())
    assert {name: (root / name).read_bytes() for name in old} == old


def test_no_flock_requires_reboot_after_interruption(migration_case):
    root, _, new, script, supervisor_lock, _ = migration_case
    script = script.replace('if command -v flock', 'if false')
    _interrupt_migration(script, 'manifest.json')
    assert subprocess.run(['sh', '-c', script]).returncode == 4
    # A fresh tmpfs after reboot removes only the volatile guard.
    guard = supervisor_lock.with_name(supervisor_lock.name + '.mapster-migration')
    guard.rmdir()
    subprocess.check_call(['sh', '-c', script])
    assert not guard.exists()
    assert {p.name: p.read_bytes() for p in root.iterdir()} == {**new, 'ascent_picker_rt': b'picker'}
