"""Standalone-widget boundary: the AC+ authorization gate has been removed.

In the old Mapster+ component these operations went through
``mapster_plus_operations.MapsterPlusOperations``, which called
``ascent_core.packages.authorize_execution`` and refused every call unless the
host supplied a verified Ascent Control+ loaded-extension context. Mapster is now
a standalone widget (see docs/BOUNDARY.md), so that facade and its
``requires_product='ascent-control-plus'`` gate are gone.

These tests pin that decision: the map operations are callable directly against
the vendored host modules with no AC+ context, and the "dependency failure
precedes processing" ordering is now a property of the underlying modules
themselves -- a missing input is reported before any output is written.
"""
import importlib
import pathlib
import sys

import pytest

HOST = pathlib.Path(__file__).resolve().parents[1] / "host"
sys.path.insert(0, str(HOST))

import caddx_cot  # noqa: E402
import caddx_kmz  # noqa: E402
import caddx_map_composite  # noqa: E402


def test_the_acplus_authorization_facade_is_gone():
    """No AC+-only operation facade survives the standalone migration."""
    assert not (HOST / "mapster_plus_operations.py").exists()
    assert not (HOST / "mapster_plus_installation.py").exists()
    with pytest.raises(ModuleNotFoundError):
        importlib.import_module("mapster_plus_operations")


def test_no_requires_product_gate_in_host_sources():
    """The 'requires AC+' string must not reappear in any host module."""
    for module in HOST.glob("*.py"):
        text = module.read_text(encoding="utf-8")
        assert "ascent-control-plus" not in text, module.name
        assert "authorize_execution" not in text, module.name
        assert "requires_product" not in text, module.name


def test_missing_overlay_input_is_refused_before_any_output(tmp_path):
    """A missing KMZ overlay fails (named MapTileError) without creating output."""
    destination = tmp_path / "imported"
    with pytest.raises(caddx_kmz.MapTileError):
        caddx_kmz.ingest_kmz_overlay(tmp_path / "missing.kmz", destination)
    assert not destination.exists()


def test_missing_grg_input_is_refused_before_any_output(tmp_path):
    """read_grg on a missing source raises and writes nothing."""
    with pytest.raises(Exception):
        caddx_map_composite.read_grg(tmp_path / "missing.kmz")
    assert list(tmp_path.iterdir()) == []


def test_invalid_cot_event_raises_the_module_error_not_a_gate_error():
    """Invalid CoT is a parse error from the module, not an authorization error."""
    with pytest.raises(caddx_cot.CotError):
        caddx_cot.parse_cot(b"invalid")
