from hashlib import sha256

import pytest

from tools import build_vrx_kit as kit


def test_both_profiles_share_one_verified_worker_inventory(tmp_path):
    stage = tmp_path / 'workers'
    stage.mkdir()
    kit._workers(stage)
    assert {p.name: sha256(p.read_bytes()).hexdigest() for p in stage.iterdir()} == {
        name: kit.EXPECTED[name] for name, *_ in kit.WORKERS}


def test_missing_reference_never_exposes_partial_kit(tmp_path):
    output = tmp_path / 'kit'
    with pytest.raises((ValueError, OSError)):
        kit.build(tmp_path, output)
    assert not output.exists()


def test_existing_output_is_preserved(tmp_path):
    with pytest.raises(FileExistsError):
        kit.build(tmp_path, tmp_path)
