"""MGRS <-> lat/lon host conversion.

STUB. caddx_mgrs is vendored (host/caddx_mgrs.py) but its behavioural test suite
is not ported in this pass. One smoke import is asserted so the module stays
importable; the full round-trip / precision / rejection tests are a TODO.
"""
import pathlib
import sys

HOST = pathlib.Path(__file__).resolve().parents[1] / "host"
sys.path.insert(0, str(HOST))

import caddx_mgrs  # noqa: E402


def test_module_imports():
    assert caddx_mgrs is not None


# TODO (deferred): port the MGRS conversion tests -- a decimal lat/lon round-trips
# to an MGRS string and back within grid precision, malformed grid references are
# rejected, and the "exactly one MGRS implementation" invariant from the AC+ CoT
# suite (test_cot_parsing deferred set) is asserted here against host/caddx_mgrs.py.
