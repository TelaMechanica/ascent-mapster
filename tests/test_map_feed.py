"""Aircraft map feed engine (own-ship position -> engine).

STUB. caddx_map_feed is vendored (host/caddx_map_feed.py). The behavioural tests
for the feed loop are not ported in this pass -- the feed engine is wired to a
live host/widget_server.py route (/api/maps/aircraft/feed-engine*) in the deferred
route-wiring phase, and its tests come with that work.
"""
import pathlib
import sys

HOST = pathlib.Path(__file__).resolve().parents[1] / "host"
sys.path.insert(0, str(HOST))

import caddx_map_feed  # noqa: E402


def test_module_imports():
    assert caddx_map_feed is not None


# TODO (deferred): port feed-engine tests -- start/stop lifecycle, interval
# validation, a position sample is forwarded to the engine exactly once, and a
# stale/absent own-ship source is diagnosed rather than silently emitting zeros.
