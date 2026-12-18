"""Max panel service adapter for Mapster's four managed SQLite slots.

Run these blocking calls on a worker. The panel caller owns confirmation and
passes the original slot and token once. Refresh after any uncertain result.
"""

import json
import re
import socket
import time


_ADDRESS = '192.168.3.102'
_SLOTS = {
    '0': '/opt/ascent/maps/map_a.sqlite',
    '1': '/opt/ascent/maps/map_b.sqlite',
    '2': '/usrdata/record/ascent/mapster/map_a.sqlite',
    '3': '/usrdata/record/ascent/mapster/map_b.sqlite',
}


class MapError(Exception):
    def __init__(self, code):
        self.code = code
        super().__init__(code)


def _request(cmd, timeout, **fields):
    """Use the Max bridge on this receiver only. One request per connection."""
    deadline = time.monotonic() + timeout
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.settimeout(timeout)
            sock.bind((_ADDRESS, 0))
            sock.connect((_ADDRESS, 50140))
            data = json.dumps(dict(cmd=cmd, **fields), separators=(',', ':'))
            sock.sendall(data.encode('ascii') + b'\n')
            data = bytearray()
            while b'\n' not in data:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError
                sock.settimeout(remaining)
                chunk = sock.recv(8193 - len(data))
                if not chunk or len(data) + len(chunk) > 8192:
                    raise ValueError
                data.extend(chunk)
        reply = json.loads(data)
        if not isinstance(reply, dict) or reply.get('cmd', cmd) != cmd:
            raise ValueError
        if reply.get('ok') is not True:
            code = reply.get('error')
            if isinstance(code, str) and re.fullmatch('[A-Z][A-Z0-9_]{2,63}', code):
                raise MapError(code)
            raise ValueError
        if cmd != 'list_maps' and reply.get('cmd') != cmd:
            raise ValueError
        return reply
    except (OSError, ValueError, RecursionError) as exc:
        code = 'MAP_SELECTION_UNCONFIRMED' if cmd == 'select_map' else 'MAP_BRIDGE_UNAVAILABLE'
        raise MapError(code) from exc


def _identity(slot, token):
    return (isinstance(slot, str) and slot in _SLOTS and isinstance(token, str)
            and re.fullmatch('[0-9-]{1,191}', token))


def _catalog():
    doc = _request('list_maps', 4)
    maps, stores = doc.get('maps'), doc.get('stores')
    if (type(doc.get('catalog_schema')) is not int or doc['catalog_schema'] != 1
            or not isinstance(maps, list) or len(maps) > 4
            or not isinstance(stores, list) or len(stores) > 2
            or not all(isinstance(row, dict) for row in maps + stores)
            or type(doc.get('scan_complete')) is not bool):
        raise MapError('MAP_CATALOG_UNAVAILABLE')
    seen = set()
    for row in maps:
        slot = row.get('id')
        if (not _identity(slot, row.get('token')) or slot in seen
                or row.get('path') != _SLOTS[slot]
                or row.get('store') != ('sd' if slot in ('2', '3') else 'internal')
                or not isinstance(row.get('name'), str) or not row['name']
                or type(row.get('selectable')) is not bool
                or (row['selectable'] and row.get('projection') not in ('EPSG:3857', 'EPSG:4326'))):
            raise MapError('MAP_CATALOG_UNAVAILABLE')
        seen.add(slot)
    return doc


def _status(timeout=4):
    doc = _request('get_map_status', timeout)
    # An old status file can still say ACTIVE after the engine has exited.
    # The bridge checks the publishing process and monotonic age in zoom.
    zoom = doc.get('zoom')
    if (not isinstance(zoom, dict) or zoom.get('observed') is not True
            or type(zoom.get('publisher_pid')) is not int or zoom['publisher_pid'] <= 0
            or doc.get('renderer') not in ('ACTIVE', 'IDLE')
            or type(doc.get('map_file_missing')) is not bool
            or not isinstance(doc.get('last_dataset_error'), str)
            or any(type(doc.get(k)) is not int or doc[k] < 0
                   for k in ('dataset_generation', 'dataset_failures'))):
        raise MapError('MAP_STATUS_UNAVAILABLE')
    return doc


def _active(status, row):
    return (row['selectable'] and status['renderer'] == 'ACTIVE'
            and not status['map_file_missing'] and not status['last_dataset_error']
            and status.get('active_map_path') == row['path']
            and status.get('active_projection') == row['projection']
            and isinstance(status.get('active_map_name'), str) and bool(status['active_map_name']))


def _snapshot(catalog, status):
    maps = [dict(id=r['id'], token=r['token'], name=r['name'], storage=r['store'],
                 selectable=r['selectable'], active=_active(status, r)) for r in catalog['maps']]
    slot = next((r['id'] for r in maps if r['active']), None)
    return dict(active=status['active_map_name'] if slot is not None else None,
                active_id=slot, maps=maps, stores=catalog['stores'],
                scan_complete=catalog['scan_complete'])


class PanelMaps:
    def snapshot(self):
        """Return the renderer name separately from SQLite metadata names."""
        return _snapshot(_catalog(), _status())

    def select(self, slot_id, token):
        """Recheck the observed file, issue at most one selection and verify activation."""
        if not _identity(slot_id, token):
            raise MapError('MAP_SELECTION_INVALID')
        before = _status()
        catalog = _catalog()
        row = next((r for r in catalog['maps'] if r['id'] == slot_id), None)
        if not row or not row['selectable'] or row['token'] != token:
            raise MapError('MAP_CHANGED_OR_UNREADABLE')
        if _active(before, row):
            return _snapshot(catalog, before)

        ack = _request('select_map', 10, id=slot_id, token=token)
        if (ack.get('selected_path') != row['path'] or ack.get('name') != row['name']
                or ack.get('projection') != row['projection']):
            raise MapError('MAP_ACTIVATION_MISMATCH')

        deadline = time.monotonic() + 60
        observed = False
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                current = _status(min(4, remaining))
            except MapError as exc:
                if exc.code not in ('MAP_STATUS_UNAVAILABLE', 'MAP_BRIDGE_UNAVAILABLE'):
                    raise
            else:
                observed = True
                if current['zoom']['publisher_pid'] != before['zoom']['publisher_pid']:
                    raise MapError('MAP_ENGINE_CHANGED')
                if current['dataset_failures'] > before['dataset_failures']:
                    raise MapError('MAPSTER_DATASET_REJECTED')
                if (current['dataset_generation'] > before['dataset_generation']
                        and current['renderer'] == 'ACTIVE'):
                    if not _active(current, row) or current.get('active_map_name') != row['name']:
                        raise MapError('MAP_ACTIVATION_MISMATCH')
                    final = _snapshot(_catalog(), current)
                    if not any(r['active'] and r['token'] == token and r['id'] == slot_id
                               for r in final['maps']):
                        raise MapError('MAP_CHANGED_OR_UNREADABLE')
                    return final
            time.sleep(0.5)
        raise MapError('MAPSTER_DATASET_ACTIVATION_TIMEOUT' if observed
                       else 'MAPSTER_DATASET_ACTIVATION_UNOBSERVED')
