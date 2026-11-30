"""Derive a Mapster-only Classic supervisor from the pinned migration supervisor."""

from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path


BASE_DIGEST = 'b81b9ae3432516a930c87d6aea66508d922861cc1c2530f2b7c454034e49d268'


def build() -> bytes:
    source = Path(__file__).resolve().parents[1] / 'receiver' / 'classic-supervisor.sh'
    base = source.read_bytes()
    if sha256(base).hexdigest() != BASE_DIGEST:
        raise ValueError('Classic supervisor source differs from the reviewed base')
    roster = b'for role in rt picker map bridge; do'
    if base.count(roster) != 1:
        raise ValueError('Classic supervisor roster is ambiguous')
    return base.replace(roster, b'for role in map bridge; do')


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    supervisor = build()
    with args.output.open('xb') as output:
        output.write(supervisor)
    args.output.chmod(0o755)
    print(sha256(supervisor).hexdigest())
