"""Package the Classic Mapster lifecycle workers for the AC reviewed runner."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from host.mapster_classic_activate import activation_command
from host.mapster_classic_inventory import inventory_command
from host.mapster_classic_load import restore_command
from host.mapster_classic_migrate import migrate_command
from host.mapster_classic_unload import unload_command


WORKER = 'host/mapster_classic_inventory.py'


def build(output: Path, action: str = 'status') -> dict:
    unload_files = (WORKER, 'host/mapster_classic_unload.py')
    migrate_files = (*unload_files, 'host/mapster_classic_migrate.py')
    programs = {
        'status': ((WORKER,), 'mapster_classic_inventory', inventory_command, 20),
        'unload': (unload_files, 'mapster_classic_unload', unload_command, 35),
        'load': ((*unload_files, 'host/mapster_classic_load.py'), 'mapster_classic_load', restore_command, 35),
        'migrate': (migrate_files, 'mapster_classic_migrate', migrate_command, 35),
        'activate': ((*migrate_files, 'host/mapster_classic_activate.py'),
                     'mapster_classic_activate', activation_command, 45),
    }
    files, module, command, timeout = programs[action]
    root = Path(__file__).resolve().parents[1]
    with ZipFile(output, 'x') as archive:
        for name in files:
            member = ZipInfo(name)
            member.create_system = 3
            member.external_attr = 0o100644 << 16
            archive.writestr(member, (root / name).read_bytes())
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
    parser.add_argument('--action', choices=('status', 'unload', 'load', 'migrate', 'activate'), default='status')
    args = parser.parse_args()
    print(json.dumps(build(args.output, args.action), indent=2))
