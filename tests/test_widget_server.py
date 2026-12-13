"""Standalone loopback monitor -- live route tests.

The map / CoT / RC-zoom / VRX-runtime handlers are wired to map_service, so these
exercise the real request/response path: identity, the declared route surface, a
served map source list, an MGRS round trip, a build-state read, an RC-zoom read, a
CoT start/stop round trip, the same-origin / loopback-authority guards, and that
receiver-dependent routes fail closed with an honest RECEIVER_REQUIRED rather than
a fake success.
"""
import json
import os
import pathlib
import sys
import threading
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer

import pytest

HOST = pathlib.Path(__file__).resolve().parents[1] / "host"
sys.path.insert(0, str(HOST))

os.environ.setdefault(
    "MAPSTER_DATA_DIR",
    str(pathlib.Path(__file__).resolve().parents[1] / ".test-data"))

import widget_server  # noqa: E402


# ---- skeleton contract (kept) ------------------------------------------------

def test_identity_is_standalone_mapster():
    assert widget_server.WIDGET_ID == "mapster"
    assert widget_server.WIDGET_VERSION == "1.2.3"


def test_desktop_sdk_and_receiver_have_one_release(tmp_path):
    from zipfile import ZipFile
    import subprocess

    root = HOST.parent
    sdk = tmp_path / "preview.zip"
    subprocess.run([sys.executable, str(root / "tools/build_sdk_preview.py"), str(sdk)], check=True)
    with ZipFile(sdk) as archive:
        version = json.loads(archive.read("widget.json"))["version"]
    lifecycle = json.loads((root / "release/max-lifecycle.json").read_text())
    assert version == lifecycle["version"] == widget_server.WIDGET_VERSION


def test_route_table_declares_the_map_surface():
    posts = widget_server.ROUTE_TABLE["POST"]
    gets = widget_server.ROUTE_TABLE["GET"]
    assert "/api/maps/build" in posts
    assert "/api/maps/import-overlay" in posts
    assert "/api/maps/grg/flatten" in posts
    assert "/api/cot/start" in posts
    assert "/api/rc-zoom" in posts
    assert "/api/vrx-runtime/connect" in posts
    assert "/api/maps" in gets
    assert "/api/cot/interfaces" in gets
    assert "/api/maps/tile" in gets


def test_static_assets_include_vendored_leaflet():
    assert "/vendor/leaflet/leaflet.js" in widget_server.ASSETS
    assert "/mapster.js" in widget_server.ASSETS


def test_route_table_is_derived_from_handler_tables():
    # The declared surface cannot drift from what is actually dispatched.
    assert set(widget_server.ROUTE_TABLE["POST"]) == set(widget_server.POST_HANDLERS)
    assert set(widget_server.ROUTE_TABLE["GET"]) == set(widget_server.GET_HANDLERS) | {"/api/maps/tile"}


# ---- live server -------------------------------------------------------------

@pytest.fixture()
def server():
    srv = ThreadingHTTPServer(("127.0.0.1", 0), widget_server.MapsterHandler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    port = srv.server_address[1]
    try:
        yield f"127.0.0.1:{port}"
    finally:
        srv.shutdown()


def _get(auth, path):
    req = urllib.request.Request(f"http://{auth}{path}", headers={"Host": auth})
    try:
        r = urllib.request.urlopen(req, timeout=5)
        return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def _post(auth, path, body, origin=None):
    req = urllib.request.Request(
        f"http://{auth}{path}", data=json.dumps(body).encode(),
        headers={"Host": auth, "Origin": origin or f"http://{auth}",
                 "Content-Type": "application/json"}, method="POST")
    try:
        r = urllib.request.urlopen(req, timeout=5)
        return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read())
        except Exception:
            return e.code, {}


def test_status_reports_identity(server):
    status, raw = _get(server, "/status")
    assert status == 200
    doc = json.loads(raw)
    assert doc["id"] == "mapster" and doc["version"] == "1.2.3"


def test_index_and_widget_assets_served(server):
    assert _get(server, "/")[0] == 200
    assert _get(server, "/mapster.js")[0] == 200
    assert _get(server, "/vendor/leaflet/leaflet.js")[0] == 200


def test_maps_document_lists_bundled_sources(server):
    status, raw = _get(server, "/api/maps?host_only=1")
    assert status == 200
    doc = json.loads(raw)
    assert doc["ok"] is True
    assert len(doc["sources"]) > 0           # bundled ATAK customMapSource XML
    assert isinstance(doc["packages"], list)


def test_resolve_point_round_trip(server):
    status, doc = _post(server, "/api/maps/resolve-point", {"text": "39.0, -105.0"})
    assert status == 200 and doc["ok"] is True
    assert round(doc["lat"]) == 39 and round(doc["lon"]) == -105
    assert doc["mgrs"]


def test_build_state_read(server):
    status, raw = _get(server, "/api/maps/build/state")
    assert status == 200
    assert json.loads(raw)["ok"] is True


def test_rc_zoom_degrades_without_receiver(server):
    status, raw = _get(server, "/api/rc-zoom")
    assert status == 200
    doc = json.loads(raw)
    # No runtime adapter: the vendored control reports runtime_unavailable, never a
    # fabricated connected state.
    assert doc["control_state"] == "runtime_unavailable"


def test_cot_start_and_stop(server):
    # Loopback is a valid local interface for a multicast join, so start succeeds.
    status, doc = _post(server, "/api/cot/start",
                        {"interface": "127.0.0.1", "port": 0 or 16969})
    assert status == 200 and doc["running"] is True
    status, doc = _post(server, "/api/cot/stop", {})
    assert status == 200 and doc["running"] is False


def test_deploy_is_receiver_required(server):
    status, doc = _post(server, "/api/maps/deploy", {"name": "anything"})
    assert status == 409
    assert doc["error"] == "RECEIVER_REQUIRED"


def test_vrx_runtime_connect_is_receiver_required(server):
    status, doc = _post(server, "/api/vrx-runtime/connect", {})
    assert status == 409
    assert doc["error"] == "RECEIVER_REQUIRED"


def test_post_requires_same_origin(server):
    status, _ = _post(server, "/api/maps/resolve-point", {"text": "x"}, origin="http://evil")
    assert status == 403


def test_unknown_route_is_404(server):
    assert _get(server, "/api/does-not-exist")[0] == 404


@pytest.mark.parametrize("layout", ["root", "bin", "missing"])
def test_show_overlay_uses_installed_starter_before_writing_flag(tmp_path, monkeypatch, layout):
    import subprocess
    from types import SimpleNamespace

    service = widget_server.ms
    monkeypatch.setattr(service, "ASCENT_ROOT", str(tmp_path))
    monkeypatch.setattr(service, "maps_vrx_status", lambda: {})
    if layout != "missing":
        folder = tmp_path if layout == "root" else tmp_path / "bin"
        folder.mkdir(exist_ok=True)
        starter = folder / service.START_SCRIPT
        starter.write_text(f'#!/bin/sh\nprintf started > "{tmp_path}/started"\n')
        starter.chmod(0o755)

    def run(command, timeout):
        result = subprocess.run(["sh", "-c", "sleep() { :; }; pidof() { return 1; }; " + command],
                                capture_output=True, text=True, timeout=5)
        return {"rc": result.returncode, "stdout": result.stdout}

    monkeypatch.setattr(service, "_ssh_session", lambda: (SimpleNamespace(transport=SimpleNamespace(run=run)), None))
    result = service.map_show_overlay()
    if layout == "missing":
        assert result["error"] == "MAPSTER_STARTER_MISSING"
        assert not (tmp_path / "var").exists()
    else:
        assert (tmp_path / "started").read_text() == "started"
        assert (tmp_path / "var" / "show_map").is_file()
        assert not result["ok"]  # No real display process in the fixture.
