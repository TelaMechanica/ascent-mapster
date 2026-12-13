"""Exercise promotion and rollback using disposable receiver files."""
from hashlib import sha256
from pathlib import Path
import os
import subprocess


def test_known_pair_upgrade_recovery_and_rollback(tmp_path):
    root=tmp_path/'opt/ascent'
    (root/'bin').mkdir(parents=True)
    boot_file=tmp_path/'proc/sys/kernel/random/boot_id'
    boot_file.parent.mkdir(parents=True)
    boot_file.write_text('test-boot')
    init=tmp_path/'etc/init.d'
    init.mkdir(parents=True)
    (init/'S99zascent').write_bytes(b'init')
    source=Path(__file__).resolve().parents[1]/'receiver/upgrade-max.sh'
    script=source.read_text()
    for prefix in ('/opt/ascent','/proc/','/etc/init.d/'):
        script=script.replace(prefix,str(tmp_path)+prefix)
    old_engine=b'old engine'; new_engine=b'new engine'
    old_launcher=b'old launcher'; new_launcher=b'new launcher'
    def digest(b):return sha256(b).hexdigest()
    for key,data in [('old_engine',old_engine),('new_engine',new_engine),
                     ('old_start',old_launcher),('new_start',new_launcher)]:
        import re
        script=re.sub('^'+key+'=[a-f0-9]{64}$',key+'='+digest(data),script,flags=re.M)
    script=script.replace('8ce5712663ea3f239bbe6345eaef967f237e6a66434f34affcfaf7e7ad4f2a49',digest(b'init'))
    (tmp_path/'upgrade.sh').write_text(script)
    engine=root/'bin/ascent_map_engine';engine.write_bytes(old_engine)
    launcher=root/'ascent-start.sh';launcher.write_bytes(old_launcher)
    (tmp_path/'ascent_map_engine').write_bytes(new_engine)
    (tmp_path/'ascent-start.sh').write_bytes(new_launcher)
    manifest=root/'ascent.manifest'
    original=f'{digest(old_engine)}  bin/ascent_map_engine\n{digest(old_launcher)}  ascent-start.sh\n'
    manifest.write_text(original)
    bin_dir=tmp_path/'commands';bin_dir.mkdir()
    for name,stub in {
        'pidof':'echo 12',
        'sha256sum':'case "$1" in */proc/12/exe) echo "3168957c0e259f4fe6ccc68c0752bef431c4a5e79e123252966bf0014ba71db0 exe";; -c) /usr/bin/sha256sum --status -c "$3";; *) exec /usr/bin/sha256sum "$@";; esac',
        'sync':':',
    }.items():
        exe=bin_dir/name;exe.write_text('#!/bin/sh\n'+stub+'\n');exe.chmod(0o755)
    env={**os.environ,'PATH':str(bin_dir)+':'+os.environ['PATH']}
    def call(mode,ok=True):
        result=subprocess.run(['sh',tmp_path/'upgrade.sh',mode,tmp_path,'test-boot'],env=env,capture_output=True)
        assert (result.returncode==0)==ok,result.stderr
    lock=root/'.mapster-unload-lock';lock.mkdir();call('apply',False)
    assert list(lock.iterdir())==[]
    lock.rmdir();call('apply');call('apply')
    assert engine.read_bytes()==new_engine and launcher.read_bytes()==new_launcher
    call('rollback')
    assert manifest.read_text()==original and engine.read_bytes()==old_engine
    engine.write_bytes(new_engine);call('apply');call('rollback')
    launcher.write_bytes(b'unknown');call('apply',False)
    assert launcher.read_bytes()==b'unknown'
