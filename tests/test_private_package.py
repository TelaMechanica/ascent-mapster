import json
from pathlib import Path
from zipfile import ZipFile

import pytest
from ascent_core.packages import Context, Installed, PackageError, PLUS, PLUS_PROVIDER
from ascent_core.packages import plan_install
from tools.build_package import build_package


def test_private_package_reuses_existing_mapster_namespace(tmp_path):
    root = Path(__file__).resolve().parents[1]
    one = tmp_path / 'mapster-plus.zip'
    two = tmp_path / 'repeat.zip'
    assert build_package(root, one) == build_package(root, two)
    assert one.read_bytes() == two.read_bytes()
    with ZipFile(one) as package:
        manifest = json.loads(package.read('package.json'))
        assert set(package.namelist()) == {
            'package.json', *[name for name in
                             json.loads((root / 'STANDALONE_SOURCE.json').read_bytes())['files']
                             if name.startswith('runtime/')]
        }
    with pytest.raises(PackageError) as denied:
        plan_install(manifest, Context('0.43.65'))
    assert denied.value.code == 'APPLICATION_UPGRADE_REQUIRED'
    legacy = Installed('mapster', '1.2.5', 'mapster')
    plus = Context('0.43.65', verified_extensions=frozenset({PLUS}),
                   loaded_providers=frozenset({PLUS_PROVIDER}), installed_widgets={'mapster': legacy})
    plan = plan_install(manifest, plus)
    assert (plan.action, plan.previous_package, plan.config_namespace) == (
        'upgrade_variant', 'mapster', 'mapster')
    assert not plan.requires_config_migration
