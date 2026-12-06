"""Exercise Mapster unload and duplicate-start behavior without hardware."""
import os
import hashlib
from pathlib import Path
import subprocess
import time


def wait_for(predicate):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(.05)
    raise AssertionError('condition did not become true')


def test_unload_stops_only_owned_daemon_and_prevents_duplicate(tmp_path):
    receiver = Path(__file__).resolve().parents[1] / 'receiver/ownship-supervisor.sh'
    daemon = tmp_path / 'daemon'
    unloaded = tmp_path / 'unloaded'
    lock = tmp_path / 'lock'
    starts = tmp_path / 'starts'
    daemon.write_text(f'#!/bin/sh\necho start >> "{starts}"\nexec sleep 60\n')
    daemon.chmod(0o755)
    script = receiver.read_text().replace('/usrdata/ascent/ownship/ascent_ownship', str(daemon))
    script = script.replace('/usrdata/ascent/widget_state/mapster.unloaded', str(unloaded))
    script = script.replace('/tmp/ascent_ownship_supervisor.lock', str(lock))
    supervisor = tmp_path / 'supervisor.sh'
    supervisor.write_text(script)
    p = subprocess.Popen(['sh', str(supervisor)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        wait_for(starts.exists)
        assert subprocess.run(['sh', str(supervisor)], timeout=2).returncode == 0
        assert starts.read_text().splitlines() == ['start']
        unloaded.touch()
        assert p.wait(timeout=5) == 0
        assert not lock.exists()
        assert subprocess.run(['sh', str(supervisor)], timeout=2).returncode == 0
        assert starts.read_text().splitlines() == ['start']
    finally:
        if p.poll() is None:
            p.terminate()
            p.wait(timeout=5)


def test_additive_install_preserves_configuration_and_rejects_replacement(tmp_path):
    source = Path(__file__).resolve().parents[1] / 'receiver'
    usr = tmp_path / 'usrdata/ascent'
    own = usr / 'ownship'
    init = tmp_path / 'etc/init.d'
    payload = tmp_path / 'payload'
    usr.mkdir(parents=True)
    own.mkdir()
    init.mkdir(parents=True)
    payload.mkdir()
    (own / 'config').write_text('enabled=1\n')
    blobs = {'ascent_ownship': b'test binary', 'supervisor.sh': b'test supervisor',
             'S99zmapster-ownship': b'test hook'}
    for name, data in blobs.items():
        (payload / name).write_bytes(data)
    script = (source / 'install-ownship-max.sh').read_text()
    old = ['7fe3ef77e51a8801389f10f6be890ef4b2065b2d2cbc149978d73bd391d86f9b',
           '279f488f46f58a85b9d46345452d7369fcfbe197ae4ae53330272be1ae0da504',
           '1949c7390853b5f8c2433be7914e9fb9ebf06e1f8e0a97a87dfc53809605a388']
    for previous, data in zip(old, blobs.values()):
        script = script.replace(previous, hashlib.sha256(data).hexdigest())
    script = script.replace('/usrdata/ascent', str(usr)).replace('/etc/init.d', str(init))
    installer = tmp_path / 'install.sh'
    installer.write_text(script)
    assert subprocess.run(['sh', str(installer), str(payload)], capture_output=True).returncode == 0
    assert (own / 'config').read_text() == 'enabled=1\n'
    assert (init / 'S99zmapster-ownship').read_bytes() == blobs['S99zmapster-ownship']
    assert subprocess.run(['sh', str(installer), str(payload)], capture_output=True).returncode == 0
    (own / 'supervisor.sh').write_text('foreign')
    assert subprocess.run(['sh', str(installer), str(payload)], capture_output=True).returncode != 0
    assert (own / 'supervisor.sh').read_text() == 'foreign'
    assert (own / 'config').read_text() == 'enabled=1\n'


def test_boot_hook_does_not_start_without_active_mapster(tmp_path):
    receiver = Path(__file__).resolve().parents[1] / 'receiver/S99zmapster-ownship'
    fakebin = tmp_path / 'bin'
    fakebin.mkdir()
    pidof = fakebin / 'pidof'
    pidof.write_text('#!/bin/sh\nexit 1\n')
    pidof.chmod(0o755)
    script = receiver.read_text().replace('/usrdata/ascent/ownship', str(tmp_path / 'own'))
    script = script.replace('/usrdata/ascent/widget_state/mapster.unloaded', str(tmp_path / 'unloaded'))
    hook = tmp_path / 'hook'
    hook.write_text(script)
    env = dict(os.environ, PATH=f'{fakebin}:' + os.environ['PATH'])
    assert subprocess.run(['sh', str(hook)], env=env, timeout=2).returncode == 0
