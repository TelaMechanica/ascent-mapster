"""Rebuild a pinned private Mapster bench release around its source-built desktop ZIP."""

import argparse
from hashlib import sha256
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

RELEASE_SHA256 = '563193d0f3695dfb7d2314da8baab60a4973392a97e470f47b5f19e78846df04'
DESKTOP = 'ascent-mapster-bench-700cbd4.zip'


def rebuild(release, desktop, output):
    if sha256(release.read_bytes()).hexdigest() != RELEASE_SHA256:
        raise ValueError('Bench release differs from the reviewed archive')
    rebuilt_desktop = desktop.read_bytes()
    with ZipFile(release) as reference:
        if reference.read(DESKTOP) != rebuilt_desktop:
            raise ValueError('Source-built desktop ZIP differs from the reviewed release component')
        with ZipFile(output, 'x') as rebuilt:
            for name in reference.namelist():
                content = rebuilt_desktop if name == DESKTOP else reference.read(name)
                rebuilt.writestr(ZipInfo(name), content, compress_type=ZIP_DEFLATED)
        with ZipFile(output) as rebuilt:
            if rebuilt.namelist() != reference.namelist() or any(
                rebuilt.read(name) != reference.read(name) for name in reference.namelist()
            ):
                raise ValueError('Rebuilt release contents differ from the reviewed archive')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('release', type=Path)
    parser.add_argument('desktop', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    rebuild(args.release, args.desktop, args.output)
