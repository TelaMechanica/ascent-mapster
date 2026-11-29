"""RC-zoom binding and action modules.

host/runtime_readiness.py now provides the one symbol (target_key) the vendored RC
modules need, so map_rc_control imports and the standalone RC-zoom surface
(map_service.RC_ZOOM + rc_zoom_action) is exercised here: it uses the real vendored
MapRcControl with a null runtime adapter, degrades to runtime_unavailable with no
receiver, and fails closed on apply/start rather than faking an aircraft write.
"""
import os
import pathlib
import sys

import pytest

HOST = pathlib.Path(__file__).resolve().parents[1] / "host"
sys.path.insert(0, str(HOST))
os.environ.setdefault(
    "MAPSTER_DATA_DIR",
    str(pathlib.Path(__file__).resolve().parents[1] / ".test-data"))

import caddx_rc_actions  # noqa: E402
import map_rc_control  # noqa: E402  -- imports via the runtime_readiness shim
import map_service as ms  # noqa: E402


def test_rc_actions_imports_and_exposes_zoom_binding():
    assert hasattr(caddx_rc_actions, "ZoomBinding")
    assert hasattr(caddx_rc_actions, "RcActionError")


def test_runtime_readiness_shim_provides_target_key():
    from runtime_readiness import target_key
    assert target_key({"device_id": "x"})[0] == "x"
    assert target_key(None) == (None,) * 8


def test_rc_control_sources_are_present_on_disk():
    assert (HOST / "map_rc_control.py").exists()
    assert (HOST / "map_rc_source.py").exists()
    assert (HOST / "native_rc_observer.py").exists()


def test_rc_zoom_state_degrades_without_receiver():
    doc = ms.rc_zoom_state()
    assert doc["owner"] == "vrx_map_engine"
    assert doc["control_state"] == "runtime_unavailable"


def test_rc_zoom_apply_fails_closed_without_receiver():
    # A fully-formed aircraft binding must not be faked onto a device that is not there.
    binding = {"source": "aircraft_crsf", "channel": 7, "enabled": True,
               "bands": [{"min": 172, "max": 600, "zoom": 12},
                         {"min": 601, "max": 1300, "zoom": 15},
                         {"min": 1301, "max": 1811, "zoom": 18}]}
    with pytest.raises(caddx_rc_actions.RcActionError):
        ms.rc_zoom_action({"action": "apply", "binding": binding,
                           "expected_target": ["x"] * 8})


def test_rc_zoom_unknown_action_rejected():
    with pytest.raises(caddx_rc_actions.RcActionError):
        ms.rc_zoom_action({"action": "fly"})
