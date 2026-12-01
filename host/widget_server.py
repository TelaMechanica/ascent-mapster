"""Serve ASCENT Mapster on local loopback.

Stands up the loopback HTTP server, serves the widget/ assets, and dispatches the
map / CoT / RC-zoom / VRX-runtime route surface to the handlers in map_service.py
-- which are lifted from the AC/AC+ backend (runtime/dev_harness.py) and run from
the vendored host modules. Host-local capabilities (tile build/estimate/preview,
the package library and import, the CoT multicast listener, the package HTTP
server, the manual deploy plan, MGRS) work for real; receiver-dependent ones
answer with an honest RECEIVER_REQUIRED rather than faking a device.

Structure mirrors the standalone Tracker monitor: a ThreadingHTTPServer bound to
127.0.0.1, static asset serving, and Origin/Host-guarded POST. The /api/... path
prefixes match the desktop so the ported renderMaps() UI needs no change.
"""
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import sys
from threading import Event, Thread
from urllib.parse import urlparse, parse_qs

# Vendored host modules and the handler layer sit next to this file.
sys.path.insert(0, str(Path(__file__).resolve().parent))

import map_service as ms  # noqa: E402
import caddx_map_tiles as maptiles  # noqa: E402
import caddx_mgrs  # noqa: E402
import caddx_rc_actions as rcact  # noqa: E402

WIDGET_ID = 'mapster'
WIDGET_VERSION = '0.1.0'
ASSET_ROOT = Path(__file__).resolve().parents[1] / 'widget'
MAX_HTTP_BODY = 256 * 1024

# Static assets served from widget/. Leaflet is vendored (no CDN on the bench).
ASSETS = {
    '/': ('index.html', 'text/html'),
    '/index.html': ('index.html', 'text/html'),
    '/mapster.css': ('mapster.css', 'text/css'),
    '/mapster.js': ('mapster.js', 'text/javascript'),
    '/vendor/leaflet/leaflet.css': ('vendor/leaflet/leaflet.css', 'text/css'),
    '/vendor/leaflet/leaflet.js': ('vendor/leaflet/leaflet.js', 'text/javascript'),
}

# Codes that mean "busy / already exists", answered 409 rather than 400.
_CONFLICT_CODES = {
    'BUILD_IN_PROGRESS', 'DEPLOY_IN_PROGRESS', 'COMPOSITE_EXISTS',
    'PACKAGE_STILL_BUILDING', 'WIDGET_OPERATION_ACTIVE', 'RECEIVER_REQUIRED',
}


def _maps_document(q):
    return ms.maps_document(host_only=q.get('host_only') == ['1'])


# GET route -> callable taking the parsed query dict (or ignoring it).
GET_HANDLERS = {
    '/api/maps': _maps_document,
    '/api/maps/storage': lambda q: ms.map_storage_document(),
    '/api/maps/build/state': lambda q: {'ok': True, 'build': ms.MAP_BUILD.state()},
    '/api/maps/deploy': lambda q: ms.map_deploy_state(),
    '/api/maps/software': lambda q: ms.map_engine_status(),
    '/api/maps/deploy/server': lambda q: ms.map_server_state(),
    '/api/cot': lambda q: ms.cot_state(),
    '/api/cot/interfaces': lambda q: ms.cot_interfaces(),
    '/api/cot/receiver': lambda q: ms.cot_receiver_state(),
    '/api/rc-zoom': lambda q: ms.rc_zoom_state(),
    '/api/vrx-runtime': lambda q: ms.vrx_runtime_document(),
}

# POST route -> callable taking the parsed JSON body dict.
POST_HANDLERS = {
    '/api/maps/estimate': ms.maps_estimate,
    '/api/maps/build': ms.maps_build,
    '/api/maps/delete': ms.maps_delete,
    '/api/maps/resolve-point': ms.resolve_point,
    '/api/maps/verify': ms.maps_verify,
    '/api/maps/deploy-plan': ms.map_deploy_plan,
    '/api/maps/deploy': ms.map_deploy,
    '/api/maps/select-stored': ms.map_select_stored,
    '/api/maps/deploy/resume': ms.map_deploy_resume,
    '/api/maps/clear': ms.map_clear,
    '/api/maps/software/unload': ms.map_engine_unload,
    '/api/maps/show-overlay': ms.map_show_overlay,
    '/api/maps/vrx-status': ms.map_vrx_status_read,
    '/api/maps/clear-cot': ms.maps_clear_cot,
    '/api/maps/deploy/state': lambda b: ms.map_deploy_state(),
    '/api/maps/deploy/server/start': ms.map_server_start,
    '/api/maps/deploy/server/stop': lambda b: ms.map_server_stop(),
    '/api/maps/import': ms.maps_import,
    '/api/maps/import-legacy': ms.maps_import_legacy,
    '/api/maps/import/browse': ms.maps_import_browse,
    '/api/maps/import-overlay': ms.maps_import_overlay,
    '/api/maps/grg/preview': ms.maps_grg_preview,
    '/api/maps/grg/flatten': ms.maps_grg_flatten,
    '/api/maps/import-overlay/browse': ms.maps_import_overlay_browse,
    '/api/maps/aircraft/feed-engine': ms.maps_feed_engine,
    '/api/maps/aircraft/feed-engine/start': lambda b: ms.MAP_FEEDER.start((b or {}).get('interval')),
    '/api/maps/aircraft/feed-engine/stop': lambda b: ms.MAP_FEEDER.stop(),
    '/api/maps/cancel': lambda b: ms.MAP_BUILD.cancel(),
    '/api/cot/start': ms.cot_start,
    '/api/cot/stop': lambda b: ms.cot_stop(),
    '/api/rc-zoom': ms.rc_zoom_action,
    '/api/vrx-runtime/connect': ms.vrx_runtime_connect,
    '/api/vrx-runtime/disconnect': lambda b: ms.vrx_runtime_disconnect(),
    '/api/vrx-runtime/probe': lambda b: ms.vrx_runtime_document(),
}

# The declared route surface is DERIVED from the handler tables, so a route cannot
# be added to one and forgotten in the other (the dev_harness lesson). '/api/maps/tile'
# is a GET served as a binary image and is added explicitly.
ROUTE_TABLE = {
    'GET': tuple(GET_HANDLERS) + ('/api/maps/tile',),
    'POST': tuple(POST_HANDLERS),
}


def _error_status(exc) -> tuple[int, dict]:
    code = getattr(exc, 'code', type(exc).__name__)
    if isinstance(exc, ms.ReceiverRequired):
        status = 409
    elif isinstance(exc, ms.vrxrt.VrxRuntimeError):
        # A configured-but-unreachable receiver is a client-actionable condition, not
        # a server fault: report it honestly as 409 (busy/unreachable) or 400.
        status = 409 if code in _CONFLICT_CODES or 'UNREACHABLE' in str(code) \
            or 'TIMEOUT' in str(code) or 'BINDING' in str(code) else 400
    elif isinstance(exc, (maptiles.MapTileError, caddx_mgrs.MgrsError, rcact.RcActionError)):
        status = 409 if code in _CONFLICT_CODES else 400
    elif isinstance(exc, (ValueError, OSError)):
        status, code = 400, 'LISTEN_FAILED'
    else:
        status = 500
        code = 'MAPS_FAILED'
    return status, {'ok': False, 'error': code,
                    'message': ms.sanitize_error(str(exc)),
                    'evidence': getattr(exc, 'evidence', {})}


class MapsterHandler(BaseHTTPRequestHandler):
    def _authority(self):
        return f'127.0.0.1:{self.server.server_port}'

    def _send(self, data, content_type, status=200, extra_headers=None):
        self.send_response(status)
        self.send_header('Content-Type', content_type + ('; charset=utf-8'
                         if content_type.startswith(('text/', 'application/json')) else ''))
        self.send_header('Content-Length', str(len(data)))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header(
            'Content-Security-Policy',
            "default-src 'none'; script-src 'self'; style-src 'self'; "
            "img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'")
        for k, v in (extra_headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if data:
            self.wfile.write(data)

    def _json(self, obj, status=200):
        self._send(json.dumps(obj).encode(), 'application/json', status)

    def _read_json_body(self) -> dict:
        try:
            n = int(self.headers.get('Content-Length', '0'))
        except ValueError:
            raise ValueError('invalid Content-Length')
        if n < 0 or n > MAX_HTTP_BODY:
            raise ValueError('request body too large')
        if n == 0:
            return {}
        obj = json.loads(self.rfile.read(n).decode('utf-8'))
        if not isinstance(obj, dict):
            raise ValueError('JSON body must be an object')
        return obj

    def _serve_tile(self, q):
        try:
            name = (q.get('source') or [''])[0]
            z = int((q.get('z') or ['0'])[0])
            x = int((q.get('x') or ['0'])[0])
            y = int((q.get('y') or ['0'])[0])
        except ValueError:
            self._json({'ok': False, 'error': 'BAD_TILE_REQUEST'}, 400)
            return
        try:
            data = ms.map_preview_tile(name, z, x, y)
        except maptiles.MapTileError as e:
            # A provider hole is normal; a bad request is not. Both answer with no
            # body so the map shows a gap rather than an alert.
            self.send_response(502 if e.code == 'TILE_FETCH_FAILED' else 400)
            self.send_header('Content-Length', '0')
            self.send_header('X-Tile-Error', e.code)
            self.end_headers()
            return
        if data is None:
            self.send_response(204)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        self.send_response(200)
        self.send_header('Content-Type', ms.image_content_type(data))
        self.send_header('Cache-Control', 'private, max-age=3600')
        self.send_header('X-Content-Type-Options', 'nosniff')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.headers.get('Host') != self._authority():
            self.send_error(400)
            return
        parsed = urlparse(self.path)
        p = parsed.path
        if p == '/status':
            self._json({'state': 'ok', 'id': WIDGET_ID, 'version': WIDGET_VERSION,
                        'cot': ms.cot_state().get('running'),
                        'build': ms.MAP_BUILD.state().get('running'),
                        'map_server': ms.MAP_SERVER.running})
            return
        if p in ASSETS:
            name, content_type = ASSETS[p]
            try:
                data = (ASSET_ROOT / name).read_bytes()
            except OSError:
                self.send_error(404)
                return
            self._send(data, content_type)
            return
        if p == '/api/maps/tile':
            self._serve_tile(parse_qs(parsed.query))
            return
        handler = GET_HANDLERS.get(p)
        if handler is None:
            self.send_error(404)
            return
        try:
            self._json(handler(parse_qs(parsed.query)))
        except Exception as exc:  # noqa: BLE001
            status, body = _error_status(exc)
            self._json(body, status)

    def do_POST(self):
        # Same-origin, loopback authority only (Tracker's guard).
        authority = self._authority()
        if (self.headers.get('Host') != authority
                or self.headers.get('Origin') != f'http://{authority}'):
            self.send_error(403)
            return
        handler = POST_HANDLERS.get(urlparse(self.path).path)
        if handler is None:
            self.send_error(404)
            return
        try:
            body = self._read_json_body()
        except (ValueError, OSError):
            self._json({'ok': False, 'error': 'BAD_REQUEST'}, 400)
            return
        try:
            self._json(handler(body))
        except Exception as exc:  # noqa: BLE001
            status, resp = _error_status(exc)
            self._json(resp, status)

    def log_message(self, _format, *_args):
        pass


def main():
    parser = argparse.ArgumentParser(description='ASCENT Mapster loopback monitor')
    parser.add_argument('--port', type=int, default=0)
    parser.add_argument('--parent-pipe', action='store_true',
                        help='Stop accepting requests when the parent closes stdin')
    # One configured receiver (the standalone equivalent of AC+'s selected device).
    # With none given, receiver operations fail closed with an honest RECEIVER_REQUIRED.
    parser.add_argument('--receiver',
                        help='Receiver IP/host: map datasets deploy to it over the '
                             'runtime bridge; software/storage reads use SSH')
    parser.add_argument('--vrx-port', type=int, default=ms.vrxrt.DEFAULT_PORT,
                        help='ascent_runtime_bridge TCP port on the receiver')
    parser.add_argument('--source-ip',
                        help="This PC's address on the receiver network (the socket "
                             'bind). Auto-detected by routing when omitted')
    parser.add_argument('--ssh-user', default='root')
    parser.add_argument('--ssh-port', type=int, default=22)
    parser.add_argument('--ssh-key',
                        help='Managed Ed25519 private key for Service Mode SSH '
                             '(needed for the storage read and the overlay show-flag)')
    parser.add_argument('--ssh', default='ssh')
    args = parser.parse_args()
    ms.configure_receiver(args.receiver, vrx_port=args.vrx_port,
                          source_ip=args.source_ip, ssh_user=args.ssh_user,
                          ssh_port=args.ssh_port, ssh_key=args.ssh_key, ssh=args.ssh)
    closing = Event()
    with ThreadingHTTPServer(('127.0.0.1', args.port), MapsterHandler) as server:
        if args.parent_pipe:
            def watch_parent():
                while sys.stdin.buffer.read(1):
                    pass
                closing.set()
                server.shutdown()
            Thread(target=watch_parent, daemon=True).start()
        print(f'http://127.0.0.1:{server.server_port}/', flush=True)
        try:
            server.serve_forever()
        finally:
            closing.set()


if __name__ == '__main__':
    main()
