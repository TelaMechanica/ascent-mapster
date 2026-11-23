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
        assert package.read('runtime/mapster_plus_installation.py') == (
            root / 'runtime' / 'mapster_plus_installation.py').read_bytes()
        assert package.read('runtime/mapster_storage.py') == (
            root / 'runtime' / 'mapster_storage.py').read_bytes()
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


def test_archive_review_checks_identity_without_writing_package_state(tmp_path):
    from mapster_plus_installation import review_private_archive

    root = Path(__file__).resolve().parents[1]
    archive = tmp_path / 'mapster-0.1.2.zip'
    pins = build_package(root, archive)
    plus = Context('0.43.65', verified_extensions=frozenset({PLUS}),
                   loaded_providers=frozenset({PLUS_PROVIDER}))
    review = review_private_archive(archive, pins, plus)
    assert (review['id'], review['name'], review['config_namespace']) == (
        'mapster', 'Mapster', 'mapster')
    assert list(tmp_path.iterdir()) == [archive]
    with pytest.raises(PackageError):
        review_private_archive(archive, pins, Context('0.43.65'))
    archive.write_bytes(archive.read_bytes() + b'damaged')
    with pytest.raises(ValueError):
        review_private_archive(archive, pins, plus)
    assert list(tmp_path.iterdir()) == [archive]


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



def test_startup_requires_matching_installed_processors_and_rechecks_activation(tmp_path, monkeypatch):
    from mapster_plus_installation import activate_private_archive, bind_active_mapster
    from mapster_plus_installation import restore_legacy_mapster

    root = Path(__file__).resolve().parents[1]
    archive = tmp_path / 'release.zip'
    pins = build_package(root, archive)
    packages = tmp_path / 'packages'
    legacy = Installed('mapster', '1.2.5', 'mapster')
    plus = Context('0.43.65', verified_extensions=frozenset({PLUS}),
                   loaded_providers=frozenset({PLUS_PROVIDER}), installed_widgets={'mapster': legacy})
    loaded = []

    class Host:
        configure_mapster_plus_operations = staticmethod(loaded.append)

    assert bind_active_mapster(Host(), packages, pins, lambda: plus) is False
    activate_private_archive(packages, archive, pins, plus)
    processor = root / 'runtime/caddx_kmz.py'
    read_bytes = Path.read_bytes

    def read_with_modified_processor(path):
        data = read_bytes(path)
        return data + b'\n# simulated modification\n' if path.resolve() == processor else data

    with monkeypatch.context() as patch:
        patch.setattr(Path, 'read_bytes', read_with_modified_processor)
        with pytest.raises(ValueError, match='host files differ'):
            bind_active_mapster(Host(), packages, pins, lambda: plus)
    assert loaded == []
    assert bind_active_mapster(Host(), packages, pins, lambda: plus)
    source = tmp_path / 'overlay.kml'
    source.write_text('<kml><Document><name>Example</name><Placemark><Point><coordinates>1,2</coordinates></Point></Placemark></Document></kml>')
    output = tmp_path / 'maps'
    assert loaded[0].import_overlay(source, output)['feature_count'] == 1
    restore_legacy_mapster(packages, plus)
    with pytest.raises(PermissionError, match='Restart AC') as error:
        loaded[0].import_overlay(source, output)
    assert error.value.code == 'MAPSTER_PACKAGE_CHANGED'
    (packages / 'active.json').write_bytes(b'invalid json')
    with pytest.raises(PermissionError, match='Restart AC') as error:
        loaded[0].import_overlay(source, output)
    assert error.value.code == 'MAPSTER_PACKAGE_CHANGED'


def test_packaged_startup_uses_private_processors_with_legacy_host_loaded(tmp_path):
    import caddx_kmz as legacy_kmz
    from runtime import caddx_kmz as private_kmz
    from runtime.mapster_plus_installation import activate_private_archive, bind_active_mapster

    source_root = Path(__file__).resolve().parents[1]
    archive = tmp_path / 'release.zip'
    pins = build_package(source_root, archive)
    packages = tmp_path / 'packages'
    plus = Context('0.43.65', verified_extensions=frozenset({PLUS}),
                   loaded_providers=frozenset({PLUS_PROVIDER}))
    activate_private_archive(packages, archive, pins, plus)
    loaded = []

    class Host:
        configure_mapster_plus_operations = staticmethod(loaded.append)

    assert bind_active_mapster(Host(), packages, pins, lambda: plus)
    assert type(loaded[0]).import_overlay.__globals__['caddx_kmz'] is private_kmz
    assert private_kmz is not legacy_kmz


def test_installed_startup_activates_once_and_respects_legacy_rollback(tmp_path):
    from mapster_plus_installation import restore_legacy_mapster, start_installed_mapster

    source_root = Path(__file__).resolve().parents[1]
    archive = tmp_path / 'release.zip'
    pins = build_package(source_root, archive)
    packages = tmp_path / 'packages'
    legacy = Installed('mapster', '1.2.5', 'mapster')
    plus = Context('0.43.65', verified_extensions=frozenset({PLUS}),
                   loaded_providers=frozenset({PLUS_PROVIDER}), installed_widgets={'mapster': legacy})
    loaded = []

    class Host:
        configure_mapster_plus_operations = staticmethod(loaded.append)

    with pytest.raises(PackageError, match='requires Ascent Control'):
        start_installed_mapster(Host(), packages, archive, pins, lambda: Context('0.43.65'))
    assert not packages.exists()

    assert start_installed_mapster(Host(), packages, archive, pins, lambda: plus)
    assert len(loaded) == 1
    restore_legacy_mapster(packages, plus)
    assert not start_installed_mapster(Host(), packages, archive, pins, lambda: plus)
    assert len(loaded) == 1
