"""Package the Classic Mapster lifecycle workers for the AC reviewed runner."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from host.mapster_classic_activate import activation_command
from host.mapster_classic_boot import attachment_command
from host.mapster_classic_inventory import inventory_command
from host.mapster_classic_load import restore_command
from host.mapster_classic_migrate import migrate_command
from host.mapster_classic_observer_boot import attachment_command as observer_command
from host.mapster_classic_stock_activate import activation_command as stock_activation_command
from host.mapster_classic_stock_detach import detach_command
from host.mapster_classic_stock_install import install_command
from host.mapster_classic_stock_lifecycle import stock_reload_command, stock_unload_command
from host.mapster_classic_unload import unload_command


WORKER = 'host/mapster_classic_inventory.py'


def build(output: Path, action: str = 'status') -> dict:
    unload_files = (WORKER, 'host/mapster_classic_unload.py')
    migrate_files = (*unload_files, 'host/mapster_classic_migrate.py')
    activate_files = (*migrate_files, 'host/mapster_classic_activate.py')
    stock_install = 'host/mapster_classic_stock_install.py'
    load_files = (*unload_files, 'host/mapster_classic_load.py')
    stock_lifecycle = (*load_files, stock_install, 'host/mapster_classic_stock_lifecycle.py')
    programs = {
        'status': ((WORKER,), 'mapster_classic_inventory', inventory_command, 20),
        'unload': (unload_files, 'mapster_classic_unload', unload_command, 35),
        'load': (load_files, 'mapster_classic_load', restore_command, 35),
        'migrate': (migrate_files, 'mapster_classic_migrate', migrate_command, 35),
        'activate': (activate_files, 'mapster_classic_activate', activation_command, 45),
        'install': ((WORKER, stock_install), 'mapster_classic_stock_install', install_command, 45),
        'attach_boot': ((WORKER, stock_install, 'host/mapster_classic_boot.py'),
                        'mapster_classic_boot', attachment_command, 45),
        'attach_observer': ((WORKER, stock_install, 'host/mapster_classic_observer_boot.py'),
                            'mapster_classic_observer_boot', observer_command, 45),
        'activate_stock': ((*activate_files, stock_install, 'host/mapster_classic_stock_activate.py'),
                           'mapster_classic_stock_activate', stock_activation_command, 45),
        'unload_stock': (stock_lifecycle, 'mapster_classic_stock_lifecycle', stock_unload_command, 35),
        'reload_stock': (stock_lifecycle, 'mapster_classic_stock_lifecycle', stock_reload_command, 35),
        'detach_stock': ((*stock_lifecycle, 'host/mapster_classic_boot.py', 'host/mapster_classic_observer_boot.py',
                          'host/mapster_classic_stock_detach.py'), 'mapster_classic_stock_detach', detach_command, 45),
    }
    files, module, command, timeout = programs[action]
    root = Path(__file__).resolve().parents[1]
    with ZipFile(output, 'x') as archive:
        for name in files:
            member = ZipInfo(name)
            member.create_system = 3
            member.external_attr = 0o100644 << 16
            # The historical activation archives import only the two supervisor
            # paths. Preserve their exact bytes without shipping the old migration
            # as the callable migration worker.
            source = root / name
            if action in ('activate', 'activate_stock') and name == 'host/mapster_classic_migrate.py':
                source = root / 'tools/compat/activation-migrate.py.txt'
            archive.writestr(member, source.read_bytes())
    return {
        'archive_digest': sha256(output.read_bytes()).hexdigest(),
        'files': files,
        'module': module,
        'function': action,
        'command_timeouts': {sha256(command().encode()).hexdigest(): timeout},
    }


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--action', default='status', choices=(
        'status', 'unload', 'load', 'migrate', 'activate', 'install',
        'activate_stock', 'unload_stock', 'reload_stock', 'attach_boot', 'attach_observer', 'detach_stock',
    ))
    args = parser.parse_args()
    print(json.dumps(build(args.output, args.action), indent=2))
