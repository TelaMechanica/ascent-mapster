"""Build Mapster's declarative ASCENT Widget SDK 0.1 catalog package."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from zipfile import ZipFile, ZipInfo


def _sdk_command(cli, action, *args):
    return json.loads(subprocess.check_output(
        [sys.executable, str(cli), action, *map(str, args)], text=True,
    ))


def build(output, *, sdk_cli=None):
    if sdk_cli is not None:
        contract = _sdk_command(sdk_cli, 'contract')
        if (contract.get('manifest_schema') != 'ascent.widget.v0'
                or contract.get('manifest_sdk') != '0.1'
                or 'text' not in contract.get('view_types', ())
                or contract.get('executable') is not False):
            raise ValueError('AC Widget SDK contract differs from the Mapster preview')
        with TemporaryDirectory() as directory:
            candidate = Path(directory) / 'mapster-sdk-preview.zip'
            build(candidate)
            result = _sdk_command(sdk_cli, 'validate', candidate)
            if result.get('id') != 'mapster':
                raise ValueError('AC Widget SDK did not validate the Mapster preview')
            with Path(output).open('xb') as stream:
                stream.write(candidate.read_bytes())
        return
    view = json.dumps({
        'type': 'text',
        'text': 'ASCENT Mapster is a standalone widget. Open the standalone Mapster '
                'monitor to view maps, overlays and the CoT feed.',
    }, sort_keys=True).encode() + b'\n'
    manifest = {
        'schema': 'ascent.widget.v0',
        'id': 'mapster',
        'version': '0.1.1',
        'sdk': '0.1',
        'display_name': 'ASCENT Mapster',
        'capabilities': [],
        'files': {'view.json': hashlib.sha256(view).hexdigest()},
        'view': 'view.json',
    }
    with ZipFile(output, 'x') as archive:
        for name, payload in (
            ('widget.json', json.dumps(manifest, sort_keys=True).encode() + b'\n'),
            ('view.json', view),
        ):
            entry = ZipInfo(name, (2026, 1, 1, 0, 0, 0))
            entry.external_attr = 0o100644 << 16
            archive.writestr(entry, payload)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--sdk-cli', type=Path, help='Check the AC Widget SDK contract and validate the output')
    args = parser.parse_args()
    build(args.output, sdk_cli=args.sdk_cli)
