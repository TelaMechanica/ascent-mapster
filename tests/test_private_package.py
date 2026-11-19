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


def test_private_activation_and_legacy_restore_keep_map_data(tmp_path):
    from mapster_plus_installation import activate_private_archive, active_private_payload
    from mapster_plus_installation import restore_legacy_mapster

    root = Path(__file__).resolve().parents[1]
    archive = tmp_path / 'release.zip'
    pins = build_package(root, archive)
    data = tmp_path / 'mapster'
    data.mkdir()
    settings = data / 'settings.json'
    settings.write_bytes(b'{"synthetic": true}')
    packages = tmp_path / 'packages'
    with pytest.raises(PackageError):
        activate_private_archive(packages, archive, pins, Context('0.43.65'))
    assert not packages.exists()

    legacy = Installed('mapster', '1.2.5', 'mapster')
    plus = Context('0.43.65', verified_extensions=frozenset({PLUS}),
                   loaded_providers=frozenset({PLUS_PROVIDER}), installed_widgets={'mapster': legacy})
    assert activate_private_archive(packages, archive, pins, plus).action == 'upgrade_variant'
    assert 'runtime/mapster_plus_operations.py' in active_private_payload(packages, pins, plus)
    with pytest.raises(PackageError):
        active_private_payload(packages, pins, Context('0.43.65'))
    restore_legacy_mapster(packages, plus)
    assert active_private_payload(packages, pins, plus) is None
    assert settings.read_bytes() == b'{"synthetic": true}'
