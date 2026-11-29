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
import re
import shutil
import socket
import subprocess
import threading
import time
import http.server
import urllib.request
from datetime import datetime, timezone
from pathlib import Path
from urllib.parse import urlparse

import caddx_map_tiles as maptiles
import caddx_map_composite
import caddx_kmz
import caddx_cot as cot
import caddx_map_feed as mapfeed
import caddx_mgrs
import mapster_storage
import stored_map_names
import caddx_rc_actions as rcact
from map_rc_control import MapRcControl

# --------------------------------------------------------------------------------------
# Config + small primitives (the AC+ host provides these; here they are local).
# --------------------------------------------------------------------------------------

MAPS_OPERATION_ID = "map_tile_package_build"
MAPS_DEFAULT_BUDGET_MB = 256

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
        f"{what} requires a connected Ascent receiver. The standalone Mapster "
        "widget runs the map builder on this PC; deploying to a receiver, reading "
        "its map state and aircraft RC control are performed by the Ascent Control "
        "host.")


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
    """Standalone has no RNDIS/ContainerId correlation layer. The deploy PLAN
    can still be produced; it just prints <PC-IP> where the host would have
    resolved the interface facing the unit."""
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
    """Receiver-side CoT status needs a connected receiver runtime."""
    raise _receiver_required("Reading receiver-side CoT status")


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


def _browse_unavailable(_body=None) -> dict:
    return {"ok": False, "error": "BROWSE_UNAVAILABLE",
            "message": "A native file chooser is not available in the standalone "
                       "widget. Type the path to the file instead."}


maps_import_browse = _browse_unavailable
maps_import_overlay_browse = _browse_unavailable


def maps_import(body: dict | None = None) -> dict:
    body = body or {}
    path = str(body.get("path") or "").strip()
    if not path:
        raise maptiles.MapTileError("IMPORT_PATH_REQUIRED",
                                    "choose a .sqlite map file to import")
    result = maptiles.ingest_external_sqlite(path, maps_dir())
    return {"ok": True, "imported": result, "packages": maps_packages()}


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


def maps_vrx_status() -> dict:
    """No runtime adapter in standalone: honest NOT CONNECTED."""
    return {"connected": False, "widget_active": False, "map": None,
            "reason": ("The standalone Mapster widget has no receiver runtime. "
                       "Receiver map state is read by the Ascent Control host.")}


def maps_document(*, host_only=False) -> dict:
    pkgs = _optional("map packages", maps_packages)
    if not isinstance(pkgs, list):
        pkgs_error, pkgs = pkgs, []
    else:
        pkgs_error = None
    total = sum(p.get("bytes") or 0 for p in pkgs)
    return {
        "host_only": host_only,
        "aircraft": None if host_only else _optional("aircraft position", maps_aircraft_annotated),
        "engine_feed": None if host_only else _optional("engine feed", MAP_FEEDER.state),
        "vrx": None if host_only else _optional("VRX map state", maps_vrx_status),
        "ok": True, "operation_id": MAPS_OPERATION_ID,
        "directory": _optional("map directory", lambda: str(maps_dir())),
        "sources": _optional("map sources", maps_sources),
        "packages": pkgs, "packages_error": pkgs_error, "packages_bytes": total,
        "overlays": _optional("map overlays", maps_overlays),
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


def map_storage_document(_body: dict | None = None) -> dict:
    """Receiver storage is read FROM the receiver, which standalone cannot reach."""
    return {"schema": "ascent.map_storage.v1", "reachable": False,
            "reason": ("The standalone Mapster widget has no receiver connection, so "
                       "receiver storage cannot be read. This is read by the Ascent "
                       "Control host."),
            "stores": [], "destination": "/opt/ascent/maps", "destination_is_sd": False}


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
    return maptiles.verify_package(map_package_path(str((body or {}).get("name") or "")))


def maps_delete(body: dict) -> dict:
    body = body or {}
    if body.get("confirm") is not True:
        raise maptiles.MapTileError("CONFIRM_REQUIRED", "the request must set confirm=true")
    wanted = body.get("names")
    removed, failed, freed = [], [], 0
    for pkg in maps_packages():
        if wanted and pkg["name"] not in wanted:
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
    return {"ok": not failed, "removed": removed, "failed": failed,
            "freed_bytes": freed, "state": maps_document(host_only=True)}


# --------------------------------------------------------------------------------------
# RECEIVER-REQUIRED HANDLERS
#
# One-button deploy, stored-map selection, clearing, the overlay override, the VRX
# map-status read and the clear-CoT command all drive a connected receiver runtime
# that the standalone widget does not have. They fail closed with RECEIVER_REQUIRED
# rather than pretending.
# --------------------------------------------------------------------------------------

def _idle_deploy_state() -> dict:
    return {"ok": True, "running": False, "stage": None, "stages": [],
            "package": None, "started_at": None, "finished_at": None,
            "deployed": False, "error": None, "result": None,
            "map_server_running": MAP_SERVER.running,
            "map_server_port": MAP_SERVER.state().get("map_server_port"),
            "map_server_root": str(maps_dir()), "last_server_error": None,
            "note": ("One-button deploy to a receiver is performed by the Ascent "
                     "Control host. Use MANUAL STEPS for the shell procedure.")}


def map_deploy_state(_body: dict | None = None) -> dict:
    return _idle_deploy_state()


def map_deploy(_body: dict | None = None) -> dict:
    raise _receiver_required("Deploying a map package to a receiver")


def map_select_stored(_body: dict | None = None) -> dict:
    raise _receiver_required("Selecting a map already stored on a receiver")


def map_deploy_resume(_body: dict | None = None) -> dict:
    raise _receiver_required("Resuming a receiver deployment")


def map_clear(_body: dict | None = None) -> dict:
    raise _receiver_required("Clearing the receiver's map")


def map_show_overlay(_body: dict | None = None) -> dict:
    raise _receiver_required("Bringing up the receiver map overlay")


def map_vrx_status_read(_body: dict | None = None) -> dict:
    raise _receiver_required("Reading the receiver's map status")


def maps_clear_cot(_body: dict | None = None) -> dict:
    raise _receiver_required("Clearing dropped CoT points on a receiver")


# --------------------------------------------------------------------------------------
# VRX RUNTIME  (AC+ host hand-off; not vendored)
# --------------------------------------------------------------------------------------

def vrx_runtime_document(_body: dict | None = None) -> dict:
    return {"ok": True, "connected": False, "adapter": "none",
            "schema": "ascent.vrx_runtime.v1",
            "reason": ("The VRX runtime adapter is part of the Ascent Control host and "
                       "is not vendored into the standalone Mapster widget.")}


def vrx_runtime_connect(_body: dict | None = None) -> dict:
    raise _receiver_required("Connecting to the VRX runtime")


def vrx_runtime_disconnect(_body: dict | None = None) -> dict:
    return {"ok": True, "connected": False,
            "note": "No standalone VRX runtime adapter to disconnect."}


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
