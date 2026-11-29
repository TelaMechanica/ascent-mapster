"""Exact classic Ground launch hook for a passive ttyS4 observer.

No process restart or serial access. The caller owns target serialization.
"""
import hashlib
import secrets

LAUNCHER='/usrdata/fpv/fpv_gnd_run.sh'
GROUND='/usrdata/fpv/ar_ldy_gnd'
STOCK_LAUNCHER='4702a8049dfe33956610913d96b6f55386216333a419a991c58ceae3a2c818d7'
STOCK_GROUND='1abc70673b05110c79833d85e9e066193f4c10f962c18e26805f1fe88699ae19'
SPECTATOR_GROUND='c4594e260576b684aeef65ade0fcd86e1a91858645293ad5c3ce8aef3817b044'
ANCHOR='nice -n -2 ./ar_ldy_gnd --board_type $board_type --board_ver $board_ver --rf_board $RF_BOARD &'
REPLACEMENT='''# ascent-native-rc-observer-v1 (passive mirror, stock fallback)
if [ -x /usrdata/ascent/native-widgets-v1/uart-launch.sh ]; then
    nice -n -2 /bin/sh /usrdata/ascent/native-widgets-v1/uart-launch.sh --board_type $board_type --board_ver $board_ver --rf_board $RF_BOARD &
else
    nice -n -2 ./ar_ldy_gnd --board_type $board_type --board_ver $board_ver --rf_board $RF_BOARD &
fi'''


def revised(original):
    if hashlib.sha256(original).hexdigest()!=STOCK_LAUNCHER:
        raise ValueError('VRX Ground launcher does not match the exact observer preimage')
    text=original.decode('ascii')
    if text.count(ANCHOR)!=1:raise ValueError('VRX Ground launch anchor is ambiguous')
    return text.replace(ANCHOR,REPLACEMENT).encode('ascii')


def prepare_boot(session,identity,root,*,check):
    import native_widget_deploy as native
    if not native.matches(identity):raise ValueError('Exact VRX identity required for RC observer')
    manifest,_=native.local_payload()
    profile=manifest.get('rc_observer')
    if not profile:return {'changed':False,'boot_verified':False}
    t=session.transport;backup=root+'/fpv_gnd_run.original.sh';lock=root+'/.uart-boot-lock'
    check();t.run('set -e; mkdir '+lock,timeout=10)
    try:
        check()
        current=t.run('set -e; test ! -L '+LAUNCHER+'; test -x '+LAUNCHER+'; '
            'case "$(sha256sum '+GROUND+' | cut -d \' \' -f1)" in '+STOCK_GROUND+'|'+SPECTATOR_GROUND+') ;; *) exit 8;; esac; '
            'head -c 16385 '+LAUNCHER,binary_output=True,timeout=15)['stdout_bytes']
        if len(current)>16384:raise ValueError('VRX Ground launcher exceeds the observer bound')
        digest=hashlib.sha256(current).hexdigest()
        if digest==profile['launcher_patched_sha256']:
            t.run('set -e; test ! -L '+backup+'; test -x '+backup+'; '
                'test "$(sha256sum '+backup+' | cut -d \' \' -f1)" = '+STOCK_LAUNCHER,timeout=10)
            return {'changed':False,'boot_verified':True}
        content=revised(current)
        if hashlib.sha256(content).hexdigest()!=profile['launcher_patched_sha256']:
            raise ValueError('RC observer launcher postimage differs from this bundle')
        temp=LAUNCHER.rsplit('/',1)[0]+'/.ascent-uart-'+secrets.token_hex(8)
        check();t.run('set -e; test "$(sha256sum '+LAUNCHER+' | cut -d \' \' -f1)" = '+digest+'; '
            'test ! -L '+backup+'; if [ -e '+backup+' ]; then '
            'test "$(sha256sum '+backup+' | cut -d \' \' -f1)" = '+STOCK_LAUNCHER+'; '
            'else cp -p '+LAUNCHER+' '+backup+'; fi; '
            'test "$(sha256sum '+backup+' | cut -d \' \' -f1)" = '+STOCK_LAUNCHER+'; '
            'test ! -e '+temp+'; test ! -L '+temp+'; cp -p '+LAUNCHER+' '+temp,timeout=15)
        check();reply=t.run('set -e; test ! -L '+temp+'; cat > '+temp+'; test -x '+temp+'; /bin/sh -n '+temp+'; sha256sum '+temp,
                           stdin_bytes=content,timeout=15)
        if reply.get('stdout','').strip()!=profile['launcher_patched_sha256']+'  '+temp:
            raise ValueError('RC observer launcher staging did not verify; current launcher retained')
        check();reply=t.run('set -e; test ! -L '+LAUNCHER+'; '
            'test "$(sha256sum '+LAUNCHER+' | cut -d \' \' -f1)" = '+digest+'; '
            'mv '+temp+' '+LAUNCHER+'; sync; echo RC_OBSERVER_BOOT_PREPARED',timeout=15)
        if reply.get('stdout','').strip()!='RC_OBSERVER_BOOT_PREPARED':
            raise ValueError('RC observer startup result is unknown; inspect before retrying')
        return {'changed':True,'boot_verified':True,'activation':'next Ground launch; no current process changed'}
    finally:
        check();t.run('rmdir '+lock,timeout=10)


def restore_boot(session,root,profile,*,check):
    """Restore only this exact owned startup edit; preserve a foreign change."""
    backup=root+'/fpv_gnd_run.original.sh'
    check();t=session.transport
    current=t.run('sha256sum '+LAUNCHER,timeout=10).get('stdout','').split()
    if not current:raise ValueError('VRX launcher state is unknown')
    if current[0]==STOCK_LAUNCHER:return
    if current[0]!=profile['launcher_patched_sha256']:
        raise ValueError('VRX Ground launcher changed; observer rollback refused')
    temp=LAUNCHER.rsplit('/',1)[0]+'/.ascent-uart-restore-'+secrets.token_hex(8)
    check();t.run('set -e; test ! -L '+LAUNCHER+'; test ! -L '+backup+'; '
        'test "$(sha256sum '+backup+' | cut -d \' \' -f1)" = '+STOCK_LAUNCHER+'; '
        'test -x '+backup+'; test ! -e '+temp+'; cp -p '+backup+' '+temp+'; /bin/sh -n '+temp+'; '
        'test "$(sha256sum '+LAUNCHER+' | cut -d \' \' -f1)" = '+current[0]+'; '
        'mv '+temp+' '+LAUNCHER+'; sync',timeout=15)
