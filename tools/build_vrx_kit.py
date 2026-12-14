"""Assemble the reviewed Ascent VRX stock and Industrial Mapster archives."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from . import build_classic_restore_payload as industrial
from . import build_classic_stock_payload as stock
from . import build_classic_status_program as worker


EXPECTED = {
    'classic-load.zip': 'fad8354b29713895658e97c1164f8c90f9f316c2af3d5801bbbd4520d95a5a6e',
    'classic-mapster-stock.zip': '657dffe9809c7f65b92a4a4f053cbf142627a6641c286bb86cefb4352b04399c',
    'classic-observer-boot.zip': '5fbeb90fa72e28172ed143ff7b17c1c5239db846f9b2502cbfe349a9050e3236',
    'classic-restore.zip': '8693d1bcdd573526c8e12d327e9bb8fe129bfb3d3dfb1f108c17260c4e4a2e62',
    'classic-status.zip': 'fbc385afea51c0d60f6492109f7c2b84f75291499463af42a185e5b864a51662',
    'classic-stock-activate.zip': '6baea94a2cd9a04b3f4b7ae878b497685c62c8348b37170c35aa19172a433209',
    'classic-stock-boot.zip': '78e39c444c965f298cd853de66f54b188969ae07c483de42da78f6ab8216d71e',
    'classic-stock-detach.zip': 'cac8a26b26e2e82c5d06268118a6c690fb5de026482e31f4182f796af391648a',
    'classic-stock-install.zip': '4a4a15c0d6bb01cbad47d9b7740d9616bd5540917ae8edd9842b0e8a5f6127e6',
    'classic-stock-lifecycle.zip': '7c37475c6002d394d33334201d7de37d5676a8ef1350adf51424d0aab6173962',
    'classic-unload.zip': '7c216b9dd30af4f6171413c7ea5d9d61e2771843adcf816b40311626dffde338',
}

# Unload and reload share a worker archive and have separate command pins.
WORKERS = (
    ('classic-status.zip', 'status',
     '10c66fe649f3b5732f2cc9c108c8fa3a363aec308f0e2a6f43fce5c32f9336c1', 20),
    ('classic-load.zip', 'load',
     '7f79123e289286af9ce477eceb343814be0710cdb2c4730f3a840495e1412974', 35),
    ('classic-unload.zip', 'unload',
     'c7889635142b07db8705db663c035a165776731f2db1e5372ad97d4c0195af92', 35),
    ('classic-stock-install.zip', 'install',
     '4aa1705d733bd1777c44b268faebf1aef08e7c75cc69fac3a3ca975974b5940d', 45),
    ('classic-stock-activate.zip', 'activate_stock',
     '6fca2d69850f89e5c9b52af2b5c0d0a8dc1d11062f3cb79dc03e261e424bc967', 45),
    ('classic-stock-boot.zip', 'attach_boot',
     '2cad00a0b07ab09bb9e79b0bf66ef90d5b827fbd4f3fd1d4eec2e7cd84c54760', 45),
    ('classic-observer-boot.zip', 'attach_observer',
     '9bcab528dab55f884e7c374d21dd6758ae47c7e6d158447939fdd6e11fda7e4e', 45),
    ('classic-stock-lifecycle.zip', 'unload_stock',
     '41376297c469ccfa88eb97c235d00ea5776c5962d9029e896c9d485467be22fb', 35),
    ('classic-stock-detach.zip', 'detach_stock',
     '4dfe8acaa5cd7ba58b702441c94721b7a9145de30cdfdd1626512f1a6e0236a3', 45),
    ('classic-stock-lifecycle.zip', 'reload_stock',
     'd14a8046f0517c1006c16f83e5e848a130668181d7af7ff4c780ee84811aacdc', 35),
)


def _workers(stage):
    for name, action, digest, timeout in WORKERS:
        dest = stage / name
        if action == 'reload_stock':
            dest = stage.parent / 'reload-check.zip'
        result = worker.build(dest, action)
        if (result['archive_digest'] != EXPECTED[name] or result['function'] != action
                or result['command_timeouts'] != {digest: timeout}):
            raise ValueError(f'Mapster command or archive changed for {action}')
        if action == 'reload_stock':
            if dest.read_bytes() != (stage / name).read_bytes():
                raise ValueError('Mapster lifecycle archive mismatch')


def build(reference, output):
    """Publish only the complete validated inventory into a new directory."""
    output = Path(output)
    if output.exists() or output.is_symlink():
        raise FileExistsError(output)
    with TemporaryDirectory(dir=output.parent) as tmp:
        stage = Path(tmp) / 'archives'
        stage.mkdir(mode=0o700)
        _workers(stage)
        industrial.build(reference, stage / 'classic-restore.zip')
        stock.build(reference, stage / 'classic-mapster-stock.zip')
        hashes = {p.name: sha256(p.read_bytes()).hexdigest() for p in stage.iterdir()}
        if hashes != EXPECTED:
            raise ValueError('Mapster archive inventory or content mismatch')
        stage.rename(output)
    return hashes


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    print(json.dumps(build(args.reference, args.output), sort_keys=True, indent=2))
