"""Exercise the real Mapster launcher using a harmless local renderer and optional hook."""

import hashlib
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time

import pytest


RECEIVER = Path(__file__).resolve().parents[1] / 'receiver'


def executable(path, contents):
    path.write_text(contents)
    path.chmod(0o700)


def wait_for(path):
    deadline = time.monotonic() + 5
    while not path.exists():
        if time.monotonic() >= deadline:
            pytest.fail(f'{path.name} did not appear')
        time.sleep(.02)


@pytest.mark.parametrize('case', ['delayed', 'already-running', 'unload-during-wait',
                                   'already-unloaded', 'missing-hook', 'changed-hook', 'engine-exited'])
def test_engine_start_hands_off_to_verified_ownship(tmp_path, case):
    root = tmp_path
    for name in ('bin', 'var', 'state', 'tmp', 'commands'):
        (root / name).mkdir()
    commands = root / 'commands'
    engine = root / 'bin/ascent_map_engine'
    if case == 'engine-exited':
        shutil.copy('/bin/true', engine)
    else:
        source = root / 'idle.c'
        source.write_text('#include <unistd.h>\nint main(void) { sleep(20); return 0; }\n')
        subprocess.run(['cc', str(source), '-o', str(engine)], check=True)
    (root / 'ascent.manifest').write_text(
        hashlib.sha256(engine.read_bytes()).hexdigest() + '  bin/ascent_map_engine\n')
    picker = root / 'bin/ascent_picker_overlay'
    executable(picker, '#!/bin/sh\ntouch "$T/picker-started"\n')
    with (root / 'ascent.manifest').open('a') as f:
        f.write(hashlib.sha256(picker.read_bytes()).hexdigest() + '  bin/ascent_picker_overlay\n')
    hook = root / 'optional-hook'
    if case != 'missing-hook':
        shutil.copyfile(Path(__file__).parent / 'fixtures' / 'S99zmapster-ownship', hook)
        hook.chmod(0o700)
    if case == 'changed-hook':
        hook.write_text('#!/bin/sh\nexit 0\n')
    launcher = root / 'start.sh'
    launcher.write_text((RECEIVER / 'ascent-start.sh').read_text()
                        .replace('/etc/init.d/S99zmapster-ownship', str(hook)))
    executable(commands/'sha256sum',
               '#!/bin/sh\nif [ "$1 $2" = "-c -s" ]; then shift 2; exec /usr/bin/sha256sum --check --status "$@"; fi\n'
               'exec /usr/bin/sha256sum "$@"\n')
    executable(commands/'pidof', '#!/bin/sh\n[ "$1" = ascent_map_engine ] && [ -e "$T/existing" ]\n')
    executable(commands/'readlink', '''#!/bin/sh
touch "$T/checked"
[ -e "$T/ready" ] || exit 1
exec /usr/bin/readlink "$@"
''')
    # The hook and its digest are real. Intercept its final invocation, without
    # starting a receiver supervisor or performing a network operation.
    executable(commands/'sh', '''#!/bin/sh
[ "$1" = "$T/optional-hook" ] && [ "$2" = start ] || exit 1
echo called >> "$T/calls"
''')
    if case == 'already-running':
        (root / 'existing').touch()
    if case == 'already-unloaded':
        (root/'state/mapster.unloaded').touch()
    env = dict(os.environ, T=str(root), ASCENT_ROOT_DIR=str(root),
               ASCENT_WIDGET_STATE=str(root/'state'), ASCENT_TMP=str(root/'tmp'),
               PATH=f'{commands}:/usr/bin:/bin')
    proc = subprocess.Popen(['/bin/sh', str(launcher)], env=env, start_new_session=True,
                            stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    try:
        assert proc.wait(timeout=4) == 0
        wait_for(root/'picker-started')
        if case in ('delayed', 'unload-during-wait'):
            wait_for(root/'checked')
            assert not (root/'calls').exists()
        if case == 'unload-during-wait':
            (root/'state/mapster.unloaded').touch()
        (root/'ready').touch()
        if case in ('delayed', 'already-running'):
            wait_for(root/'calls')
            assert (root/'calls').read_text().splitlines() == ['called']
        else:
            time.sleep(1.3)
            assert not (root/'calls').exists()
    finally:
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            pass
