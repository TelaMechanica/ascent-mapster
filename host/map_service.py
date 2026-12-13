"""Standalone Mapster host logic.

This is the route-wiring half of the standalone Mapster widget: the handler
bodies and module singletons that widget_server.py dispatches to, lifted from
the AC/AC+ backend (runtime/dev_harness.py) and made self-contained so they run
from the already-vendored host modules (caddx_map_tiles, caddx_map_composite,
caddx_kmz, caddx_cot, caddx_map_feed, caddx_mgrs, mapster_storage,
stored_map_names, caddx_rc_actions, map_rc_control) with no AC+ host present.

What is HOST-LOCAL runs for real here -- building a tile package, estimating an
area, the preview-tile proxy, the package library, import/GRG, the CoT multicast
listener, the package HTTP server, the manual deploy plan, MGRS resolution.

What needs a CONNECTED RECEIVER (one-button deploy, VRX map status, stored-map
select, clear/overlay, the VRX runtime adapter, aircraft-RC apply) does not get
faked: those raise ReceiverRequired, which widget_server turns into an honest
409 the UI shows as "a connected receiver is required". The VRX runtime / Widget
Layout / display-profile plumbing is the AC+ host hand-off and is deliberately
not vendored.

Provenance: handler bodies marked "lifted verbatim" are copied from
runtime/dev_harness.py (2026-10-05 consolidated tree); the glue around them is
adapted for the standalone process.
"""
from __future__ import annotations

import collections
import ipaddress
import json
import os
import pathlib
import platform
import re
import shlex
import shutil
import socket
import stat
import subprocess
import threading
import time
import http.server
import urllib.request
from datetime import datetime, timezone
from pathlib import Path
from tempfile import NamedTemporaryFile
from urllib.parse import urlparse

import caddx_map_tiles as maptiles
import caddx_map_composite
import caddx_kmz
import caddx_cot as cot
import caddx_map_feed as mapfeed
import caddx_mgrs
import mapster_lifecycle
import mapster_storage
import stored_map_names
import caddx_rc_actions as rcact
import caddx_vrx_runtime as vrxrt
from map_rc_control import MapRcControl

# --------------------------------------------------------------------------------------
# Config + small primitives (the AC+ host provides these; here they are local).
# --------------------------------------------------------------------------------------

MAPS_OPERATION_ID = "map_tile_package_build"
# Soft PC-side download limit (NOT device/SD-card free space), user-adjustable per build.
# Sized generously for large SD-card map builds (operator builds multi-GB regions, e.g. a
# 5 GB area) so the default does not block them; a tighter per-build value can still be set.
MAPS_DEFAULT_BUDGET_MB = 16384

# The device-side Ground address. Only used for the optional CoT->goggles forward
# and the (receiver-required) feed; standalone has no correlated transport, so a
# forward simply never arrives and is counted, never faked.
HOST_CFG = {"ground": os.environ.get("MAPSTER_GROUND_IP", "192.168.3.102")}


def _data_root() -> Path:
    env = os.environ.get("MAPSTER_DATA_DIR")
    root = Path(env) if env else (Path.home() / ".ascent-mapster")
    root.mkdir(parents=True, exist_ok=True)
    return root


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def sanitize_error(value: object) -> str:
    """Strip local/UNC paths out of an error string before it reaches a page."""
    x = str(value if value is not None else "")
    x = re.sub(r"[A-Za-z]:\\[^:\r\n]+", "<local-path>", x)
    x = re.sub(r"\\\\[^:\r\n]+", "<network-path>", x)
    home = str(Path.home())
    if home:
        x = x.replace(home, "<home>")
    return x[:400]


class ReceiverRequired(Exception):
    """A capability that needs a connected receiver, which standalone lacks."""

    code = "RECEIVER_REQUIRED"

    def __init__(self, message: str, *, code: str = "RECEIVER_REQUIRED"):
        super().__init__(message)
        self.code = code
        self.message = message
        self.evidence = {}


def _receiver_required(what: str) -> ReceiverRequired:
    return ReceiverRequired(
        f"{what} requires a configured Ascent receiver. Start the Mapster widget "
        "with --receiver <ip> (and the managed Service Mode SSH key for the "
        "software/storage reads). With no receiver configured the widget runs the "
        "map builder on this PC and prints the manual deploy steps.")


# --------------------------------------------------------------------------------------
# CONFIGURED RECEIVER  (the standalone equivalent of AC+'s selected device)
#
# AC+ picks the receiver through Service Mode and binds the socket to the interface
# correlated to that physical unit by USB ContainerId. The standalone widget has no
# ContainerId correlation layer, so the operator configures ONE receiver explicitly
# (--receiver). Its map operations then run against that unit over the vendored
# ascent_runtime_bridge client (caddx_vrx_runtime, TCP 50140) for dataset ops and,
# when a Service Mode SSH key is given, over SSH for the receiver-software reads the
# bridge does not carry (storage df/mount, the overlay show-flag). With nothing
# configured every one of these fails closed with the honest RECEIVER_REQUIRED the
# UI already shows -- never a faked success.
#
# Because there is no ContainerId correlation here, the local source address is the
# one the OS would route to the configured receiver (resolved once, below). This is
# the documented standalone trade-off vs AC+: the operator has named the single
# receiver, so routing-based source selection is acceptable; AC+ keeps the stricter
# per-unit correlation.
# --------------------------------------------------------------------------------------


class SSHTransport:
    """Run a shell command on the receiver over SSH; return its stdout.

    Mirrors the standalone Netrunner widget's transport: the managed Service Mode
    Ed25519 key, BatchMode, and a non-zero ssh exit (255) reported as an OSError so
    the handlers can fail honestly rather than mis-reading an unreachable receiver.
    """

    def __init__(self, host, *, user="root", port=22, key=None, ssh="ssh",
                 connect_timeout=8):
        self.host = host
        self.user = user
        self.port = int(port)
        self.key = key
        self.ssh = ssh
        self.connect_timeout = connect_timeout

    def run(self, command, timeout=30):
        argv = [self.ssh, "-T",
                "-o", "BatchMode=yes",
                "-o", "StrictHostKeyChecking=accept-new",
                "-o", "ConnectTimeout=%d" % self.connect_timeout,
                "-p", str(self.port)]
        if self.key:
            argv += ["-i", self.key, "-o", "IdentitiesOnly=yes"]
        argv += ["%s@%s" % (self.user, self.host), command]
        try:
            proc = subprocess.run(argv, input=b"", stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, timeout=timeout)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise OSError("Receiver transport failed: %s" % type(exc).__name__) from exc
        if proc.returncode == 255:
            raise OSError("Receiver is not reachable over SSH")
        return {"stdout": proc.stdout.decode("utf-8", "replace"),
                "stderr": proc.stderr.decode("utf-8", "replace"),
                "rc": proc.returncode}


class _SshSession:
    """Thin owner of one SSH transport, matching the handlers' expectation."""

    def __init__(self, transport):
        self.transport = transport


class ReceiverConfig:
    """One configured receiver: bridge endpoint, correlated local address, and
    (optionally) an SSH transport for the receiver-software reads."""

    def __init__(self, host, *, vrx_port=vrxrt.DEFAULT_PORT, source_ip=None,
                 ssh_user="root", ssh_port=22, ssh_key=None, ssh="ssh"):
        self.host = host
        self.vrx_port = int(vrx_port)
        self.source_ip = source_ip or _resolve_source_ip(host, self.vrx_port)
        self.ssh_key = ssh_key
        self._ssh = SSHTransport(host, user=ssh_user, port=ssh_port, key=ssh_key, ssh=ssh)

    def ssh_session(self):
        # SSH is only used for the receiver-software reads (storage, overlay flag).
        # Those need the managed key; without it, report honestly rather than
        # prompting for a password that BatchMode will never supply.
        if not self.ssh_key:
            return None, ("No Service Mode SSH key is configured, so the receiver "
                          "software state cannot be read. Map dataset operations "
                          "still run over the widget runtime bridge.")
        return _SshSession(self._ssh), None


# The single configured receiver, and the adopted bridge adapter for it. Both are
# None until configure_receiver() runs (the widget server does this at startup from
# its --receiver arguments). The test server constructs the handler without calling
# it, so the honest RECEIVER_REQUIRED path is the default.
RECEIVER: "ReceiverConfig | None" = None
_ACTIVE_ADAPTER = None
_ADAPTER_LOCK = threading.RLock()


def _resolve_source_ip(host: str, port: int) -> str | None:
    """The local address the OS would use to reach the configured receiver.

    Standalone has no USB ContainerId correlation, so this is routing-based: a
    connectionless UDP socket reveals the chosen local interface without sending a
    packet. Returns None if it cannot be determined, in which case the bridge
    adapter refuses honestly with NO_CORRELATED_NETWORK_BINDING.
    """
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.connect((host, int(port)))
            return s.getsockname()[0]
        finally:
            s.close()
    except OSError:
        return None


def configure_receiver(host, *, vrx_port=vrxrt.DEFAULT_PORT, source_ip=None,
                       ssh_user="root", ssh_port=22, ssh_key=None, ssh="ssh") -> None:
    """Bind the widget to one receiver. host=None/'' leaves it unconfigured."""
    global RECEIVER, _ACTIVE_ADAPTER
    with _ADAPTER_LOCK:
        _ACTIVE_ADAPTER = None
        RECEIVER = (ReceiverConfig(host, vrx_port=vrx_port, source_ip=source_ip,
                                   ssh_user=ssh_user, ssh_port=ssh_port,
                                   ssh_key=ssh_key, ssh=ssh)
                    if host else None)


def _require_receiver() -> ReceiverConfig:
    if RECEIVER is None:
        raise _receiver_required("This operation")
    return RECEIVER


def _ssh_session():
    """(_SshSession, None) when SSH is usable, else (None, why)."""
    if RECEIVER is None:
        return None, _receiver_required("Reading the receiver software state").message
    return RECEIVER.ssh_session()


def ensure_vrx_runtime():
    """Return a usable bridge adapter for the configured receiver, adopting one if
    needed. Proves the bridge answers (get_capabilities) before adopting it, so a
    cached adapter always describes a reachable unit. Raises ReceiverRequired when
    nothing is configured and VrxRuntimeError when the bridge will not answer."""
    cfg = _require_receiver()
    global _ACTIVE_ADAPTER
    with _ADAPTER_LOCK:
        live = _ACTIVE_ADAPTER
        if (isinstance(live, vrxrt.VrxRuntimeAdapter)
                and (live.host, live.port, live.source_ip)
                == (cfg.host, cfg.vrx_port, cfg.source_ip)):
            return live
        if not cfg.source_ip:
            raise vrxrt.VrxRuntimeError(
                "NO_CORRELATED_NETWORK_BINDING",
                "No local interface facing the configured receiver could be "
                "resolved, so a socket to it might reach a different unit. Check "
                "the receiver address and that this PC is on its network.",
                {"host": cfg.host})
        adapter = vrxrt.VrxRuntimeAdapter(cfg.host, cfg.vrx_port,
                                          source_ip=cfg.source_ip, readiness_guard=None)
        adapter.call("get_capabilities")       # prove it answers before adopting
        _ACTIVE_ADAPTER = adapter
        return adapter


def _try_attach_runtime():
    """Best-effort adopt, for the passive reads. Never raises."""
    try:
        ensure_vrx_runtime()
    except (vrxrt.VrxRuntimeError, ReceiverRequired, OSError):
        pass


def maps_dir() -> Path:
    d = _data_root() / "maps"
    d.mkdir(parents=True, exist_ok=True)
    return d


def _source_dirs() -> list[Path]:
    """Bundled ATAK customMapSource XML first, then the operator's own."""
    return [Path(__file__).resolve().parent / "map_sources", maps_dir() / "sources"]


_MAP_SOURCES: dict[str, object] = {}


def maps_sources(refresh: bool = False) -> dict:
    global _MAP_SOURCES
    if refresh or not _MAP_SOURCES:
        found = {}
        for d in _source_dirs():
            if d.exists():
                found.update(maptiles.load_sources(d))
        _MAP_SOURCES = found
    return {k: v.describe() for k, v in sorted(_MAP_SOURCES.items())}


def network_adapters() -> dict:
    """Standalone has no RNDIS/ContainerId correlation layer. When a receiver is
    configured, the one interface facing it (resolved by routing) is surfaced so the
    deploy plan and one-button deploy serve the package from the right address; with
    nothing configured the plan still prints and names <PC-IP>."""
    if RECEIVER is not None and RECEIVER.source_ip:
        return {"ok": True,
                "adapters": [{"name": "configured-receiver-link", "ready": True,
                              "addresses": [{"ip": RECEIVER.source_ip}]}],
                "note": ("The serving interface is the one routing to the configured "
                         "receiver. Standalone has no USB ContainerId correlation; AC+ "
                         "keeps the stricter per-unit binding.")}
    return {"ok": True, "adapters": [],
            "note": "Interface correlation is performed by the Ascent Control host."}


# --------------------------------------------------------------------------------------
# PACKAGE PATH SCOPING  (lifted verbatim)
# --------------------------------------------------------------------------------------

def map_package_path(name: str) -> pathlib.Path:
    raw = pathlib.Path(str(name or "")).name
    if not raw.endswith(".sqlite"):
        raw += ".sqlite"
    path = (maps_dir() / raw).resolve()
    if path.parent != maps_dir().resolve() or path.suffix != ".sqlite":
        raise maptiles.MapTileError(
            "PACKAGE_OUT_OF_SCOPE",
            "only .sqlite packages in the map directory can be deployed")
    return path


# --------------------------------------------------------------------------------------
# MAP PACKAGE SERVER  (lifted verbatim)
# --------------------------------------------------------------------------------------

MAP_SERVER_DEFAULT_PORT = 8000
MAP_SERVER_FALLBACK_PORTS = (8011, 8012, 8013, 8021, 8022)
MAP_SERVER_PROBE = "__ascent_map_server_probe"


class MapServerError(maptiles.MapTileError):
    """The package server could not be brought up, or is not the one answering."""


class MapPackageServer:
    """Serves the map directory over HTTP so the VRX can wget one package."""

    def __init__(self):
        self._lock = threading.RLock()
        self._httpd = None
        self._thread = None
        self._port = None
        self._started_at = None
        self._served = []
        self._last_error = None
        self._bind = None

    @property
    def running(self) -> bool:
        t = self._thread
        return bool(t and t.is_alive())

    def start(self, port: int = MAP_SERVER_DEFAULT_PORT,
              bind: str | None = None) -> dict:
        with self._lock:
            if self.running:
                return self.state()
            bind_addr = (bind or "").strip()
            if not bind_addr:
                raise MapServerError(
                    "MAP_SERVER_NO_BIND",
                    "no local address was given to serve on. Name the interface "
                    "facing the unit (bind=<local IP>).", {})
            root = maps_dir().resolve()
            served = self._served

            class Handler(http.server.BaseHTTPRequestHandler):
                def log_message(self, *_a):
                    pass

                def do_GET(self):
                    name = pathlib.PurePosixPath(urlparse(self.path).path).name
                    if name == MAP_SERVER_PROBE:
                        body = MAP_SERVER_PROBE.encode()
                        self.send_response(200)
                        self.send_header("Content-Type", "text/plain")
                        self.send_header("Content-Length", str(len(body)))
                        self.end_headers()
                        self.wfile.write(body)
                        return
                    target = (root / name).resolve()
                    if target.parent != root or target.suffix != ".sqlite" \
                            or not target.is_file():
                        self.send_error(404)
                        return
                    size = target.stat().st_size
                    self.send_response(200)
                    self.send_header("Content-Type", "application/vnd.sqlite3")
                    self.send_header("Content-Length", str(size))
                    self.end_headers()
                    with target.open("rb") as fh:
                        shutil.copyfileobj(fh, self.wfile)
                    served.append({"name": name, "bytes": size, "at": utc_now(),
                                   "from": self.client_address[0]})
                    del served[:-20]

            class _Exclusive(http.server.ThreadingHTTPServer):
                allow_reuse_address = False

            candidates = [int(port)] + [p for p in MAP_SERVER_FALLBACK_PORTS
                                        if p != int(port)]
            last_err = None
            for cand in candidates:
                try:
                    self._httpd = _Exclusive((bind_addr, cand), Handler)
                    break
                except OSError as e:
                    last_err = f"port {cand}: {e.__class__.__name__}: {e}"
                    self._httpd = None
            if self._httpd is None:
                self._last_error = f"no allowed port could be bound. {last_err}"
                raise MapServerError("MAP_SERVER_NO_PORT", self._last_error,
                                     {"tried": candidates})

            self._port = self._httpd.server_address[1]
            self._bind = bind_addr
            self._started_at = utc_now()
            self._thread = threading.Thread(target=self._httpd.serve_forever,
                                            name="map-package-server", daemon=True)
            self._thread.start()

            if not self._self_check():
                try:
                    self._httpd.shutdown(); self._httpd.server_close()
                except OSError:
                    pass
                hijacked, self._httpd, self._thread = self._port, None, None
                self._port = None
                self._last_error = (f"bound port {hijacked} but another server answered "
                                    f"on it; refusing to report success")
                raise MapServerError("MAP_SERVER_HIJACKED", self._last_error,
                                     {"port": hijacked})
            self._last_error = None
        return self.state()

    def stop(self) -> dict:
        with self._lock:
            httpd, t = self._httpd, self._thread
        if httpd:
            httpd.shutdown()
            httpd.server_close()
        if t:
            t.join(timeout=3.0)
        with self._lock:
            self._httpd = self._thread = self._port = None
        return self.state()

    def _self_check(self) -> bool:
        try:
            with urllib.request.urlopen(
                    f"http://{self._bind}:{self._port}/{MAP_SERVER_PROBE}", timeout=3) as r:
                return r.status == 200 and r.read().decode("ascii", "replace") == MAP_SERVER_PROBE
        except Exception:
            return False

    def state(self) -> dict:
        return {"ok": True, "running": self.running, "port": self._port,
                "map_server_bind": self._bind,
                "map_server_running": self.running,
                "map_server_port": self._port,
                "map_server_root": str(maps_dir()),
                "last_server_error": self._last_error,
                "started_at": self._started_at,
                "directory": str(maps_dir()),
                "served": list(self._served),
                "note": ("Serves GET only, .sqlite only, from the map package "
                         "directory only. Not a general file server.")}


MAP_SERVER = MapPackageServer()


def map_server_state(_body: dict | None = None) -> dict:
    return MAP_SERVER.state()


def map_server_start(body: dict) -> dict:
    port = (body or {}).get("port")
    return MAP_SERVER.start(MAP_SERVER_DEFAULT_PORT if port in (None, "") else int(port),
                            bind=str((body or {}).get("bind") or "").strip() or None)


def map_server_stop(_body: dict | None = None) -> dict:
    return MAP_SERVER.stop()


# --------------------------------------------------------------------------------------
# MANUAL DEPLOY PLAN  (lifted verbatim; host-local, touches no device)
# --------------------------------------------------------------------------------------

MAP_DEPLOY_OPERATION_ID = "map_package_deploy"
MAP_DEV_DEST = "/tmp/map.sqlite"
MAP_DEV_ENGINE = "/tmp/ascent_map_engine"
MAP_DEV_ZOOM_FILE = "/tmp/ascent_map_zoom"
MAP_PROTECTED_PROCESSES = ("GlassesUI", "ar_ldy_gnd")


def map_deploy_plan(body: dict) -> dict:
    name = str((body or {}).get("name") or "").strip()
    if not name:
        raise maptiles.MapTileError("NAME_REQUIRED", "name the package to deploy")
    path = map_package_path(name)
    verify = maptiles.verify_package(path, sample_limit=int((body or {}).get("sample_limit") or 0))

    dest = str((body or {}).get("dest") or MAP_DEV_DEST)
    staging = dest + ".new"
    host = str((body or {}).get("host_ip") or "").strip()
    port = int((body or {}).get("port") or MAP_SERVER_DEFAULT_PORT)
    device = str((body or {}).get("device_ip") or HOST_CFG.get("ground") or "192.168.3.102")

    if not host:
        for a in (network_adapters().get("adapters") or []):
            if a.get("ready"):
                for addr in a.get("addresses") or []:
                    if addr.get("ip"):
                        host = addr["ip"]
                        break
            if host:
                break

    url = f"http://{host or '<PC-IP>'}:{port}/{path.name}"
    steps = [
        {"n": 1, "where": "PC", "why": "Serve the package from this PC.",
         "command": f"(START SERVING in the app, or: cd {maps_dir()} && python -m http.server {port} --bind 0.0.0.0)"},
        {"n": 2, "where": "VRX root shell",
         "why": "Download to a TEMPORARY name. Never write onto the live database: "
                "the renderer holds it open and would read a file changing underneath it.",
         "command": f"rm -f {staging}\nwget -O {staging} {url}"},
        {"n": 3, "where": "VRX root shell", "why": "Confirm the transfer is complete and intact.",
         "command": f"ls -l {staging}\nsha256sum {staging}   # expect {verify['sha256']}"},
        {"n": 4, "where": "VRX root shell",
         "why": "Stop ONLY the map engine. Stopping " + " or ".join(MAP_PROTECTED_PROCESSES)
                + " would take the display with it.",
         "command": f"kill $(pidof {pathlib.PurePosixPath(MAP_DEV_ENGINE).name})\nsleep 2\n"
                    f"pidof {' '.join(MAP_PROTECTED_PROCESSES)}   # both must still be alive"},
        {"n": 5, "where": "VRX root shell",
         "why": "Atomic rename, so the reader never sees a half-written file.",
         "command": f"mv {staging} {dest}"},
        {"n": 6, "where": "VRX root shell", "why": "Restart the engine and confirm it read the new database.",
         "command": f"{MAP_DEV_ENGINE} >/tmp/engine_console.log 2>&1 &\nsleep 3\n"
                    f"pidof {pathlib.PurePosixPath(MAP_DEV_ENGINE).name}\n"
                    f"tail -40 /tmp/ascent_map_engine.log"},
    ]
    expect = {
        "zoom_min": verify["zoom_min"], "zoom_max": verify["zoom_max"],
        "note": (f"The engine discovers zooms from the database, so expect "
                 f"STAT map_zmin={verify['zoom_min']} and map_zmax={verify['zoom_max']}, "
                 f"and STAT tile_decodefail=0."),
        "zoom_control": (f"echo <z> > {MAP_DEV_ZOOM_FILE}  (clamped to "
                         f"z{verify['zoom_min']}-z{verify['zoom_max']})"),
    }
    return {
        "ok": True, "operation_id": MAP_DEPLOY_OPERATION_ID,
        "package": {"name": path.name, "path": str(path),
                    "bytes": verify["file_bytes"], "sha256": verify["sha256"]},
        "verify": verify, "deployable": verify["ok"], "blockers": verify["problems"],
        "endpoint": {"host_ip": host or None, "port": port, "url": url, "device_ip": device},
        "destination": {
            "path": dest, "staging": staging,
            "is_development_path": dest == MAP_DEV_DEST,
            "note": ("/tmp on the MAX is a ~469.5 MiB tmpfs: RAM-backed, and the "
                     "package is gone on reboot. Development/test destination."),
        },
        "steps": steps, "expect": expect,
        "safety": ("Never `wget -O` onto the live database while the engine is "
                   "running. Download to a temporary name, stop only the map engine, "
                   "rename, restart. Do not stop "
                   + " or ".join(MAP_PROTECTED_PROCESSES) + "."),
    }


# --------------------------------------------------------------------------------------
# CoT MULTICAST LISTENER  (lifted verbatim; receive-only, host-local)
# --------------------------------------------------------------------------------------

COT_OPERATION_ID = "cot_listener"


class CotListener:
    """Owns the multicast socket(s) and the tracker they feed."""

    VRX_COT_PORT = 4242

    def __init__(self):
        self._lock = threading.RLock()
        self._threads = []
        self._socks = []
        self._stop = threading.Event()
        self._tracker = cot.CotTracker()
        self._cfg = {"group": cot.DEFAULT_GROUP, "port": cot.DEFAULT_PORT,
                     "interfaces": [], "joined": [], "failed": []}
        self._error = None
        self._started_at = None
        self._fwd_sock = None
        self._forwarded = 0
        self._forward_errors = 0
        self._forward_error = None
        self._sources: dict = {}

    @property
    def running(self) -> bool:
        return any(t.is_alive() for t in self._threads)

    def start(self, group: str, port: int, interfaces, ifname: str | None = None) -> dict:
        if isinstance(interfaces, str):
            interfaces = [interfaces]
        interfaces = [str(i).strip() for i in (interfaces or []) if str(i).strip()]
        with self._lock:
            if self.running:
                raise ValueError("the CoT listener is already running; stop it first")
            if not interfaces:
                raise ValueError(
                    "at least one local interface address is required. Multicast is "
                    "joined per interface, and this host has several.")
            for iface in interfaces:
                ipaddress.IPv4Address(iface)
            g = ipaddress.IPv4Address(group)
            if not g.is_multicast:
                raise ValueError(f"{group} is not a multicast address")
            if not (1 <= int(port) <= 65535):
                raise ValueError(f"port {port} is out of range")

            socks, joined, failed = [], [], []
            for iface in interfaces:
                sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
                try:
                    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    sock.bind(("", int(port)))
                    mreq = socket.inet_aton(group) + socket.inet_aton(iface)
                    sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
                    sock.settimeout(0.5)
                except OSError as e:
                    sock.close()
                    failed.append({"interface": iface,
                                   "error": sanitize_error(f"{type(e).__name__}: {e}")})
                    continue
                socks.append((iface, sock))
                joined.append(iface)

            if not socks:
                raise OSError("no interface could join the group: "
                              + "; ".join(f["error"] for f in failed))

            self._socks = [s for _, s in socks]
            self._tracker.reset()
            self._sources = {}
            self._error = None
            self._stop.clear()
            self._cfg = {"group": group, "port": int(port),
                         "interfaces": interfaces, "joined": joined, "failed": failed}
            self._started_at = utc_now()
            self._threads = []
            for iface, sock in socks:
                t = threading.Thread(target=self._run, args=(iface, sock),
                                     name=f"cot-{iface}", daemon=True)
                t.start()
                self._threads.append(t)
        return self.state()

    def _forward(self, data: bytes) -> None:
        host = HOST_CFG.get("ground")
        if not host:
            return
        try:
            sock = self._fwd_sock
            if sock is None:
                sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                sock.setblocking(False)
                self._fwd_sock = sock
            sock.sendto(data, (host, self.VRX_COT_PORT))
            self._forwarded += 1
        except Exception as e:  # noqa: BLE001
            self._forward_errors += 1
            self._forward_error = sanitize_error(f"{type(e).__name__}: {e}")

    def _run(self, iface: str, sock) -> None:
        while not self._stop.is_set():
            try:
                data, addr = sock.recvfrom(cot.MAX_DATAGRAM)
            except socket.timeout:
                continue
            except OSError as e:
                if not self._stop.is_set():
                    self._error = sanitize_error(f"{type(e).__name__}: {e}")
                break
            key = (iface, addr[0])
            row = self._sources.setdefault(
                key, {"interface": iface, "from": addr[0], "datagrams": 0,
                      "bytes": 0, "accepted": 0, "head": None})
            row["datagrams"] += 1
            row["bytes"] += len(data)
            if row["head"] is None:
                row["head"] = data[:24].hex()
            if self._tracker.offer(data) is not None:
                row["accepted"] += 1
                self._forward(data)

    def stop(self) -> dict:
        with self._lock:
            self._stop.set()
            threads, socks = list(self._threads), list(self._socks)
            group = self._cfg.get("group") or cot.DEFAULT_GROUP
            joined = list(self._cfg.get("joined") or [])
        for t in threads:
            t.join(timeout=2.0)
        for sock, iface in zip(socks, joined + [None] * len(socks)):
            try:
                if iface:
                    sock.setsockopt(socket.IPPROTO_IP, socket.IP_DROP_MEMBERSHIP,
                                    socket.inet_aton(group) + socket.inet_aton(iface))
            except OSError:
                pass
            try:
                sock.close()
            except OSError:
                pass
        with self._lock:
            self._threads = []
            self._socks = []
        return self.state()

    def state(self) -> dict:
        c = self._tracker.counters
        sources = sorted(self._sources.values(),
                         key=lambda r: r["datagrams"], reverse=True)
        doc = {
            "ok": True, "operation_id": COT_OPERATION_ID,
            "running": self.running, "started_at": self._started_at,
            "config": dict(self._cfg), "error": self._error,
            "forwarded_to_vrx": self._forwarded,
            "forward_target": f"{HOST_CFG.get('ground')}:{self.VRX_COT_PORT}",
            "forward_errors": self._forward_errors, "forward_error": self._forward_error,
            "counters": dict(c, errors=dict(c["errors"])),
            "unparsed": list(self._tracker.unparsed),
            "sources": sources,
            "players": self._tracker.players() if self.running else [],
        }
        if not self.running:
            return doc
        if c["datagrams"] == 0:
            doc["diagnosis"] = (
                f"Joined {len(self._cfg['joined'])} interface(s) and received nothing on "
                f"{self._cfg['group']}:{self._cfg['port']}. Since every local interface is "
                "joined, this is not a wrong-adapter problem. Usual causes: the access "
                "point is not forwarding multicast between wireless clients; ATAK is not "
                "transmitting mesh SA; or ATAK is sending to a TAK server rather than the "
                "mesh.")
            doc["diagnosis_level"] = "warn"
        elif c["accepted"] == 0 and c["takproto"] > 0:
            doc["diagnosis"] = (
                f"{c['takproto']} TAK Protocol (protobuf) datagram(s) arrived and none "
                "could be decoded. Setting ATAK's mesh/SA transmit encoding to XML is the "
                "immediate workaround.")
            doc["diagnosis_level"] = "warn"
        elif c["accepted"] == 0:
            doc["diagnosis"] = (
                f"{c['datagrams']} datagram(s) arrived and none parsed as CoT. This is a "
                "decoding problem, not a connectivity one.")
            doc["diagnosis_level"] = "warn"
        return doc


COT_LISTENER = CotListener()


def cot_state(_body: dict | None = None) -> dict:
    return COT_LISTENER.state()


def cot_receiver_state(_body: dict | None = None) -> dict:
    """Passive read of the receiver's CoT status from an existing bridge adapter.

    Never establishes a connection and never reasserts anything: before the first
    map operation this reports NOT CONNECTED rather than reaching out, so merely
    looking at the page opens no socket to the aircraft."""
    return {"ok": True, "vrx": maps_vrx_status()}


def local_ipv4_interfaces() -> list:
    if os.name == "nt":
        # Windows path uses the AC+ PowerShell inventory; standalone falls back to
        # a hostname-based probe so the picker is not empty on Windows either.
        rows = []
        try:
            for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
                ip = info[4][0]
                if ip.startswith("127."):
                    continue
                rows.append({"ip": ip, "prefix": None, "name": ip,
                             "description": ip, "ifindex": None, "status": "Up"})
        except OSError:
            pass
        # De-duplicate.
        seen, out = set(), []
        for r in rows:
            if r["ip"] in seen:
                continue
            seen.add(r["ip"])
            out.append(r)
        return out
    rows = []
    try:
        out = subprocess.run(["ip", "-4", "-o", "addr", "show"],
                             capture_output=True, text=True, timeout=5).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 4 and parts[2] == "inet":
                ip, _, prefix = parts[3].partition("/")
                if ip.startswith("127."):
                    continue
                rows.append({"ip": ip, "prefix": int(prefix or 0), "name": parts[1],
                             "description": parts[1], "ifindex": None, "status": "Up"})
    except (OSError, subprocess.SubprocessError, ValueError):
        pass
    return rows


def cot_interfaces() -> dict:
    try:
        rows = local_ipv4_interfaces()
    except Exception as e:  # noqa: BLE001
        return {"ok": False, "error": sanitize_error(f"{type(e).__name__}: {e}"),
                "interfaces": [],
                "note": "The host's network adapters could not be enumerated."}
    device_ips = {}
    try:
        for a in network_adapters().get("adapters", []):
            for addr in a.get("addresses", []):
                if addr.get("ip"):
                    device_ips[addr["ip"]] = a.get("name")
    except Exception:
        pass
    out = []
    for r in rows:
        ip = r["ip"]
        status = str(r.get("status") or "")
        out.append({**r,
                    "is_device_link": ip in device_ips,
                    "is_link_local": ip.startswith("169.254."),
                    "is_up": status.lower() == "up",
                    "device_name": device_ips.get(ip)})
    out.sort(key=lambda r: (not r["is_up"], r["is_device_link"], r["is_link_local"],
                            str(r["ip"])))
    return {"ok": True, "interfaces": out,
            "note": ("A multicast join names the interface it joins on. Adapters whose "
                     "other end is an Ascent unit are marked: a TAK mesh will not be "
                     "there.")}


def cot_start(body: dict) -> dict:
    body = body or {}
    ifaces = body.get("interfaces")
    if not ifaces:
        one = str(body.get("interface") or "").strip()
        if one:
            ifaces = [one]
        else:
            ifaces = [i["ip"] for i in cot_interfaces().get("interfaces", [])
                      if i.get("is_up") and not i.get("is_device_link")]
    return COT_LISTENER.start(
        group=str(body.get("group") or cot.DEFAULT_GROUP),
        port=int(body.get("port") or cot.DEFAULT_PORT),
        interfaces=ifaces)


def cot_stop(_body: dict | None = None) -> dict:
    return COT_LISTENER.stop()


# --------------------------------------------------------------------------------------
# MAP PREVIEW TILE PROXY  (lifted verbatim; host-local)
# --------------------------------------------------------------------------------------

MAP_PREVIEW_CACHE_MAX = 512
_MAP_PREVIEW_CACHE: "collections.OrderedDict[tuple, bytes]" = collections.OrderedDict()
_MAP_PREVIEW_LOCK = threading.Lock()


def image_content_type(data: bytes) -> str:
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return "image/png"
    if data[:3] == b"\xff\xd8\xff":
        return "image/jpeg"
    if data[:6] in (b"GIF87a", b"GIF89a"):
        return "image/gif"
    if data[:4] == b"RIFF" and data[8:12] == b"WEBP":
        return "image/webp"
    if data[:4] == b"<svg" or data[:5] == b"<?xml":
        return "image/svg+xml"
    return "application/octet-stream"


def map_preview_tile(source_name: str, z: int, x: int, y: int) -> bytes | None:
    maps_sources()
    source = _MAP_SOURCES.get(source_name)
    if source is None:
        raise maptiles.MapTileError("UNKNOWN_SOURCE", f"no such map source: {source_name}")
    if not (0 <= z <= 22):
        raise maptiles.MapTileError("ZOOM_OUT_OF_RANGE", f"zoom {z} is outside 0..22")
    span = 1 << z
    if not (0 <= x < span and 0 <= y < span):
        raise maptiles.MapTileError("TILE_OUT_OF_RANGE",
                                    f"tile {z}/{x}/{y} is outside the zoom-{z} grid")
    key = (source_name, z, x, y)
    with _MAP_PREVIEW_LOCK:
        hit = _MAP_PREVIEW_CACHE.get(key)
        if hit is not None:
            _MAP_PREVIEW_CACHE.move_to_end(key)
            return hit
    data = maptiles.fetch_tile(source, z, x, y)
    if data is None:
        return None
    with _MAP_PREVIEW_LOCK:
        _MAP_PREVIEW_CACHE[key] = data
        while len(_MAP_PREVIEW_CACHE) > MAP_PREVIEW_CACHE_MAX:
            _MAP_PREVIEW_CACHE.popitem(last=False)
    return data


# --------------------------------------------------------------------------------------
# PACKAGE BUILD  (lifted verbatim; host-local)
# --------------------------------------------------------------------------------------

_MAPSTER_PLUS_OPERATIONS = None   # no private composition provider in standalone


class MapBuild:
    """One package build, on a background thread."""

    def __init__(self):
        self._lock = threading.RLock()
        self._thread = None
        self._cancel = threading.Event()
        self._state = {"running": False, "stored": 0, "missing": 0, "bytes": 0,
                       "tiles_total": 0, "zoom": None, "started_at": None,
                       "finished_at": None, "error": None, "result": None, "target": None}

    @property
    def running(self) -> bool:
        t = self._thread
        return bool(t and t.is_alive())

    def start(self, source, rect, zmin, zmax, out_path, budget_bytes) -> dict:
        with self._lock:
            if self.running:
                raise maptiles.MapTileError("BUILD_IN_PROGRESS",
                                            "a package build is already running")
            self._cancel.clear()
            try:
                tiles_total = int(maptiles.estimate(rect, zmin, zmax).get("tiles") or 0)
            except Exception:  # noqa: BLE001
                tiles_total = 0
            self._state.update({"running": True, "stored": 0, "missing": 0, "bytes": 0,
                                "tiles_total": tiles_total, "phase": None,
                                "zoom": None, "started_at": utc_now(), "finished_at": None,
                                "error": None, "result": None, "target": str(out_path)})
            self._thread = threading.Thread(
                target=self._run, name="map-build",
                args=(source, rect, zmin, zmax, out_path, budget_bytes), daemon=True)
            self._thread.start()
        return self.state()

    def start_composite(self, base, grg, output) -> dict:
        with self._lock:
            if self.running:
                raise maptiles.MapTileError("BUILD_IN_PROGRESS", "a package build is already running")
            self._cancel.clear()
            self._state.update(running=True, stored=0, missing=0, bytes=0, tiles_total=0,
                               zoom=None, started_at=utc_now(), finished_at=None, error=None,
                               result=None, target=str(output), phase="PREPARING GRG")

            def run():
                def progress(p):
                    with self._lock:
                        self._state.update(p)
                try:
                    operations = _MAPSTER_PLUS_OPERATIONS
                    flatten = operations.flatten_grg if operations is not None else caddx_map_composite.flatten
                    result = flatten(base, grg, output, progress=progress, cancel=self._cancel)
                    maptiles.write_manifest(result)
                    progress({"result": result, "bytes": result["file_bytes"]})
                except Exception as e:  # noqa: BLE001
                    progress({"error": {"code": getattr(e, "code", "COMPOSITE_FAILED"),
                                        "message": sanitize_error(str(e))}})
                finally:
                    progress({"running": False, "finished_at": utc_now()})
            self._thread = threading.Thread(target=run, name="map-composite", daemon=True)
            self._thread.start()
        return self.state()

    def cancel(self) -> dict:
        self._cancel.set()
        return self.state()

    def _run(self, source, rect, zmin, zmax, out_path, budget_bytes) -> None:
        def fetch(src, z, x, y):
            if self._cancel.is_set():
                raise maptiles.MapTileError("BUILD_CANCELLED", "cancelled by the operator")
            return maptiles.fetch_tile(src, z, x, y)

        def progress(p):
            with self._lock:
                self._state.update(p)

        try:
            res = maptiles.build_package(source, rect, zmin, zmax, out_path,
                                         budget_bytes=budget_bytes, fetch=fetch,
                                         progress=progress)
            maptiles.write_manifest(res)
            with self._lock:
                self._state.update({"result": res, "stored": res["tiles_stored"],
                                    "missing": res["tiles_missing"],
                                    "bytes": res["file_bytes"]})
        except maptiles.MapTileError as e:
            with self._lock:
                self._state["error"] = {"code": e.code, "message": sanitize_error(str(e)),
                                        "evidence": e.evidence}
        except Exception as e:  # noqa: BLE001
            with self._lock:
                self._state["error"] = {"code": "BUILD_FAILED",
                                        "message": sanitize_error(f"{type(e).__name__}: {e}")}
        finally:
            with self._lock:
                self._state["running"] = False
                self._state["finished_at"] = utc_now()

    def state(self) -> dict:
        with self._lock:
            return dict(self._state, running=self.running)


MAP_BUILD = MapBuild()


def maps_packages() -> list[dict]:
    out = []
    for p in sorted(maps_dir().glob("*.sqlite")):
        row = {"name": p.stem, "path": str(p), "bytes": p.stat().st_size,
               "kind": "tile_source",
               "modified": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime(p.stat().st_mtime))}
        man = p.with_suffix(".manifest.json")
        if man.exists():
            try:
                doc = json.loads(man.read_text(encoding="utf-8"))
                row.update({"zoom_min": doc.get("zoom_min"), "zoom_max": doc.get("zoom_max"),
                            "tiles": doc.get("tiles_stored"), "sha256": doc.get("sha256"),
                            "source": (doc.get("source") or {}).get("name"),
                            "imported": bool(doc.get("imported")),
                            "rectangle": doc.get("rectangle"),
                            "formats": doc.get("formats_detected")})
            except (OSError, ValueError):
                row["manifest_error"] = "the manifest could not be read"
        else:
            row["manifest_missing"] = True
        out.append(row)
    return out


def maps_overlays() -> list[dict]:
    out = []
    for p in sorted(maps_dir().glob("*.overlay.json")):
        row = {"name": p.name[:-len(".overlay.json")], "path": str(p),
               "bytes": p.stat().st_size, "kind": "overlay"}
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
            row.update({"name": doc.get("name") or row["name"],
                        "feature_count": doc.get("feature_count"),
                        "bounds": doc.get("bounds"),
                        "raster_pending": bool(doc.get("raster_pending")),
                        "render_status": doc.get("render_status") or "ingested",
                        "imported_from": doc.get("imported_from")})
        except (OSError, ValueError):
            row["manifest_error"] = "the overlay file could not be read"
        out.append(row)
    return out


# Native OpenFileDialog, lifted from the AC+ firmware lane (dev_harness.firmware_browse).
# A WebView <input type=file> hands the page file CONTENT and never a path, and the
# importer needs a path it can open and stream -- so a real native dialog is used on
# Windows, and elsewhere the UI falls back to a typed path.
_BROWSE_PS = r"""
Add-Type -AssemblyName System.Windows.Forms | Out-Null
$d = New-Object System.Windows.Forms.OpenFileDialog
$d.Title = '__TITLE__'
$d.Filter = '__FILTER__'
$d.FilterIndex = 1
$d.RestoreDirectory = $true
$d.Multiselect = $false
if ($d.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
  [pscustomobject]@{ ok = $true; path = $d.FileName } | ConvertTo-Json -Compress
} else {
  [pscustomobject]@{ ok = $false; path = '' } | ConvertTo-Json -Compress
}
"""


def _native_browse(title: str, file_filter: str) -> dict:
    """A real native OpenFileDialog on Windows; a typed-path fallback elsewhere.

    TITLE AND FILTER ARE INTERPOLATED INTO POWERSHELL, so they are refused unless
    they are plain. They are internal constants today and never operator input; the
    guard keeps that true if a caller is ever added carelessly.
    """
    for part in (title, file_filter):
        if any(ch in part for ch in ("'", "\n", "\r", "`", "$")):
            return {"ok": False, "error": "BROWSE_FAILED",
                    "message": "the file dialog wording must be plain text"}
    if platform.system().lower() != "windows":
        return {"ok": False, "error": "BROWSE_UNAVAILABLE",
                "message": ("A native file chooser requires Windows; type or paste "
                            "the path to the file instead.")}
    # STA is required for a Windows Forms dialog, and the dialog is modal for as long
    # as the operator leaves it open -- so this call gets no timeout of its own.
    try:
        cp = subprocess.run(
            ["powershell.exe", "-NoProfile", "-NonInteractive", "-STA", "-Command",
             _BROWSE_PS.replace("__TITLE__", title).replace("__FILTER__", file_filter)],
            capture_output=True, text=True)
    except OSError as e:
        return {"ok": False, "error": "BROWSE_FAILED",
                "message": sanitize_error(f"the file dialog could not be opened: {type(e).__name__}")}
    if cp.returncode != 0:
        return {"ok": False, "error": "BROWSE_FAILED",
                "message": sanitize_error((cp.stderr or cp.stdout or
                                           "the file dialog could not be opened").strip())}
    raw = (cp.stdout or "").strip()
    if not raw:
        return {"ok": True, "cancelled": True}
    try:
        obj = json.loads(raw)
    except ValueError:
        return {"ok": False, "error": "BROWSE_FAILED",
                "message": "the file dialog returned no usable result"}
    if not obj.get("ok") or not obj.get("path"):
        return {"ok": True, "cancelled": True}
    return {"ok": True, "cancelled": False, "path": str(obj["path"])}


def maps_import_browse(_body: dict | None = None) -> dict:
    """Native file picker for a .sqlite tile store to import."""
    return _native_browse("Select a map tile store (.sqlite)",
                          "map tile store (*.sqlite)|*.sqlite|All files (*.*)|*.*")


def maps_import_overlay_browse(_body: dict | None = None) -> dict:
    """Native file picker for a .kmz/.kml overlay/GRG."""
    return _native_browse("Select a KMZ/KML overlay",
                          "KMZ/KML overlay (*.kmz;*.kml)|*.kmz;*.kml|All files (*.*)|*.*")


def maps_import(body: dict | None = None) -> dict:
    body = body or {}
    path = str(body.get("path") or "").strip()
    if not path:
        raise maptiles.MapTileError("IMPORT_PATH_REQUIRED",
                                    "choose a .sqlite map file to import")
    result = maptiles.ingest_external_sqlite(path, maps_dir())
    return {"ok": True, "imported": result, "packages": maps_packages()}


def _legacy_maps_root():
    raw = os.environ.get('ASCENT_MAPSTER_LEGACY_ROOT')
    if not raw:
        return None
    path = Path(raw)
    return path if path.is_absolute() and path.is_dir() and path.resolve() != maps_dir().resolve() else None


def _legacy_regular(path):
    try:
        info = path.lstat()
        return stat.S_ISREG(info.st_mode) and not (
            getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    except OSError:
        return False


def _copy_legacy_file(source, destination, *, sqlite=False):
    if not _legacy_regular(source):
        return 'skipped'
    try:
        destination.lstat()
        return 'skipped'
    except FileNotFoundError:
        pass
    temporary = None
    try:
        with source.open('rb') as original:
            before = os.fstat(original.fileno())
            if before != source.lstat() or not _legacy_regular(source):
                return 'skipped'
            if sqlite:
                if original.read(16) != b'SQLite format 3\x00':
                    return 'failed'
                original.seek(0)
            with NamedTemporaryFile(dir=destination.parent, prefix='.legacy-map-', delete=False) as output:
                temporary = Path(output.name)
                shutil.copyfileobj(original, output, length=1024 * 1024)
            after = os.fstat(original.fileno())
            if (before.st_size, before.st_mtime_ns) != (after.st_size, after.st_mtime_ns):
                return 'failed'
        # Atomic no-replace publish keeps an existing map safe even if another job
        # created it while this copy was in progress.
        os.link(temporary, destination)
    except FileExistsError:
        return 'skipped'
    except OSError:
        return 'failed'
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    return 'copied'


def maps_import_legacy(body):
    """Copy Industrial's local map library to this widget without touching originals."""
    source = _legacy_maps_root()
    if body != {} or source is None:
        raise maptiles.MapTileError('LEGACY_MAP_LIBRARY_UNAVAILABLE', 'The Industrial map folder is unavailable.')
    destination = maps_dir()
    results = {'copied': 0, 'skipped': 0, 'failed': 0, 'metadata_failed': 0}
    for path in sorted(source.glob('*.sqlite')):
        result = _copy_legacy_file(path, destination / path.name, sqlite=True)
        results[result] += 1
        manifest = path.with_suffix('.manifest.json')
        if result == 'copied' and _legacy_regular(manifest):
            outcome = _copy_legacy_file(manifest, destination / manifest.name)
            if outcome == 'failed':
                results['metadata_failed'] += 1
    return {'ok': True, **results}


def maps_grg_preview(body: dict | None = None) -> dict:
    source = str((body or {}).get("path") or "")
    layers = caddx_map_composite.read_grg(source)
    return {"ok": True, **caddx_map_composite.summary(layers)}


def maps_grg_flatten(body: dict | None = None) -> dict:
    body = body or {}
    if body.get("apply") is not True:
        raise maptiles.MapTileError("APPLY_REQUIRED", "the request must set apply=true")
    base = map_package_path(str(body.get("base") or ""))
    label = maptiles._sanitize_name(str(body.get("name") or ""), fallback="")
    if not label:
        raise maptiles.MapTileError("COMPOSITE_NAME_REQUIRED", "Choose a new composite map name.")
    output = maps_dir() / (label + ".sqlite")
    if output.exists():
        raise maptiles.MapTileError("COMPOSITE_EXISTS", "Choose a new map name; existing maps are never overwritten.")
    return {"ok": True, "build": MAP_BUILD.start_composite(base, str(body.get("path") or ""), output)}


def maps_import_overlay(body: dict | None = None) -> dict:
    body = body or {}
    path = str(body.get("path") or "").strip()
    if not path:
        raise maptiles.MapTileError("OVERLAY_PATH_REQUIRED",
                                    "choose a .kmz or .kml overlay to import")
    result = caddx_kmz.ingest_kmz_overlay(path, maps_dir())
    return {"ok": True, "imported": result, "overlays": maps_overlays()}


# --------------------------------------------------------------------------------------
# AIRCRAFT POSITION + ENGINE FEED
#
# Standalone has neither the CGC/MSP OSD ring nor a connected runtime adapter, so
# the host has no aircraft position and no correlated interface to feed over. These
# report that honestly rather than inventing a fix.
# --------------------------------------------------------------------------------------

def maps_aircraft() -> dict:
    return {"available": False, "reason": "NO_RUNTIME_CONNECTION",
            "tiers": [{"tier": "msp", "available": False, "reason": "NO_OSD_RING"},
                      {"tier": "link", "available": False, "reason": "NO_RUNTIME_CONNECTION"}]}


def maps_aircraft_advice(air: dict) -> dict:
    return {"quality": "none", "source": None,
            "message": ("No aircraft position. The standalone map builder has no "
                        "receiver link; aircraft position is provided by the Ascent "
                        "Control host.")}


def maps_aircraft_annotated() -> dict:
    air = maps_aircraft()
    air["advice"] = maps_aircraft_advice(air)
    return air


class _MapEngineFeeder:
    """Opt-in own-ship feed. Standalone has no host position or binding, so it
    runs but only ever records no_position/no_binding -- never a fake push."""

    def __init__(self, interval: float = 0.5):
        self._interval = interval
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread = None
        self._started_at = None
        self._stats = {"pushes": 0, "push_fail": 0, "no_position": 0, "no_binding": 0}
        self._last = None
        self._last_error = None

    @property
    def running(self) -> bool:
        t = self._thread
        return bool(t and t.is_alive())

    def _push_once(self) -> dict:
        air = maps_aircraft()
        if not air.get("available"):
            self._stats["no_position"] += 1
            return {"pushed": False, "reason": "no_position"}
        self._stats["no_binding"] += 1
        return {"pushed": False, "reason": "no_binding"}

    def _run(self) -> None:
        while not self._stop.is_set():
            self._push_once()
            self._stop.wait(self._interval)

    def start(self, interval=None) -> dict:
        with self._lock:
            if self.running:
                return self.state()
            if interval:
                try:
                    self._interval = max(0.2, min(float(interval), 5.0))
                except (TypeError, ValueError):
                    pass
            self._stop.clear()
            self._stats = {k: 0 for k in self._stats}
            self._last = None
            self._last_error = None
            self._started_at = utc_now()
            self._thread = threading.Thread(target=self._run, name="map-feeder", daemon=True)
            self._thread.start()
        return self.state()

    def stop(self) -> dict:
        self._stop.set()
        t = self._thread
        if t and t.is_alive():
            t.join(timeout=2.0)
        return self.state()

    def state(self) -> dict:
        return {"running": self.running, "interval_s": self._interval,
                "started_at": self._started_at, "stats": dict(self._stats),
                "last_push": self._last, "last_error": self._last_error}


MAP_FEEDER = _MapEngineFeeder()


def maps_feed_engine(body: dict | None = None) -> dict:
    air = maps_aircraft()
    return {"ok": False, "error": "NO_HOST_POSITION",
            "message": "the host has no aircraft position to forward",
            "reason": air.get("reason"), "advice": maps_aircraft_advice(air)}


# --------------------------------------------------------------------------------------
# DOCUMENTS
# --------------------------------------------------------------------------------------

def _optional(label: str, fn):
    try:
        return fn()
    except Exception as e:  # noqa: BLE001
        return {"available": False, "connected": False,
                "reason": f"{label} could not be read",
                "detail": sanitize_error(f"{type(e).__name__}: {e}")}


def _overlay_liveness(rt) -> dict:
    """Is the overlay SHIM alive -- which is not the same as the engine running.

    The engine publishing frames and anything appearing on screen are two different
    facts; the shim is what blits frames into the GlassesUI window. Reads the
    bridge's `runtime_reporting`, which it derives from the shim's own (freshness-
    checked) status file. Never raises: this decorates a status line.
    """
    try:
        doc = rt.call("get_capabilities")
    except Exception as e:  # noqa: BLE001
        return {"live": False, "reason": "the VRX runtime did not answer",
                "detail": sanitize_error(f"{type(e).__name__}")}
    live = doc.get("runtime_reporting")
    if not isinstance(live, bool):
        return {"live": False,
                "reason": "the VRX runtime did not report overlay liveness"}
    return {"live": live,
            "menu_aware": bool(doc.get("supports_menu_aware_overlay")),
            "reason": None if live else
                      ("the overlay is not reporting: either it is not loaded into "
                       "GlassesUI, or its status is too old to trust")}


def maps_vrx_status() -> dict:
    """What the receiver is drawing, read PASSIVELY from an existing bridge adapter.

    Never establishes a connection -- an inspection page must not open a socket to
    the aircraft just by being looked at. Before the first map operation this reports
    NOT CONNECTED; the explicit reads/deploys connect on demand. With no receiver
    configured at all it says so honestly.
    """
    if RECEIVER is None:
        return {"connected": False, "widget_active": False, "map": None,
                "reason": ("No receiver is configured. Start the widget with "
                           "--receiver <ip> to read and deploy to a receiver.")}
    rt = _ACTIVE_ADAPTER
    if not isinstance(rt, vrxrt.VrxRuntimeAdapter):
        return {"connected": False, "widget_active": False, "map": None,
                "reason": "Not connected to the receiver yet. Deploying connects."}
    try:
        st = rt.get_map_status() or {}
    except Exception as e:  # noqa: BLE001
        return {"connected": False, "widget_active": False, "map": None,
                "reason": sanitize_error(f"{type(e).__name__}")}
    overlay = _overlay_liveness(rt)
    return {"connected": True,
            "widget_active": st.get("renderer") == "ACTIVE" and overlay["live"],
            "engine_publishing": st.get("renderer") == "ACTIVE",
            "overlay": overlay,
            "renderer": st.get("renderer"),
            "cot": st.get("cot"),
            "map": st.get("active_map_name") or None,
            "map_path": st.get("active_map_path") or None,
            "projection": st.get("active_projection"),
            "zoom_min": st.get("min_zoom"), "zoom_max": st.get("max_zoom"),
            "generation": st.get("dataset_generation"),
            "map_file_missing": st.get("map_file_missing") is True}


def maps_document(*, host_only=False) -> dict:
    pkgs = _optional("map packages", maps_packages)
    if not isinstance(pkgs, list):
        pkgs_error, pkgs = pkgs, []
    else:
        pkgs_error = None
    total = sum(p.get("bytes") or 0 for p in pkgs)
    return {
        "host_only": host_only,
        "receiver_bound": RECEIVER is not None,
        "aircraft": None if host_only else _optional("aircraft position", maps_aircraft_annotated),
        "engine_feed": None if host_only else _optional("engine feed", MAP_FEEDER.state),
        "vrx": None if host_only else _optional("VRX map state", maps_vrx_status),
        "ok": True, "operation_id": MAPS_OPERATION_ID,
        "directory": _optional("map directory", lambda: str(maps_dir())),
        "sources": _optional("map sources", maps_sources),
        "packages": pkgs, "packages_error": pkgs_error, "packages_bytes": total,
        "overlays": _optional("map overlays", maps_overlays),
        "legacy_maps_available": _legacy_maps_root() is not None,
        "default_budget_mb": MAPS_DEFAULT_BUDGET_MB,
        "max_side_km": maptiles.MAX_SIDE_KM, "warn_side_km": maptiles.WARN_SIDE_KM,
        "build": _optional("build state", MAP_BUILD.state),
        "device": {"capacity_known": False,
                   "note": ("The VRX storage budget is NOT read from the device. "
                            "The figure you set is yours. Locally built totals are measured.")},
        "upload": {"available": False,
                   "reason": ("Deploying a package to a receiver is performed by the "
                              "Ascent Control host.")},
    }


def _receiver_target() -> dict:
    """A stable identity for the configured receiver, used as the stored-map
    catalog's expected_target so a receiver that changes between a catalog read and
    a stored-map selection is refused rather than silently acted on."""
    if RECEIVER is None:
        return {}
    return {"host": RECEIVER.host, "vrx_port": RECEIVER.vrx_port,
            "source_ip": RECEIVER.source_ip}


def map_storage_document(_body: dict | None = None) -> dict:
    """Where map packages can go on the configured receiver, read FROM it.

    Two independent reads: the storage sizes (df/mount over SSH, needs the Service
    Mode key) and the stored-map catalog (list_maps over the widget runtime bridge).
    Each degrades on its own -- a missing SSH key leaves the catalog readable, and an
    unreachable bridge leaves the sizes readable. With no receiver configured it is
    honestly unreachable.
    """
    doc = {"schema": "ascent.map_storage.v1", "reachable": False, "reason": None,
           "stores": [], "destination": "/opt/ascent/maps", "destination_is_sd": False}
    if RECEIVER is None:
        doc["reason"] = ("No receiver is configured, so receiver storage cannot be "
                         "read. Start the widget with --receiver <ip>.")
        return doc

    # Storage sizes over SSH (optional; needs the managed key).
    session, why = _ssh_session()
    if session is None:
        doc["storage_sizes_reason"] = why
    else:
        try:
            r = session.transport.run(
                "for m in / %s; do "
                "  if [ -d \"$m\" ]; then "
                "    df -k \"$m\" 2>/dev/null | tail -1 | "
                "      awk -v m=\"$m\" '{print m\" \"$2\" \"$4}'; "
                "  fi; done; "
                "echo '--mount--'; mount | grep -c '%s' "
                % (mapster_storage.SD_MOUNT, mapster_storage.SD_MOUNT), timeout=8)
            doc["reachable"] = True
            mounted = False
            for line in (r.get("stdout") or "").splitlines():
                parts = line.split()
                if line.strip().isdigit():
                    mounted = int(line.strip()) > 0
                    continue
                if len(parts) != 3 or not parts[1].isdigit():
                    continue
                path, total_k, free_k = parts[0], int(parts[1]), int(parts[2])
                is_sd = path == mapster_storage.SD_MOUNT
                doc["stores"].append({
                    "path": path,
                    "kind": "SD card" if is_sd else "Internal storage",
                    "total_bytes": total_k * 1024, "free_bytes": free_k * 1024,
                    "is_sd": is_sd})
            doc["sd_present"] = mounted and any(x["is_sd"] for x in doc["stores"])
        except OSError as e:
            doc["storage_sizes_reason"] = sanitize_error(str(e))

    # Stored-map catalog over the bridge (for the RECEIVER MAP "use a stored map"
    # control). Decorated with local package names by the vendored enricher.
    target = _receiver_target()
    try:
        adapter = ensure_vrx_runtime()
        catalog = adapter.list_maps()
        if catalog.get("catalog_schema") != 1 or not isinstance(catalog.get("maps"), list):
            raise vrxrt.VrxRuntimeError("MAP_CATALOG_UNAVAILABLE",
                                        "the receiver returned an unreadable map catalog")
        if target != _receiver_target():
            raise vrxrt.VrxRuntimeError("DEVICE_CHANGED",
                                        "the configured receiver changed during the read")
        doc["reachable"] = True
        if isinstance(catalog.get("stores"), list) and catalog["stores"]:
            doc["stores"] = catalog["stores"]
            doc["sd_present"] = any(s.get("is_sd") is True for s in doc["stores"])
        # The catalog is passed through as the bridge reports it (id / token / path /
        # projection / selectable / bytes). AC+ additionally matches each device
        # digest back to a local package name over a streamed receiver read; that
        # enrichment is host-side and not reproduced here, so a stored row is named
        # by what the receiver carries.
        doc["catalog"] = catalog
        doc["catalog_expected_target"] = target
    except ReceiverRequired as e:
        doc["catalog_error"] = e.message
    except (vrxrt.VrxRuntimeError, OSError) as e:
        doc["catalog_error"] = sanitize_error(str(e))

    if not doc["reachable"] and doc["reason"] is None:
        doc["reason"] = doc.get("catalog_error") or doc.get("storage_sizes_reason") \
            or "The receiver could not be reached."
    return doc


def _rect_from(body: dict):
    lat, lon = body.get("lat"), body.get("lon")
    if body.get("mgrs"):
        lat, lon = caddx_mgrs.from_mgrs(str(body["mgrs"]))
    if lat is None or lon is None:
        raise maptiles.MapTileError("CENTRE_REQUIRED",
                                    "a centre is required: lat/lon or an MGRS reference")
    width = float(body.get("width_km") or 0)
    height = body.get("height_km")
    return maptiles.Rectangle(float(lat), float(lon), width,
                              float(height) if height else None)


def resolve_point(body: dict) -> dict:
    text = str((body or {}).get("text") or "").strip()
    if not text:
        raise caddx_mgrs.MgrsError("POINT_EMPTY", "enter an MGRS grid reference or a lat, lon pair")
    pair = re.split(r"[,\s]+", text)
    if len(pair) == 2:
        try:
            lat, lon = float(pair[0]), float(pair[1])
        except ValueError:
            pass
        else:
            if not (-90.0 <= lat <= 90.0):
                raise caddx_mgrs.MgrsError("LAT_OUT_OF_RANGE", f"latitude {lat} is outside -90..90")
            if not (-180.0 <= lon <= 180.0):
                raise caddx_mgrs.MgrsError("LON_OUT_OF_RANGE", f"longitude {lon} is outside -180..180")
            return {"ok": True, "lat": lat, "lon": lon, "format": "decimal",
                    "mgrs": caddx_mgrs.to_mgrs(lat, lon, 5)}
    lat, lon = caddx_mgrs.from_mgrs(text)
    return {"ok": True, "lat": lat, "lon": lon, "format": "mgrs",
            "mgrs": caddx_mgrs.to_mgrs(lat, lon, 5)}


def maps_estimate(body: dict) -> dict:
    body = body or {}
    rect = _rect_from(body)
    zmin, zmax = int(body.get("zmin", 12)), int(body.get("zmax", 16))
    budget = int(float(body.get("budget_mb") or MAPS_DEFAULT_BUDGET_MB) * 1048576)
    sample = None
    name = str(body.get("source") or "")
    if body.get("sample") is not False and name:
        maps_sources()
        src = _MAP_SOURCES.get(name)
        if src is not None:
            try:
                sample = maptiles.sample_tile_bytes(src, rect, zmax, samples=6)
            except Exception as e:  # noqa: BLE001
                sample = {"measured": False, "finding": "unreachable", "mean_bytes": None,
                          "note": sanitize_error(f"{type(e).__name__}: {e}")}
    tile_bytes = (sample or {}).get("mean_bytes") or maptiles.ASSUMED_TILE_BYTES
    est = maptiles.estimate(rect, zmin, zmax, tile_bytes=tile_bytes)
    est["measured"] = bool((sample or {}).get("measured"))
    est["sample"] = sample
    est["deployment"] = maptiles.deployment_assessment(est["sqlite_bytes"])
    return {"ok": True, "estimate": est, "budget": maptiles.fits_budget(est, budget),
            "centre_mgrs": caddx_mgrs.to_mgrs(rect.lat, rect.lon, 5),
            "rectangle": rect.describe()}


def maps_build(body: dict) -> dict:
    body = body or {}
    if body.get("apply") is not True:
        raise maptiles.MapTileError("APPLY_REQUIRED", "the request must set apply=true")
    name = str(body.get("source") or "")
    src = _MAP_SOURCES.get(name) or maps_sources() and _MAP_SOURCES.get(name)
    if src is None:
        raise maptiles.MapTileError("SOURCE_UNKNOWN", f"no map source named {name!r}",
                                    {"available": sorted(_MAP_SOURCES)})
    rect = _rect_from(body)
    zmin, zmax = int(body.get("zmin", 12)), int(body.get("zmax", 16))
    budget = int(float(body.get("budget_mb") or MAPS_DEFAULT_BUDGET_MB) * 1048576)
    label = re.sub(r"[^A-Za-z0-9_.-]+", "_", str(body.get("name") or "").strip())
    if not label:
        label = f"{re.sub(r'[^A-Za-z0-9]+', '_', name)}_{rect.lat:.4f}_{rect.lon:.4f}"
    return MAP_BUILD.start(src, rect, zmin, zmax, maps_dir() / f"{label}.sqlite", budget)


def maps_verify(body: dict) -> dict:
    # The explicit audit route stays strict: full built-package schema + every tile.
    # The deploy gates and import use the cheap ATAK-friendly default.
    return maptiles.verify_package(
        map_package_path(str((body or {}).get("name") or "")), full=True)


def maps_delete(body: dict) -> dict:
    body = body or {}
    if body.get("confirm") is not True:
        raise maptiles.MapTileError("CONFIRM_REQUIRED", "the request must set confirm=true")
    wanted = body.get("names")
    if "names" in body and (not isinstance(wanted, list) or not wanted or
                            any(not isinstance(name, str) or not name for name in wanted)):
        raise maptiles.MapTileError("MAP_NAMES_REQUIRED", "Select at least one local map.")
    removed, failed, freed = [], [], 0
    for pkg in maps_packages():
        if wanted is not None and pkg["name"] not in wanted:
            continue
        for path in (Path(pkg["path"]), Path(pkg["path"]).with_suffix(".manifest.json")):
            if not path.exists():
                continue
            try:
                size = path.stat().st_size
                path.unlink()
                freed += size
                removed.append(path.name)
            except OSError as e:
                failed.append({"file": path.name,
                               "reason": sanitize_error(f"{type(e).__name__}: {e.strerror or e}")})
    return {"ok": not failed, "message": "Some local map files could not be removed." if failed else "", "removed": removed, "failed": failed,
            "freed_bytes": freed, "state": maps_document(host_only=True)}


# --------------------------------------------------------------------------------------
# RECEIVER DEPLOY  (wired to the configured receiver over the runtime bridge)
#
# One-button deploy, stored-map selection, clearing, the overlay override, the VRX
# map-status read and the clear-CoT command drive the configured receiver over the
# vendored ascent_runtime_bridge client (and SSH for the overlay flag). The
# orchestration mirrors the AC+ backend (dev_harness MapDeploy._deploy) minus the
# host's readiness guard and Service-Mode selection, which the standalone replaces
# with one explicitly configured receiver. With nothing configured every entry point
# fails closed with the honest RECEIVER_REQUIRED, never a faked success.
#
# ENGINE/SOFTWARE INSTALL BOUNDARY. This deploys map DATASETS to a receiver whose
# Mapster engine, runtime bridge and overlay are ALREADY installed (the bridge must
# be listening on its port). Installing that software is the AC+ host's Widget
# Manager lifecycle: it needs the private, hash-pinned engine payload (not in this
# repo), the receiver/install-max.sh file transaction, and separate runtime
# activation. See docs/mapster-widget.md for the AC+ integration status.
# --------------------------------------------------------------------------------------

DEPLOY_STAGES = ("validating", "starting map server", "serving", "transferring",
                 "verifying", "activating", "renderer active")


def _same_package(target, name) -> bool:
    if not target or not name:
        return False
    try:
        return Path(str(target)).stem == Path(str(name)).stem
    except (TypeError, ValueError):
        return False


class MapDeploy:
    """One package deployment, end to end, on a background thread.

    Lifted from dev_harness.MapDeploy and reduced to the standalone's one configured
    receiver: ensure_vrx_runtime() establishes the bridge, the package server binds
    to the correlated local address, and install_map/wait_for_map prove the receiver
    is actually drawing the map before reporting success.
    """

    def __init__(self):
        self._lock = threading.RLock()
        self._thread = None
        self._state = self._idle()

    @staticmethod
    def _idle() -> dict:
        return {"ok": True, "running": False, "stage": None, "stages": list(DEPLOY_STAGES),
                "package": None, "started_at": None, "finished_at": None,
                "deployed": False, "error": None, "result": None,
                "map_server_running": False, "map_server_port": None,
                "map_server_root": None, "last_server_error": None}

    @property
    def running(self) -> bool:
        t = self._thread
        return bool(t and t.is_alive())

    def start(self, body: dict) -> dict:
        with self._lock:
            if self.running:
                raise maptiles.MapTileError(
                    "DEPLOY_IN_PROGRESS",
                    f"already deploying {self._state.get('package')!r}")
            name = str((body or {}).get("name") or "").strip()
            if not name:
                raise maptiles.MapTileError("NAME_REQUIRED", "name the package to deploy")
            self._state = self._idle()
            if (body or {}).get("stored_map") is not None:
                self._state["stages"] = ["validating", "selecting stored map",
                                         "activating", "renderer active"]
            self._state.update({"running": True, "stage": self._state["stages"][0],
                                "package": name, "started_at": utc_now()})
            self._thread = threading.Thread(target=self._run, name="map-deploy",
                                            args=(dict(body or {}), name), daemon=True)
            self._thread.start()
        return self.state()

    def _stage(self, stage: str, **extra) -> None:
        with self._lock:
            self._state["stage"] = stage
            self._state.update(extra)

    def _server_fields(self) -> dict:
        st = MAP_SERVER.state()
        return {k: st.get(k) for k in ("map_server_running", "map_server_port",
                                       "map_server_root", "last_server_error")}

    def _run(self, body: dict, name: str) -> None:
        try:
            result = self._deploy(body, name)
            with self._lock:
                self._state["result"] = result
                self._state["deployed"] = True
                self._state["stage"] = self._state["stages"][-1]
        except (maptiles.MapTileError, vrxrt.VrxRuntimeError, ReceiverRequired) as e:
            self._fail(getattr(e, "code", "DEPLOY_FAILED"), str(e),
                       getattr(e, "evidence", {}))
        except Exception as e:  # noqa: BLE001
            self._fail("DEPLOY_FAILED", f"{type(e).__name__}: {e}", {})
        finally:
            with self._lock:
                self._state["running"] = False
                self._state["finished_at"] = utc_now()
                self._state.update(self._server_fields())

    def _fail(self, code: str, message: str, evidence: dict) -> None:
        with self._lock:
            self._state["error"] = {"code": code, "message": sanitize_error(message),
                                    "evidence": evidence or {},
                                    "stage": self._state.get("stage")}

    def _deploy(self, body: dict, name: str) -> dict:
        if body.get("stored_map") is not None:
            return self._select_stored(body)

        # 1 -- validating, before anything leaves this PC.
        build = MAP_BUILD.state()
        if build.get("running") and _same_package(build.get("target"), name):
            raise maptiles.MapTileError(
                "PACKAGE_STILL_BUILDING",
                f"{name} is still being built. Wait for the build to finish, then deploy.",
                {"target": build.get("target"), "stored": build.get("stored")})

        rt = ensure_vrx_runtime()
        path = map_package_path(name)
        size_check = getattr(rt, "validate_map_package_size", None)
        if size_check is not None:
            size_check(path.stat().st_size)
        verify = maptiles.verify_package(path,
                                         sample_limit=int(body.get("sample_limit") or 0))
        if not verify.get("ok"):
            raise maptiles.MapTileError(
                "PACKAGE_UNVERIFIED", "the package did not verify, so it was not sent",
                {"problems": verify.get("problems"), "verify": verify})
        meta = verify.get("metadata") or {}
        projection = maptiles.package_projection(meta)   # raises on unknown
        digest = verify["sha256"]

        # 2 -- starting map server, bound to the address the unit will fetch from.
        host = str(body.get("host_ip") or "").strip() or _host_facing_unit()
        if not host:
            raise maptiles.MapTileError(
                "NO_HOST_ADDRESS",
                "no local address faces the unit, so it has nothing to fetch from")
        self._stage(DEPLOY_STAGES[1])
        srv = MAP_SERVER.start(port=int(body.get("port") or MAP_SERVER_DEFAULT_PORT),
                               bind=host)
        port = srv["map_server_port"]
        self._stage(DEPLOY_STAGES[2], **self._server_fields())

        before = rt.get_map_status()
        generation = before.get("dataset_generation")
        if not isinstance(generation, int):
            generation = -1

        # 3/4 -- transferring + verifying, inside install_map (the unit pulls, hashes).
        self._stage(DEPLOY_STAGES[3])
        centre = _centre(meta)
        installed = rt.install_map(host=host, port=int(port), package=path.name,
                                   sha256=digest, projection=projection, name=name,
                                   tile_count=int(verify.get("tiles") or 0),
                                   package_bytes=path.stat().st_size, **centre)
        self._stage(DEPLOY_STAGES[4])

        # 5 -- activating. A verified transfer is NOT the map drawing.
        self._stage(DEPLOY_STAGES[5])
        status = rt.wait_for_map(name=name, projection=projection,
                                 since_generation=generation,
                                 timeout=float(body.get("timeout") or 150.0))
        return {"name": name, "projection": projection, "sha256": digest,
                "bytes": path.stat().st_size, "tiles": verify.get("tiles"),
                "zoom_min": verify.get("zoom_min"), "zoom_max": verify.get("zoom_max"),
                "slot": installed.get("installed_path"), "install": installed,
                "renderer": status.get("renderer"),
                "dataset_generation": status.get("dataset_generation"),
                "status": status,
                "served_from": f"http://{host}:{port}/{path.name}"}

    def _select_stored(self, body: dict) -> dict:
        expected = body.get("expected_target")
        if expected != _receiver_target():
            raise maptiles.MapTileError("DEVICE_CHANGED",
                                        "Refresh stored maps for the configured receiver.")
        rt = ensure_vrx_runtime()
        before = rt.get_map_status()
        generation = before.get("dataset_generation")
        failures = before.get("dataset_failures")
        if (isinstance(generation, bool) or not isinstance(generation, int)
                or isinstance(failures, bool) or not isinstance(failures, int)):
            raise maptiles.MapTileError("MAP_STATUS_UNKNOWN",
                                        "the current renderer generation could not be read")
        chosen = body["stored_map"]
        rows = rt.list_maps().get("maps") or []
        row = next((r for r in rows if r.get("id") == chosen.get("id")
                    and r.get("token") == chosen.get("token")), None)
        if not row or row.get("selectable") is not True:
            raise maptiles.MapTileError(
                "MAP_CHANGED_OR_UNREADABLE",
                "Refresh stored maps; the selected package changed or is unreadable.")
        if (before.get("active_map_path") == row["path"] and before.get("renderer") == "ACTIVE"
                and before.get("active_projection") == row["projection"]
                and not before.get("map_file_missing") and not before.get("last_dataset_error")):
            return {"source": "stored", "name": before.get("active_map_name"),
                    "status": before, "slot": row["path"], "already_active": True}
        self._stage("selecting stored map")
        selected = rt.select_map(map_id=chosen["id"], token=chosen["token"])
        self._stage("activating")
        status = rt.wait_for_map(name=selected["name"], projection=selected["projection"],
                                 since_generation=generation, since_failures=failures,
                                 timeout=60.0)
        if status.get("active_map_path") != row["path"] or status.get("map_file_missing"):
            raise maptiles.MapTileError("MAP_ACTIVATION_MISMATCH",
                                        "the renderer did not confirm the selected stored map path")
        return {"source": "stored", "name": selected["name"],
                "projection": selected["projection"], "slot": row["path"],
                "status": status, "renderer": status.get("renderer")}

    def state(self) -> dict:
        with self._lock:
            st = dict(self._state, running=self.running)
        if not st.get("map_server_root"):
            st.update(self._server_fields())
        return st


def _centre(meta: dict) -> dict:
    lat, lon = meta.get("centre_lat"), meta.get("centre_lon")
    if lat is None or lon is None:
        return {}
    return {"centre_lat": str(lat), "centre_lon": str(lon)}


def _host_facing_unit() -> str:
    for a in (network_adapters().get("adapters") or []):
        if not a.get("ready"):
            continue
        for addr in a.get("addresses") or []:
            if addr.get("ip"):
                return addr["ip"]
    return ""


MAP_DEPLOY = MapDeploy()


def map_deploy_state(_body: dict | None = None) -> dict:
    # Before anything is configured the state is idle; the honest reason surfaces on
    # the action, not on a passive state read.
    return MAP_DEPLOY.state()


def map_deploy(body: dict | None = None) -> dict:
    """Deploy a built package to the configured receiver (async; poll the state)."""
    _require_receiver()
    return MAP_DEPLOY.start(body or {})


def map_select_stored(body: dict | None = None) -> dict:
    """Activate a map already stored on the receiver, by catalog id + token."""
    body = body or {}
    _require_receiver()
    if not isinstance(body.get("expected_target"), dict) or not body["expected_target"]:
        raise maptiles.MapTileError("DEVICE_CHANGED",
                                    "Refresh stored maps for the configured receiver.")
    if body.get("id") not in {"0", "1", "2", "3"} or not isinstance(body.get("token"), str):
        raise maptiles.MapTileError("MAP_SELECTION_INVALID",
                                    "Choose a map from the receiver catalog.")
    return MAP_DEPLOY.start({"name": "Stored map",
                             "stored_map": {"id": body["id"], "token": body["token"]},
                             "expected_target": body["expected_target"]})


def map_deploy_resume(body: dict | None = None) -> dict:
    """Re-run the deploy of the named (or last-attempted) package.

    The standalone has no Service-Mode interruption to resume across, so RESUME is a
    fresh deploy of the same package rather than continuing a suspended one. It is
    wired so the UI control behaves, and it fails closed without a receiver.
    """
    body = body or {}
    _require_receiver()
    name = str(body.get("name") or (MAP_DEPLOY.state().get("package") or "")).strip()
    if not name:
        raise maptiles.MapTileError("NAME_REQUIRED", "name the package to deploy")
    return MAP_DEPLOY.start({**body, "name": name})


def map_clear(body: dict | None = None) -> dict:
    """Clear the active map, or remove it from the unit entirely."""
    delete = bool((body or {}).get("delete_files"))
    rt = ensure_vrx_runtime()
    result = rt.clear_map(delete_files=delete)
    return {"ok": True, "deleted_files": bool(result.get("files_removed")),
            "files_removed": result.get("files_removed", 0),
            "mode": "remove" if delete else "clear",
            "note": result.get("note"), "vrx": maps_vrx_status()}


ASCENT_ROOT = os.environ.get("MAPSTER_ASCENT_ROOT", "/opt/ascent")
START_SCRIPT = "ascent-start.sh"


def map_show_overlay(_body: dict | None = None) -> dict:
    """Bring the map overlay up now, by setting the on-device show flag and running
    the installed start script. Needs the Service Mode SSH key; honest error without
    it. This touches only the overlay show-flag -- it does not install software."""
    session, why = _ssh_session()
    if session is None:
        return {"ok": False, "error": "RECEIVER_UNREACHABLE", "message": why}
    try:
        root = shlex.quote(ASCENT_ROOT)
        overlay = session.transport.run(
            f"""set -e
            root={root}
            starter="$root/{START_SCRIPT}"
            if [ ! -x "$starter" ]; then starter="$root/bin/{START_SCRIPT}"; fi
            if [ ! -x "$starter" ]; then echo MAPSTER_STARTER_MISSING; exit 0; fi
            mkdir -p "$root/var"
            touch "$root/var/show_map"
            "$starter" >/dev/null 2>&1
            sleep 6
            p=$(pidof GlassesUI | cut -d' ' -f1)
            if [ -n "$p" ] && grep -q ascent_frame_overlay "/proc/$p/maps" 2>/dev/null; then
                echo OVERLAY_ON
            else echo OVERLAY_OFF
            fi
            """, timeout=180)
    except OSError as e:
        return {"ok": False, "error": "RECEIVER_UNREACHABLE",
                "message": sanitize_error(str(e))}
    receipt = (overlay.get("stdout") or "").strip()
    if receipt == "MAPSTER_STARTER_MISSING" and overlay.get("rc") == 0:
        return {"ok": False, "error": "MAPSTER_STARTER_MISSING",
                "message": "The receiver did not report an installed Mapster startup script."}
    on = receipt == "OVERLAY_ON" and overlay.get("rc") == 0
    return {"ok": on, "vrx": maps_vrx_status(),
            "message": "The overlay is on screen." if on else
                       ("The override flag was set but the overlay did not attach; "
                        "GlassesUI may not have restarted cleanly.")}


def map_engine_status() -> dict:
    session, why = _ssh_session()
    if session is None:
        return {"ok": False, "error": "RECEIVER_UNREACHABLE", "message": why}
    try:
        return mapster_lifecycle.status(session)
    except OSError:
        return {"ok": False, "error": "MAPSTER_INVENTORY_UNVERIFIED"}


def map_engine_unload(body: dict) -> dict:
    if body != {}:
        return {"ok": False, "error": "MAPSTER_REQUEST_INVALID", "effects": "NONE"}
    with MAP_DEPLOY._lock:
        if MAP_DEPLOY.running or MAP_FEEDER.running:
            return {"ok": False, "error": "MAPSTER_OPERATION_BUSY", "effects": "NONE"}
        session, why = _ssh_session()
        if session is None:
            return {"ok": False, "error": "RECEIVER_UNREACHABLE", "message": why, "effects": "NONE"}
        try:
            return mapster_lifecycle.unload(session)
        except OSError:
            return {"ok": False, "error": "MAPSTER_REMOVAL_UNCONFIRMED", "effects": "POSSIBLE_PARTIAL"}


def map_vrx_status_read(_body: dict | None = None) -> dict:
    """Explicit status read: establish the connection if needed, then report.

    maps_vrx_status() is passive; this is the version the operator asked for, so
    connecting is what they asked for."""
    ensure_vrx_runtime()
    return {"ok": True, "vrx": maps_vrx_status()}


def maps_clear_cot(body: dict | None = None) -> dict:
    """Drop the CoT objects the receiver is holding (markers by default)."""
    scope = str((body or {}).get("scope") or "markers")
    if scope not in ("markers", "contacts", "all"):
        return {"ok": False, "error": "SCOPE_INVALID",
                "message": "scope must be markers, contacts or all"}
    _try_attach_runtime()
    adapter = _ACTIVE_ADAPTER
    if not isinstance(adapter, vrxrt.VrxRuntimeAdapter):
        return {"ok": False, "error": "NO_RUNTIME_ADAPTER",
                "message": ("The receiver's widget service is not connected, so "
                            "nothing can be cleared on it.")}
    try:
        reply = adapter.call("clear_cot", scope=scope)
    except (vrxrt.VrxRuntimeError, OSError) as e:
        return {"ok": False, "error": "CLEAR_FAILED", "message": sanitize_error(str(e))}
    return {"ok": True, "scope": scope, "reply": reply,
            "note": ("The clear request was sent. The engine claims it on its next "
                     "tick; this reply does not establish consumption or a displayed "
                     "change. Repeated TAK broadcasts can recreate markers; live "
                     "contacts are excluded from markers scope.")}


# --------------------------------------------------------------------------------------
# VRX RUNTIME  (the runtime-bridge link to the configured receiver)
#
# The connect/disconnect/probe diagnostic for the ascent_runtime_bridge link. This is
# the SAME bridge the deploy path uses, so a green probe here means the same thing it
# means there. The Widget Layout / display-profile editor is NOT part of this widget;
# that stays the AC+ host hand-off (the WIDGET LAYOUT tab keeps its notice).
# --------------------------------------------------------------------------------------

def vrx_runtime_document(_body: dict | None = None) -> dict:
    if RECEIVER is None:
        return {"ok": True, "connected": False, "adapter": "none",
                "schema": "ascent.vrx_runtime.v1", "default_port": vrxrt.DEFAULT_PORT,
                "reason": ("No receiver is configured. Start the widget with "
                           "--receiver <ip> to use the runtime bridge.")}
    cfg = RECEIVER
    probe = vrxrt.probe(cfg.host, cfg.vrx_port, source_ip=cfg.source_ip)
    connected = isinstance(_ACTIVE_ADAPTER, vrxrt.VrxRuntimeAdapter)
    return {"ok": True, "operation_id": "vrx_runtime", "schema": "ascent.vrx_runtime.v1",
            "probe": probe, "connected": connected,
            "adapter": _ACTIVE_ADAPTER.name if connected else "none",
            "binding": {"source_ip": cfg.source_ip} if cfg.source_ip else None,
            "default_port": vrxrt.DEFAULT_PORT, "captured_at": utc_now()}


def vrx_runtime_connect(_body: dict | None = None) -> dict:
    """Establish the bridge link explicitly (a diagnostic; operations connect on
    demand). Fails closed with RECEIVER_REQUIRED when nothing is configured."""
    adapter = ensure_vrx_runtime()
    caps = adapter.call("get_capabilities")
    return {"ok": True, "connected": True, "adapter": adapter.name,
            "version": caps.get("version"), "runtime": vrx_runtime_document()}


def vrx_runtime_disconnect(_body: dict | None = None) -> dict:
    """Release the adopted adapter on this host. Nothing is sent to the unit; the
    bridge process on the receiver is untouched."""
    global _ACTIVE_ADAPTER
    with _ADAPTER_LOCK:
        _ACTIVE_ADAPTER = None
    return {"ok": True, "connected": False, "adapter": "none",
            "note": ("The adapter was released on this host. The bridge process on "
                     "the unit is untouched and still running.")}


# --------------------------------------------------------------------------------------
# RC ZOOM
#
# The real MapRcControl (vendored) is driven here with a null runtime adapter: with
# no connected receiver its state() degrades to an honest runtime_unavailable, and
# apply/start fail closed via the vendored code path -- never a faked zoom write.
# The host RC source (SELF live CRSF / OBSERVED OSD) lives in the AC+ host.
# --------------------------------------------------------------------------------------

def rc_source_document() -> dict:
    return {"ok": True, "available": False,
            "assigned": [],
            "picker_source": "VRX-local RC/PWM; host HID does not switch Picker",
            "note": ("Host-generated CRSF and observed MSP_RC sources are provided by "
                     "the Ascent Control host; the standalone widget has no RC stream.")}


class _NullZoomHost:
    """Minimal stand-in for RcZoomRunner: holds a session binding and reports off.

    MapRcControl only reaches the host's set/start paths for host-source bindings,
    and those run _read() first -- which raises RC_IDENTITY_UNKNOWN with no adapter
    -- so this never actually arms anything. It exists so the vendored control's
    graceful-degradation state() has a host document to wrap."""

    def __init__(self):
        self._binding = None
        self._lock = threading.RLock()
        self._thread = None

    def state(self) -> dict:
        return {"ok": True, "operation_id": "rc_map_zoom", "running": False,
                "control_state": "off",
                "binding": self._binding.state() if self._binding else None,
                "writes": 0, "last_write": None, "last_error": None,
                "bridge_result": None, "engine_observation": None,
                "retry_failures": 0, "retry_limit": 3,
                "run_generation": None, "target": None,
                "source_status": {"state": "unconfigured"}, "source_value": None,
                "sources": list(rcact.SOURCES), "rc_source": rc_source_document(),
                "note": "SELF/OBSERVED host sources require the Ascent Control host."}

    def stop(self):
        return self.state()

    def set_binding(self, binding):
        self._binding = None if binding is None else rcact.ZoomBinding.from_dict(binding.state())
        return self.state()

    def start(self):
        return self.state()


RC_ZOOM = MapRcControl(_NullZoomHost(), lambda: None, rc_source_document)


def rc_zoom_state(_body: dict | None = None) -> dict:
    return RC_ZOOM.state()


def rc_zoom_action(body: dict) -> dict:
    body = body or {}
    action = str(body.get("action") or "set").lower()
    if action == "set":
        b = body.get("binding")
        RC_ZOOM.set_binding(None if b is None else rcact.ZoomBinding.from_dict(b))
    elif action == "apply":
        b = body.get("binding")
        if not isinstance(b, dict) or type(b.get("enabled")) is not bool:
            raise rcact.RcActionError("RC_ENABLED_REQUIRED",
                                      "Choose whether RC zoom is enabled before applying.")
        if not isinstance(body.get("expected_target"), list):
            raise rcact.RcActionError("RC_TARGET_REQUIRED",
                                      "Read the selected receiver before applying RC zoom.")
        RC_ZOOM.apply_binding(rcact.ZoomBinding.from_dict(b), body["expected_target"])
    elif action == "start":
        RC_ZOOM.start()
    elif action == "stop":
        RC_ZOOM.stop()
    else:
        raise rcact.RcActionError("RC_BAD_ACTION",
                                  f"unknown action {action!r}; use set, start or stop")
    return RC_ZOOM.state()
