"""Package the Classic Mapster read-only worker for the AC reviewed runner."""

from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
from zipfile import ZipFile, ZipInfo

from host.mapster_classic_inventory import inventory_command


WORKER = 'host/mapster_classic_inventory.py'


def build(output: Path) -> dict:
    source = Path(__file__).resolve().parents[1] / WORKER
    with ZipFile(output, 'x') as archive:
        member = ZipInfo(WORKER)
        member.create_system = 3
        member.external_attr = 0o100644 << 16
        archive.writestr(member, source.read_bytes())
    return {
        'archive_digest': sha256(output.read_bytes()).hexdigest(),
        'files': (WORKER,),
        'module': 'mapster_classic_inventory',
        'function': 'status',
        'command_timeouts': {sha256(inventory_command().encode()).hexdigest(): 20},
    }


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    print(json.dumps(build(parser.parse_args().output), indent=2))
