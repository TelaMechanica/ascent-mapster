"""Derive the exact Classic Ground launcher for passive RC observation."""

from argparse import ArgumentParser
from hashlib import sha256
from pathlib import Path


STOCK_LAUNCHER = '4702a8049dfe33956610913d96b6f55386216333a419a991c58ceae3a2c818d7'
OBSERVER_LAUNCHER = 'f64dc6ba29f4118b2ff42ebe907ec0c71544a9890d9e5234df640442d235b93f'
ROOT = '/usrdata/ascent/native-widgets-v1'
ARGS = '--board_type $board_type --board_ver $board_ver --rf_board $RF_BOARD &'
ANCHOR = f'nice -n -2 ./ar_ldy_gnd {ARGS}'
REPLACEMENT = f'''# ascent-native-rc-observer-v1 (passive mirror, stock fallback)
if [ -x {ROOT}/uart-launch.sh ]; then
    nice -n -2 /bin/sh {ROOT}/uart-launch.sh {ARGS}
else
    {ANCHOR}
fi'''


def build(original: bytes) -> bytes:
    if sha256(original).hexdigest() != STOCK_LAUNCHER:
        raise ValueError('Classic Ground launcher differs from the reviewed original')
    text = original.decode('ascii')
    if text.count(ANCHOR) != 1:
        raise ValueError('Classic Ground launch command is ambiguous')
    updated = text.replace(ANCHOR, REPLACEMENT).encode('ascii')
    if sha256(updated).hexdigest() != OBSERVER_LAUNCHER:
        raise ValueError('Classic Ground launcher differs from the reviewed observer version')
    return updated


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('original', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    data = build(args.original.read_bytes())
    with args.output.open('xb') as output:
        output.write(data)
    print(sha256(data).hexdigest())
