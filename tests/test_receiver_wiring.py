"""Receiver-wired map operations, exercised against a FAKE runtime bridge.

These cover the paths that used to return RECEIVER_REQUIRED unconditionally and are
now wired to the configured receiver over the vendored ascent_runtime_bridge client
(caddx_vrx_runtime): deploy, stored-map selection, clear, the explicit status read,
clear-CoT, the storage catalog, and the runtime connect/disconnect/probe diagnostic.

No hardware: a loopback TCP server speaks the bridge's one-line JSON protocol and is
configured as the receiver. The two honest-failure shapes are also asserted -- no
receiver configured (RECEIVER_REQUIRED) and a configured-but-unreachable receiver
(BRIDGE_* / NO_CORRELATED_NETWORK_BINDING) -- so nothing fakes success.
"""
import json
import os
import pathlib
import sqlite3
import struct
import sys
import threading
import zlib
from socketserver import StreamRequestHandler, ThreadingTCPServer

import pytest

HOST = pathlib.Path(__file__).resolve().parents[1] / "host"
sys.path.insert(0, str(HOST))

os.environ.setdefault(
    "MAPSTER_DATA_DIR",
    str(pathlib.Path(__file__).resolve().parents[1] / ".test-data"))

import map_service as ms  # noqa: E402
import caddx_map_tiles as tiles  # noqa: E402


# ---- a valid tile + package (reused idea from test_map_composite) ------------

def _png():
    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff))
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", 256, 256, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress((b"\0" + bytes([0, 0, 255, 255]) * 256) * 256))
            + chunk(b"IEND", b""))


def _build_package(path):
    with sqlite3.connect(path) as db:
        for statement in tiles.SCHEMA:
            db.execute(statement)
        db.execute("INSERT INTO ATAK_metadata VALUES (?,?)",
                   ("projection", tiles.PROJECTION_WEB_MERCATOR))
        for x in (0, 1):
            db.execute("INSERT INTO tiles VALUES (?,?,?)",
                       (tiles.tile_key(1, x, 0), "base", _png()))
    return path


# ---- fake runtime bridge -----------------------------------------------------

class _FakeBridge:
    """One-line-JSON bridge. Holds a tiny renderer state the deploy path drives."""

    def __init__(self):
        self.state = {"renderer": "IDLE", "dataset_generation": 0,
                      "dataset_failures": 0, "active_map_name": None,
                      "active_projection": None, "active_map_path": None,
                      "map_file_missing": False, "cot": {"markers": 0},
                      "min_zoom": None, "max_zoom": None}
        self.calls = []
        self.maps = [{"id": "0", "token": "tok0", "path": "/opt/ascent/maps/map_a.sqlite",
                      "projection": "EPSG:3857", "selectable": True, "bytes": 4096,
                      "name": "map_a"}]
        self.stores = [{"path": "/opt/ascent/maps", "kind": "Internal storage",
                        "total_bytes": 10 << 20, "free_bytes": 8 << 20, "is_sd": False}]

    def handle(self, req):
        cmd = req.get("cmd")
        self.calls.append(cmd)
        if cmd == "get_capabilities":
            return {"ok": True, "version": "fake-1.0", "supports_custom_widgets": True,
                    "supports_dynamic_zoom": True, "runtime_reporting": True,
                    "supports_menu_aware_overlay": True}
        if cmd == "get_map_status":
            return {"ok": True, **self.state}
        if cmd == "list_maps":
            return {"ok": True, "catalog_schema": 1, "maps": self.maps, "stores": self.stores}
        if cmd == "install_map":
            self.state.update(renderer="ACTIVE",
                              dataset_generation=self.state["dataset_generation"] + 1,
                              active_map_name=req.get("name"),
                              active_projection=req.get("projection"),
                              active_map_path="/opt/ascent/maps/%s" % req.get("package"),
                              map_file_missing=False)
            return {"ok": True, "installed_path": self.state["active_map_path"]}
        if cmd == "select_map":
            row = next((m for m in self.maps if m["id"] == req.get("id")
                        and m["token"] == req.get("token")), None)
            if not row:
                return {"ok": False, "error": "MAP_SELECTION_INVALID", "message": "no such map"}
            self.state.update(renderer="ACTIVE",
                              dataset_generation=self.state["dataset_generation"] + 1,
                              active_map_name=row["name"], active_projection=row["projection"],
                              active_map_path=row["path"], map_file_missing=False)
            return {"ok": True, "name": row["name"], "projection": row["projection"]}
        if cmd in ("clear_map", "remove_map"):
            self.state.update(renderer="IDLE", active_map_name=None, active_map_path=None,
                              dataset_generation=self.state["dataset_generation"] + 1)
            return {"ok": True, "files_removed": 1 if cmd == "remove_map" else 0}
        if cmd == "clear_cot":
            return {"ok": True, "scope": req.get("scope")}
        return {"ok": False, "error": "UNKNOWN_COMMAND", "message": cmd or "?"}


@pytest.fixture()
def bridge():
    fake = _FakeBridge()

    class Handler(StreamRequestHandler):
        def handle(self):
            line = self.rfile.readline()
            if not line:
                return
            try:
                req = json.loads(line.decode("utf-8"))
            except ValueError:
                req = {}
            reply = fake.handle(req)
            self.wfile.write((json.dumps(reply) + "\n").encode())

    srv = ThreadingTCPServer(("127.0.0.1", 0), Handler)
    srv.daemon_threads = True
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    port = srv.server_address[1]
    ms.configure_receiver("127.0.0.1", vrx_port=port, source_ip="127.0.0.1")
    try:
        yield fake
    finally:
        ms.configure_receiver(None)
        srv.shutdown()


# ---- honest-failure shapes (no receiver / unreachable) -----------------------

def test_unconfigured_is_receiver_required():
    ms.configure_receiver(None)
    with pytest.raises(ms.ReceiverRequired) as e:
        ms.map_deploy({"name": "x"})
    assert e.value.code == "RECEIVER_REQUIRED"
    assert ms.vrx_runtime_document()["connected"] is False
    assert ms.maps_vrx_status()["connected"] is False
    assert ms.map_storage_document()["reachable"] is False


def test_unreachable_receiver_fails_honestly():
    # TEST-NET-1 (RFC 5737), never routable: a clean transport failure, not a fake.
    ms.configure_receiver("192.0.2.123", vrx_port=59999, source_ip="127.0.0.1")
    try:
        with pytest.raises(ms.vrxrt.VrxRuntimeError) as e:
            ms.map_vrx_status_read()
        assert "BRIDGE" in e.value.code or e.value.code == "NO_CORRELATED_NETWORK_BINDING"
    finally:
        ms.configure_receiver(None)


# ---- wired paths, against the fake bridge ------------------------------------

def test_runtime_connect_probe_disconnect(bridge):
    doc = ms.vrx_runtime_connect()
    assert doc["connected"] is True and doc["version"] == "fake-1.0"
    assert ms.vrx_runtime_document()["connected"] is True
    assert ms.vrx_runtime_document()["probe"]["reachable"] is True
    out = ms.vrx_runtime_disconnect()
    assert out["connected"] is False
    assert ms.vrx_runtime_document()["connected"] is False


def test_vrx_status_read_connects_and_reports(bridge):
    out = ms.map_vrx_status_read()
    assert out["ok"] is True
    assert out["vrx"]["connected"] is True
    # Passive read now sees the adopted adapter.
    assert ms.maps_vrx_status()["connected"] is True


def test_clear_cot_sent(bridge):
    out = ms.maps_clear_cot({"scope": "markers"})
    assert out["ok"] is True and out["scope"] == "markers"
    assert "clear_cot" in bridge.calls
    bad = ms.maps_clear_cot({"scope": "nonsense"})
    assert bad["ok"] is False and bad["error"] == "SCOPE_INVALID"


def test_clear_map(bridge):
    out = ms.map_clear({"delete_files": True})
    assert out["ok"] is True and out["mode"] == "remove"
    assert "remove_map" in bridge.calls


def test_storage_catalog_lists_stored_maps(bridge):
    doc = ms.map_storage_document()
    assert doc["reachable"] is True
    assert doc["catalog"]["maps"][0]["id"] == "0"
    assert doc["catalog_expected_target"] == ms._receiver_target()


def test_select_stored_activates(bridge):
    doc = ms.map_storage_document()
    out = ms.map_select_stored({"id": "0", "token": "tok0",
                                "expected_target": doc["catalog_expected_target"]})
    assert out["running"] is True
    ms.MAP_DEPLOY._thread.join(timeout=10)
    state = ms.map_deploy_state()
    assert state["deployed"] is True and state["error"] is None
    assert state["result"]["source"] == "stored"
    assert "select_map" in bridge.calls


def test_select_stored_refuses_changed_target(bridge):
    # A non-empty but WRONG expected_target passes the synchronous guard and is
    # refused on the deploy thread, so the refusal lands in the deploy state.
    out = ms.map_select_stored({"id": "0", "token": "tok0",
                                "expected_target": {"host": "elsewhere"}})
    assert out["running"] is True
    ms.MAP_DEPLOY._thread.join(timeout=10)
    state = ms.map_deploy_state()
    assert state["error"]["code"] == "DEVICE_CHANGED"
    assert state["deployed"] is not True


def test_select_stored_rejects_empty_target(bridge):
    # An empty/absent expected_target is refused synchronously, before any thread.
    with pytest.raises(tiles.MapTileError) as e:
        ms.map_select_stored({"id": "0", "token": "tok0", "expected_target": {}})
    assert e.value.code == "DEVICE_CHANGED"


def test_deploy_end_to_end(bridge, tmp_path):
    _build_package(ms.maps_dir() / "wired_test.sqlite")
    try:
        out = ms.map_deploy({"name": "wired_test"})
        assert out["running"] is True
        ms.MAP_DEPLOY._thread.join(timeout=20)
        state = ms.map_deploy_state()
        assert state["error"] is None, state["error"]
        assert state["deployed"] is True
        assert state["result"]["renderer"] == "ACTIVE"
        assert "install_map" in bridge.calls
    finally:
        ms.MAP_SERVER.stop()
        (ms.maps_dir() / "wired_test.sqlite").unlink(missing_ok=True)
        (ms.maps_dir() / "wired_test.manifest.json").unlink(missing_ok=True)


def test_deploy_missing_package_fails(bridge):
    out = ms.map_deploy({"name": "does_not_exist"})
    assert out["running"] is True
    ms.MAP_DEPLOY._thread.join(timeout=10)
    state = ms.map_deploy_state()
    assert state["error"] is not None
    assert state["deployed"] is not True


# ---- native browse fallback (non-Windows) ------------------------------------

def test_browse_fallback_off_windows():
    import platform
    if platform.system().lower() == "windows":
        pytest.skip("native dialog is exercised interactively on Windows")
    out = ms.maps_import_browse()
    assert out["ok"] is False and out["error"] == "BROWSE_UNAVAILABLE"
    out2 = ms.maps_import_overlay_browse()
    assert out2["error"] == "BROWSE_UNAVAILABLE"


def test_import_industrial_maps_preserves_originals_and_existing_names(tmp_path, monkeypatch):
    legacy = tmp_path / 'maps'
    destination = tmp_path / 'widget-maps'
    legacy.mkdir()
    destination.mkdir()
    monkeypatch.setenv('ASCENT_MAPSTER_LEGACY_ROOT', str(legacy))
    monkeypatch.setattr(ms, 'maps_dir', lambda: destination)
    imported = legacy / 'copy.sqlite'
    _build_package(imported)
    (legacy / 'copy.manifest.json').write_text('{"source":{"name":"Industrial"}}')
    _build_package(legacy / 'keep.sqlite')
    (destination / 'keep.sqlite').write_bytes(b'existing')
    (legacy / 'bad.sqlite').write_bytes(b'not SQLite')
    original = imported.read_bytes()
    assert ms.maps_import_legacy({}) == {
        'ok': True, 'copied': 1, 'skipped': 1, 'failed': 1, 'metadata_failed': 0}
    assert imported.read_bytes() == original
    assert (destination / 'copy.sqlite').read_bytes() == original
    assert (destination / 'copy.manifest.json').read_bytes() == (legacy / 'copy.manifest.json').read_bytes()
    assert (destination / 'keep.sqlite').read_bytes() == b'existing'
    assert not (destination / 'bad.sqlite').exists()
    assert not list(destination.glob('.legacy-map-*'))
    assert ms.maps_import_legacy({})['copied'] == 0
    with pytest.raises(tiles.MapTileError):
        ms.maps_import_legacy({'path': str(destination)})


def test_delete_local_map_keeps_other_packages(tmp_path, monkeypatch):
    monkeypatch.setattr(ms, 'maps_dir', lambda: tmp_path)
    monkeypatch.setattr(ms, 'maps_document', lambda *, host_only: {})
    selected = tmp_path / 'selected.sqlite'
    metadata = tmp_path / 'selected.manifest.json'
    other = tmp_path / 'other.sqlite'
    selected.write_bytes(b'map')
    metadata.write_text('{}')
    other.write_bytes(b'other map')
    for invalid in ([], None, 'selected'):
        with pytest.raises(tiles.MapTileError):
            ms.maps_delete({'confirm': True, 'names': invalid})
        assert selected.exists() and other.exists()
    result = ms.maps_delete({'confirm': True, 'names': ['selected']})
    assert result['ok']
    assert result['removed'] == [selected.name, metadata.name]
    assert not selected.exists() and not metadata.exists()
    assert other.read_bytes() == b'other map'
