"""Activate the stock Classic Mapster runtime without requiring Picker."""

if __package__:
    from . import mapster_classic_activate as base
    from .mapster_classic_stock_install import FILES
else:
    import mapster_classic_activate as base
    from mapster_classic_stock_install import FILES


def activation_command():
    command = base.activation_command()
    substitutions = {
        base.SUPERVISOR: FILES['native-start.sh'],
        base.LOADED_MANIFEST: FILES['manifest.json'],
        base.LOADED_CHECKSUMS: FILES['payload.sha256'],
        '[ "$map:$picker:$overlay:$bridge" = yes:yes:yes:yes ]': '[ "$map:$bridge" = yes:yes ]',
        'for path in "$enabled" "$supervisor_lock" "$lease"; do': 'for path in "$supervisor_lock" "$lease"; do',
        '(set -C; : > "$enabled")': (
            'if [ ! -f "$enabled" ]; then\n'
            '    [ ! -e "$enabled" ] && [ ! -L "$enabled" ] || exit 1\n'
            '    (set -C; : > "$enabled")\n'
            'fi'
        ),
    }
    for before, after in substitutions.items():
        if command.count(before) != 1:
            raise ValueError('Classic stock activation base differs')
        command = command.replace(before, after)
    return command


def activate_stock(session):
    reply = session.transport.run(activation_command(), timeout=45)
    if reply.get('rc') == 0 and (reply.get('stdout') or '').strip() == 'MAPSTER_CLASSIC_ACTIVATED':
        return {'ok': True, 'effects': 'ACTIVATED'}
    return {'ok': False, 'error': 'MAPSTER_CLASSIC_STOCK_ACTIVATION_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
