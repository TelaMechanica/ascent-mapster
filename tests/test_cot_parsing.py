"""
CoT situational-awareness reception.

The tool joins the ATAK SA multicast group (default 239.2.3.1:6969) and plots whoever
is transmitting, so an operator can see live players while choosing a map area.

The assertions that matter here are the refusals. A position that is drawn wrong on a
planning map is worse than a position that is absent, so every path that cannot
produce a trustworthy coordinate must drop the event and say why.
"""
import socket
import sys
import time
import pathlib

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "runtime"))

import caddx_cot as cot  # noqa: E402


def event(uid="fixture-handset-1", callsign="RAVEN01", lat=40.0150, lon=-105.2705,
          typ="a-f-G-U-C", team="Cyan", stale="2036-01-01T00:00:00Z", extra=""):
    return (f'<event version="2.0" uid="{uid}" type="{typ}" how="m-g" '
            f'time="2026-09-22T17:00:00Z" start="2026-09-22T17:00:00Z" stale="{stale}">'
            f'<point lat="{lat}" lon="{lon}" hae="1600" ce="9.5" le="9999999"/>'
            f'<detail><contact callsign="{callsign}"/>'
            f'<__group name="{team}" role="Team Member"/>'
            f'<takv platform="ATAK-CIV"/><status battery="87"/>{extra}</detail></event>').encode()


# --------------------------------------------------------------------------- #
# Parsing
# --------------------------------------------------------------------------- #

def test_a_position_report_is_parsed():
    e = cot.parse_cot(event())
    assert e["uid"] == "fixture-handset-1"
    assert e["callsign"] == "RAVEN01"
    assert e["lat"] == pytest.approx(40.0150)
    assert e["lon"] == pytest.approx(-105.2705)
    assert e["affiliation"] == "FRIEND"
    assert e["team"] == "Cyan"
    assert e["platform"] == "ATAK-CIV"


@pytest.mark.parametrize("code,affil", [
    ("a-f-G-U-C", "FRIEND"), ("a-h-G", "HOSTILE"), ("a-n-A-C-F", "NEUTRAL"),
    ("a-u-G", "UNKNOWN"), ("a-s-G", "SUSPECT"),
])
def test_affiliation_comes_from_the_cot_type(code, affil):
    assert cot.parse_cot(event(typ=code))["affiliation"] == affil


def test_callsign_falls_back_to_uid_rather_than_blank():
    e = cot.parse_cot(event().replace(b'<contact callsign="RAVEN01"/>', b""))
    assert e["callsign"] == "fixture-handset-1"


def test_unknown_circular_error_is_not_reported_as_9999999_metres():
    e = cot.parse_cot(event().replace(b'ce="9.5"', b'ce="9999999.0"'))
    assert e["ce"] is None


@pytest.mark.parametrize("payload,code", [
    (b"", "COT_EMPTY"),
    (b"not xml", "COT_MALFORMED"),
    (b"<other/>", "COT_NOT_EVENT"),
    (b'<event uid=""><point lat="1" lon="2"/></event>', "COT_NO_UID"),
    (b'<event uid="x"/>', "COT_NO_POINT"),
    (b'<event uid="x"><point lat="abc" lon="2"/></event>', "COT_BAD_POINT"),
    (b'<event uid="x"><point lon="2"/></event>', "COT_BAD_POINT"),
    (b'<event uid="x"><point lat="91" lon="2"/></event>', "COT_POINT_OUT_OF_RANGE"),
    (b'<event uid="x"><point lat="1" lon="181"/></event>', "COT_POINT_OUT_OF_RANGE"),
])
def test_an_untrustworthy_event_is_refused_with_a_code(payload, code):
    with pytest.raises(cot.CotError) as e:
        cot.parse_cot(payload)
    assert e.value.code == code


def test_no_event_is_ever_placed_at_zero_zero():
    """A missing field must drop the player, never default the coordinate."""
    for bad in [b'<event uid="x"/>',
                b'<event uid="x"><point lon="2"/></event>',
                b'<event uid="x"><point lat="" lon=""/></event>']:
        with pytest.raises(cot.CotError):
            cot.parse_cot(bad)


def test_a_dtd_is_refused_before_it_reaches_the_xml_parser():
    """
    The payload comes from a multicast group anyone on the LAN can send to, and
    ElementTree is documented as vulnerable to entity expansion. A CoT event carries
    no DTD, so refusing one costs nothing.
    """
    bomb = (b'<!DOCTYPE lolz [<!ENTITY lol "lol">'
            b'<!ENTITY lol2 "&lol;&lol;&lol;&lol;">]>'
            b'<event uid="x"><point lat="1" lon="2"/></event>')
    with pytest.raises(cot.CotError) as e:
        cot.parse_cot(bomb)
    assert e.value.code == "COT_DTD_REFUSED"


def test_an_oversized_datagram_is_refused():
    with pytest.raises(cot.CotError) as e:
        cot.parse_cot(b"<event/>" + b"A" * cot.MAX_PARSE_BYTES)
    assert e.value.code == "COT_TOO_LARGE"


def test_tak_protobuf_is_detected_and_never_guessed_at():
    """
    Decoding it would mean guessing protobuf field numbers without the schema, and a
    guessed field number yields a plausible WRONG coordinate. It is counted and
    reported instead.
    """
    assert cot.looks_like_takproto(b"\xbf\x01\xbf\x08\x01")
    with pytest.raises(cot.CotError) as e:
        cot.parse_cot(b"\xbf\x01\xbf\x08\x01")
    assert e.value.code == "COT_TAKPROTO"


# --------------------------------------------------------------------------- #
# The player table
# --------------------------------------------------------------------------- #

def test_players_are_keyed_by_uid_not_callsign():
    """A callsign is operator-chosen, not unique, and changes mid-session."""
    t = cot.CotTracker()
    t.offer(event(uid="A", callsign="RAVEN01"))
    t.offer(event(uid="B", callsign="RAVEN01", lat=41.0))
    assert len(t.players()) == 2


def test_a_moving_player_updates_in_place():
    t = cot.CotTracker()
    t.offer(event(uid="A", lat=40.0))
    t.offer(event(uid="A", lat=41.0))
    ps = t.players()
    assert len(ps) == 1 and ps[0]["lat"] == pytest.approx(41.0)


def test_a_stale_player_is_dropped_not_shown_at_an_old_position():
    t = cot.CotTracker(grace_seconds=5.0)
    now = time.time()
    t.offer(event(uid="A", stale="2020-01-01T00:00:00Z"), now=now)
    assert t.players(now=now) == []


def test_a_player_survives_one_missed_report():
    """Grace exists so a player does not flicker off the map."""
    t = cot.CotTracker(grace_seconds=30.0)
    now = time.time()
    t.offer(event(uid="A", stale="2020-01-01T00:00:00Z"), now=now)
    assert len(t.players(now=now + 10)) == 0        # stale is long past
    t2 = cot.CotTracker(grace_seconds=30.0)
    t2.offer(event(uid="A"), now=now)               # stale far in the future
    assert len(t2.players(now=now + 10)) == 1


def test_counters_separate_protobuf_from_junk():
    t = cot.CotTracker()
    t.offer(event())
    t.offer(b"\xbf\x01\xbf")
    t.offer(b"garbage")
    # A protobuf datagram that cannot yield a coordinate counts as both takproto
    # (it was one) and refused (it produced no position). COT_TAKPROTO is no longer
    # an error code -- it is a route to the wire decoder.
    assert t.counters["datagrams"] == 3
    assert t.counters["accepted"] == 1
    assert t.counters["takproto"] == 1
    assert t.counters["takproto_decoded"] == 0
    assert t.counters["refused"] == 2
    assert t.counters["errors"] == {"PB_EMPTY": 1, "COT_MALFORMED": 1}


# --------------------------------------------------------------------------- #
# The listener
# --------------------------------------------------------------------------- #













# --------------------------------------------------------------------------- #
# Point resolution -- the GO control's own input
# --------------------------------------------------------------------------- #







# --------------------------------------------------------------------------- #
# Host interface enumeration -- "No routable IPv4 interface found" on a laptop
# with working Wi-Fi
# --------------------------------------------------------------------------- #









# --------------------------------------------------------------------------- #
# Joining every interface, and per-source evidence
#
# Reported from the bench: the listener ran, two Android ATAK devices were on the
# same AP, and nothing appeared. With eleven local IPv4 addresses -- Wi-Fi alone
# carrying two, 10.3.1.252/8 and 192.168.1.126/24 -- picking one is a guess, and a
# join on the wrong one is indistinguishable from a silent mesh.
# --------------------------------------------------------------------------- #











# --------------------------------------------------------------------------- #
# TAK Protocol (protobuf) mesh
#
# From the bench: "listening on 1 interface(s) - 0 player(s), 13 datagram(s)".
# Traffic was arriving, so the network path worked and the encoding was the
# remaining question.
#
# This decoder does NOT guess field numbers. Protobuf's wire format is
# self-describing enough to enumerate every field without a schema, so the position
# is found by what it IS -- a pair of adjacent doubles inside latitude/longitude
# range -- rather than by where a remembered schema says it should be. Ambiguity is
# refused, not resolved by preference.
# --------------------------------------------------------------------------- #

def _v(n):
    out = b""
    while True:
        b = n & 0x7F
        n >>= 7
        out += bytes([b | (0x80 if n else 0)])
        if not n:
            return out


def _f(num, wire):
    return _v((num << 3) | wire)


def takproto(lat=40.0150, lon=-105.2705, uid="fixture-handset-123", callsign="RAVEN01",
             typ="a-f-G-U-C", version=1, detail=None, lat_field=7):
    import struct as _s
    detail = detail if detail is not None else f'<detail><contact callsign="{callsign}"/></detail>'
    inner = (_f(1, 2) + _v(len(typ)) + typ.encode()
             + _f(5, 2) + _v(len(uid)) + uid.encode()
             + _f(lat_field, 1) + _s.pack("<d", lat)
             + _f(lat_field + 1, 1) + _s.pack("<d", lon)
             + _f(12, 2) + _v(len(detail)) + detail.encode())
    return bytes([0xBF]) + _v(version) + bytes([0xBF]) + _f(2, 2) + _v(len(inner)) + inner


def test_a_protobuf_position_is_decoded_from_the_wire():
    e = cot.parse_takproto(takproto())
    assert e["lat"] == pytest.approx(40.0150)
    assert e["lon"] == pytest.approx(-105.2705)
    assert e["uid"] == "fixture-handset-123"
    assert e["callsign"] == "RAVEN01"
    assert e["affiliation"] == "FRIEND"
    assert e["encoding"] == "takproto"
    assert e["decoded_from_wire"] is True


def test_the_decoder_does_not_depend_on_field_numbers():
    """
    The whole point. Move the coordinate to different field numbers and it is still
    found, because it is identified by being a valid coordinate.
    """
    for lat_field in (7, 3, 11):
        e = cot.parse_takproto(takproto(lat_field=lat_field))
        assert e["lat"] == pytest.approx(40.0150)
        assert e["lon"] == pytest.approx(-105.2705)


def test_a_message_with_no_valid_coordinate_is_refused():
    with pytest.raises(cot.CotError) as e:
        cot.parse_takproto(b"\xbf\x01\xbf" + _f(1, 0) + _v(42))
    assert e.value.code == "PB_NO_COORDINATE"


def test_an_ambiguous_coordinate_is_refused_not_chosen():
    """
    Two plausible pairs means the wire cannot say which is the position, and
    choosing would be exactly the guess this decoder exists to avoid.
    """
    import struct as _s
    inner = (_f(3, 1) + _s.pack("<d", 10.0) + _f(4, 1) + _s.pack("<d", 20.0)
             + _f(7, 1) + _s.pack("<d", 40.0) + _f(8, 1) + _s.pack("<d", -105.0))
    dg = bytes([0xBF]) + _v(1) + bytes([0xBF]) + _f(2, 2) + _v(len(inner)) + inner
    with pytest.raises(cot.CotError) as e:
        cot.parse_takproto(dg)
    assert e.value.code == "PB_AMBIGUOUS_COORDINATE"
    assert len(e.value.evidence["candidates"]) == 2


def test_null_island_is_not_a_position():
    """0,0 is what an unset field decodes to, not where anyone is."""
    with pytest.raises(cot.CotError) as e:
        cot.parse_takproto(takproto(lat=0.0, lon=0.0))
    assert e.value.code == "PB_NO_COORDINATE"


@pytest.mark.parametrize("lat,lon", [(91.0, 0.0), (0.0, 181.0), (1e308, 1e308)])
def test_out_of_range_doubles_are_not_coordinates(lat, lon):
    with pytest.raises(cot.CotError) as e:
        cot.parse_takproto(takproto(lat=lat, lon=lon))
    assert e.value.code == "PB_NO_COORDINATE"


def test_a_malformed_header_is_refused():
    for bad in (b"\xbf\x01\x00rest", b"\xbf", b"\xbf\x01\xbf"):
        with pytest.raises(cot.CotError):
            cot.parse_takproto(bad)


def test_protobuf_events_are_marked_so_the_map_can_say_so():
    t = cot.CotTracker()
    t.offer(takproto())
    t.offer(event(uid="XMLONE", callsign="XMLCS"))
    by_cs = {p["callsign"]: p for p in t.players()}
    assert by_cs["RAVEN01"]["encoding"] == "takproto"
    assert by_cs["XMLCS"].get("encoding") in (None, "xml")


def test_the_tracker_counts_decoded_protobuf_separately():
    t = cot.CotTracker()
    t.offer(takproto())                       # decodes
    t.offer(b"\xbf\x01\xbf" + _f(1, 0) + _v(9))   # protobuf, no coordinate
    assert t.counters["takproto"] == 2
    assert t.counters["takproto_decoded"] == 1
    assert t.counters["accepted"] == 1
    assert t.counters["errors"]["PB_NO_COORDINATE"] == 1


# --------------------------------------------------------------------------- #
# Keeping what could not be parsed
# --------------------------------------------------------------------------- #

def test_unparsed_datagrams_are_kept_for_diagnosis():
    """
    A counter says how many failed; it cannot say what they were. Without the bytes,
    "13 datagrams, 0 players" is a dead end.
    """
    t = cot.CotTracker()
    t.offer(b"some unknown protocol")
    t.offer(b"\xbf\x01\xbf" + _f(1, 0) + _v(9))
    assert len(t.unparsed) == 2
    assert t.unparsed[0]["code"] == "COT_MALFORMED"
    assert t.unparsed[0]["hex"]
    assert t.unparsed[0]["text"] == "some unknown protocol"
    assert t.unparsed[1]["code"] == "PB_NO_COORDINATE"


def test_the_unparsed_sample_is_bounded():
    """Diagnostics must not become an unbounded buffer fed by the network."""
    t = cot.CotTracker(unparsed_limit=3)
    for i in range(50):
        t.offer(b"junk %d" % i)
    assert len(t.unparsed) == 3
    assert t.counters["refused"] == 50


def test_a_successful_parse_keeps_nothing():
    t = cot.CotTracker()
    t.offer(event())
    assert t.unparsed == []


def test_reset_clears_the_sample():
    t = cot.CotTracker()
    t.offer(b"junk")
    t.reset()
    assert t.unparsed == []
    assert t.counters["takproto_decoded"] == 0


# --------------------------------------------------------------------------- #
# Decode corroboration
#
# A wire-decoded position passes a range test, which proves the number COULD be a
# coordinate -- not that it IS the coordinate field. That failure is invisible at a
# glance, because a wrong dot looks exactly like a right one.
#
# It is not invisible over time. A real track moves like a person; a wrong field pair
# jitters across continents or never moves at all.
# --------------------------------------------------------------------------- #

def test_a_realistic_track_corroborates_the_decode():
    t = cot.CotTracker()
    base = 1000.0
    for i in range(4):                       # ~1.4 m/s, a walking pace
        t.offer(takproto(lat=40.0150 + i * 0.000013, lon=-105.2705), now=base + i)
    c = t.players(now=base + 4)[0]["corroboration"]
    assert c["verdict"] == "corroborated"
    assert c["reports"] == 4
    assert c["max_speed_ms"] < 10


def test_a_wrong_field_pair_is_caught_by_how_it_moves():
    t = cot.CotTracker()
    base = 1000.0
    for i, (la, lo) in enumerate([(40.0, -105.0), (12.3, 44.1), (-70.2, 160.9)]):
        t.offer(takproto(lat=la, lon=lo), now=base + i)
    c = t.players(now=base + 3)[0]["corroboration"]
    assert c["verdict"] == "suspect"
    assert c["implausible_jumps"] >= 1
    assert "wrong field pair" in c["note"]


def test_too_few_reports_says_so_rather_than_claiming_either_way():
    t = cot.CotTracker()
    t.offer(takproto(), now=1000.0)
    c = t.players(now=1000.0)[0]["corroboration"]
    assert c["verdict"] == "insufficient"
    assert "unproven" in c["note"]


def test_xml_positions_need_no_corroboration():
    """Nothing about an XML position was inferred."""
    t = cot.CotTracker()
    t.offer(event())
    c = t.players()[0]["corroboration"]
    assert c["applies"] is False
    assert c["verdict"] == "not_inferred"


def test_a_message_with_no_identity_is_refused_not_given_a_synthetic_uid():
    """
    Synthesising a uid from the coordinate is actively harmful: the uid then changes
    every time the device moves, so one walking operator becomes a new player on
    every report and the map fills with dots that never expire.
    """
    import struct as _s
    inner = (_f(7, 1) + _s.pack("<d", 40.0) + _f(8, 1) + _s.pack("<d", -105.0))
    dg = bytes([0xBF]) + _v(1) + bytes([0xBF]) + _f(2, 2) + _v(len(inner)) + inner
    with pytest.raises(cot.CotError) as e:
        cot.parse_takproto(dg)
    assert e.value.code == "PB_NO_IDENTITY"


def test_one_moving_device_stays_one_player():
    t = cot.CotTracker()
    base = 1000.0
    for i in range(6):
        t.offer(takproto(lat=40.0 + i * 0.0001, lon=-105.0, uid="fixture-handset-3"),
                now=base + i)
    assert len(t.players(now=base + 6)) == 1


@pytest.mark.parametrize("speed_ms,verdict", [(1.4, "corroborated"), (30.0, "corroborated"),
                                              (5000.0, "suspect")])
def test_the_speed_bound_flags_nonsense_not_fast_vehicles(speed_ms, verdict):
    """Generous on purpose: this must flag decoding artefacts, not aircraft."""
    t = cot.CotTracker()
    base = 1000.0
    step = speed_ms / 111320.0            # degrees of latitude per second
    for i in range(4):
        t.offer(takproto(lat=40.0 + i * step, lon=-105.0), now=base + i)
    assert t.players(now=base + 4)[0]["corroboration"]["verdict"] == verdict
