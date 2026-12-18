"""Simulate the Max bridge on the socket boundary. No desktop or hardware."""

import json
from pathlib import Path
import sys
from types import SimpleNamespace

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'receiver'))
import panel_mapster as panel  # noqa: E402


INTERNAL = dict(id='0', store='internal', path='/opt/ascent/maps/map_a.sqlite',
                name='West', projection='EPSG:3857', token='2-11-4096-100-0-100-0',
                selectable=True, active=False)
CARD = dict(id='3', store='sd', path='/usrdata/record/ascent/mapster/map_b.sqlite',
            name='East', projection='EPSG:4326', token='7-41-8192-200-0-200-0',
            selectable=True, active=True)


def catalog(*rows, complete=True):
    return dict(ok=True, catalog_schema=1, scan_complete=complete, maps=rows,
                stores=[dict(is_sd=False, free_bytes=8192), dict(is_sd=True, free_bytes=0)])


def status(row=INTERNAL, generation=3, **changes):
    return dict(ok=True, cmd='get_map_status', renderer='ACTIVE', active_map_path=row['path'],
                active_map_name=row['name'], active_projection=row['projection'],
                dataset_generation=generation, dataset_failures=2, map_file_missing=False,
                last_dataset_error='', zoom=dict(observed=True, publisher_pid=30)) | changes


ACK = dict(ok=True, cmd='select_map', selected_path=CARD['path'], projection=CARD['projection'],
           name=CARD['name'], activation_pending=True)


@pytest.fixture
def bridge(monkeypatch):
    replies, calls = [], []

    class Stream:
        def __enter__(self):
            return self

        def __exit__(self, *args):
            pass

        def bind(self, address):
            assert address == ('192.168.3.102', 0)

        def connect(self, address):
            assert address == ('192.168.3.102', 50140)

        def settimeout(self, timeout):
            assert 0 < timeout <= 10

        def sendall(self, data):
            assert data.endswith(b'\n')
            calls.append(json.loads(data))
            reply = replies.pop(0)
            self.data = reply if isinstance(reply, bytes) else json.dumps(reply).encode() + b'\n'

        def recv(self, size):
            size = min(100, size)
            chunk, self.data = self.data[:size], self.data[size:]
            return chunk

    clock = SimpleNamespace(now=0)

    def advance(seconds):
        clock.now += seconds

    clock.sleep = advance
    clock.monotonic = lambda: clock.now
    monkeypatch.setattr(panel, 'time', clock)
    monkeypatch.setattr(panel, 'socket', SimpleNamespace(
        AF_INET=2, SOCK_STREAM=1, socket=lambda *_: Stream()))
    return SimpleNamespace(calls=calls, replies=replies, clock=clock)


def test_renderer_determines_active_even_with_full_sd_or_different_metadata_name(bridge):
    bridge.replies.extend([catalog(INTERNAL, CARD), status(active_map_name='Local package')])
    doc = panel.PanelMaps().snapshot()
    assert doc['active'] == 'Local package' and doc['active_id'] == '0'
    assert [(r['storage'], r['active'], r['selectable']) for r in doc['maps']] == [
        ('internal', True, True), ('sd', False, True)]
    assert doc['stores'][1]['free_bytes'] == 0 and doc['scan_complete']
    assert bridge.calls == [dict(cmd='list_maps'), dict(cmd='get_map_status')]


def test_missing_file_incomplete_scan_and_unreadable_slot(bridge):
    bridge.replies.extend([catalog(dict(CARD, selectable=False, projection=''), complete=False),
                           status(map_file_missing=True)])
    doc = panel.PanelMaps().snapshot()
    assert not doc['scan_complete'] and doc['active'] is doc['active_id'] is None
    assert not doc['maps'][0]['selectable']


def test_select_once_wait_for_renderer_then_recheck_card(bridge):
    bridge.replies.extend([status(), catalog(INTERNAL, CARD), ACK, b'', status(),
                           status(CARD, 4, renderer='IDLE'), status(CARD, 4), catalog(INTERNAL, CARD)])
    doc = panel.PanelMaps().select('3', CARD['token'])
    assert doc['active'] == 'East' and doc['active_id'] == '3'
    assert [r for r in bridge.calls if r['cmd'] == 'select_map'] == [
        dict(cmd='select_map', id='3', token=CARD['token'])]
    assert not bridge.replies


def test_already_active_no_write(bridge):
    bridge.replies.extend([status(), catalog(INTERNAL)])
    assert panel.PanelMaps().select('0', INTERNAL['token'])['active_id'] == '0'
    assert len(bridge.calls) == 2


@pytest.mark.parametrize('rows', [
    [], [dict(CARD, token='2-3')], [dict(CARD, selectable=False)], [CARD, CARD],
    [dict(CARD, path=INTERNAL['path'])], [dict(CARD, store='internal')],
    [dict(CARD, projection='unknown')],
])
def test_refuse_stale_or_unreadable_before_write(bridge, rows):
    bridge.replies.extend([status(), catalog(*rows)])
    with pytest.raises(panel.MapError):
        panel.PanelMaps().select('3', CARD['token'])
    assert len(bridge.calls) == 2


@pytest.mark.parametrize('slot,token', [('4', '1'), ('0', '/tmp/path'), (0, '1'), ('2', '1'*192)])
def test_only_slot_and_token_accepted(bridge, slot, token):
    with pytest.raises(panel.MapError, match='MAP_SELECTION_INVALID'):
        panel.PanelMaps().select(slot, token)
    assert not bridge.calls


@pytest.mark.parametrize('reply', [b'', b'invalid\n', b'x'*8193, status(zoom={'observed': False}),
                                   status(dataset_generation=True), status(zoom=None)])
def test_unavailable_or_stale_status_blocks_selection(bridge, reply):
    bridge.replies.append(reply)
    with pytest.raises(panel.MapError):
        panel.PanelMaps().select('3', CARD['token'])
    assert len(bridge.calls) == 1


@pytest.mark.parametrize('replies,code', [
    ([b''], 'MAP_SELECTION_UNCONFIRMED'),
    ([dict(ok=False, error='MAPSTER_UNLOADED')], 'MAPSTER_UNLOADED'),
    ([dict(ACK, selected_path=INTERNAL['path'])], 'MAP_ACTIVATION_MISMATCH'),
    ([ACK, status(CARD, 4, active_map_name='Other')], 'MAP_ACTIVATION_MISMATCH'),
    ([ACK, status(CARD, 4, active_projection='EPSG:3857')], 'MAP_ACTIVATION_MISMATCH'),
    ([ACK, status(CARD, 4, map_file_missing=True)], 'MAP_ACTIVATION_MISMATCH'),
    ([ACK, status(CARD, 4, dataset_failures=3)], 'MAPSTER_DATASET_REJECTED'),
    ([ACK, status(CARD, 4, zoom=dict(observed=True, publisher_pid=31))], 'MAP_ENGINE_CHANGED'),
    ([ACK, status(CARD, 4), catalog(dict(CARD, token='1-2'))], 'MAP_CHANGED_OR_UNREADABLE'),
    ([ACK] + [status(CARD)] * 120, 'MAPSTER_DATASET_ACTIVATION_TIMEOUT'),
    ([ACK] + [b''] * 120, 'MAPSTER_DATASET_ACTIVATION_UNOBSERVED'),
])
def test_never_replay_or_claim_unverified_activation(bridge, replies, code):
    bridge.replies.extend([status(), catalog(CARD), *replies])
    with pytest.raises(panel.MapError) as error:
        panel.PanelMaps().select('3', CARD['token'])
    assert error.value.code == code
    assert sum(r['cmd'] == 'select_map' for r in bridge.calls) == 1
