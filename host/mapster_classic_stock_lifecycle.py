"""Load and Unload for the Classic Mapster-only supervisor."""

if __package__:
    from . import mapster_classic_load as load
    from . import mapster_classic_unload as unload
    from .mapster_classic_stock_install import FILES
else:
    import mapster_classic_load as load
    import mapster_classic_unload as unload
    from mapster_classic_stock_install import FILES


UNLOADED_MANIFEST = '93d272ca20daf121d7fe533003f322b9c5748cd49f4b19b5523d9c49d2c9c796'
UNLOADED_CHECKSUMS = '5b6f04a353b83bc17c303da0ff4cf04ee3ef7c3e3cc6e6b3c496f323810dab3d'


def _stock_command(command, base):
    for before, after in {
        base.SUPERVISOR: FILES['native-start.sh'],
        base.LOADED_MANIFEST: FILES['manifest.json'],
        base.LOADED_CHECKSUMS: FILES['payload.sha256'],
        base.UNLOADED_MANIFEST: UNLOADED_MANIFEST,
        base.UNLOADED_CHECKSUMS: UNLOADED_CHECKSUMS,
    }.items():
        if before not in command:
            raise ValueError('Classic stock lifecycle base differs')
        command = command.replace(before, after)
    return command


def stock_unload_command():
    return _stock_command(unload.unload_command(), unload)


def stock_reload_command():
    return _stock_command(load.restore_command(), load)


def unload_stock(session):
    return _run(session, stock_unload_command(), 'REMOVED', 'REMOVAL')


def reload_stock(session):
    return _run(session, stock_reload_command(), 'RESTORED', 'RESTORE')


def _run(session, command, effect, operation):
    reply = session.transport.run(command, timeout=35)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == f'MAPSTER_CLASSIC_{effect}':
        return {'ok': True, 'effects': effect}
    return {'ok': False, 'error': f'MAPSTER_CLASSIC_STOCK_{operation}_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
