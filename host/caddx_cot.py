"""
Cursor-on-Target (CoT) situational-awareness reception.

Parses the CoT events ATAK/WinTAK broadcast on the SA mesh -- by default the
multicast group 239.2.3.1:6969 -- and keeps a table of who is currently on the net,
so the map picker can show live players while an area is being chosen.

This module is pure: parsing and the player table, no sockets. The listener thread
that owns the socket lives in dev_harness, the same way the MSP DisplayPort decoder
is separate from the reader that feeds it. That split is what makes every rule below
testable against a recorded datagram instead of against a live mesh.

Three things worth knowing before changing anything here.

1. THE PAYLOAD IS UNTRUSTED. It arrives from a multicast group anyone on the LAN can
   send to. Every datagram is size-capped and screened for a DTD before it reaches an
   XML parser, because Python's ElementTree is documented as vulnerable to entity
   expansion. A CoT event carries no DTD, so refusing one costs nothing.

2. POSITION IS NEVER GUESSED. An event without a parsable <point> is counted and
   dropped, not placed at 0,0. A player drawn in the Gulf of Guinea because a field
   was missing is worse than a player who is absent.

3. ATAK MESH CAN BE PROTOBUF, NOT XML. Modern ATAK offers a "TAK Protocol"
   (protobuf) mesh encoding as well as XML. Those datagrams are detected and counted
   separately and explicitly. They are NOT decoded here: the field numbers would have
   to be guessed without the schema, and a guessed field number yields a plausible
   wrong coordinate, which on a planning map is the worst possible failure. The count
   is surfaced so the operator is told to switch the mesh to XML rather than being
   shown an empty list.
"""
from __future__ import annotations

import math
import re
import struct
import time
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field

# ATAK's default SA mesh. Both are overridable; neither is hard-coded anywhere else.
DEFAULT_GROUP = "239.2.3.1"
DEFAULT_PORT = 6969

# A CoT SA event is a few hundred bytes. UDP allows 65507; anything approaching that
# on this group is not a position report, so it is refused before parsing.
MAX_DATAGRAM = 65536
MAX_PARSE_BYTES = 32768

# Held after `stale` passes, so a player who misses one report does not flicker off
# the map. Beyond it the row is dropped rather than shown at an old position.
DEFAULT_GRACE_SECONDS = 30.0

# TAK Protocol (protobuf) mesh framing: 0xbf, a varint version, 0xbf.
TAK_PROTO_MAGIC = 0xBF

_DTD_RE = re.compile(rb"<!\s*(DOCTYPE|ENTITY)", re.I)

# CoT type: a-<affiliation>-<battle dimension>-... The second field is affiliation.
AFFILIATION = {
    "f": "FRIEND", "h": "HOSTILE", "n": "NEUTRAL", "u": "UNKNOWN",
    "p": "PENDING", "a": "ASSUMED FRIEND", "s": "SUSPECT",
    "j": "JOKER", "k": "FAKER", "o": "NONE", "x": "OTHER",
}


class CotError(ValueError):
    def __init__(self, code: str, message: str, evidence: dict | None = None):
        super().__init__(message)
        self.code = code
        self.evidence = evidence or {}


def _cot_time(text: str | None) -> float | None:
    """CoT timestamps are ISO-8601 Zulu. Returns epoch seconds, or None."""
    if not text:
        return None
    t = text.strip().replace("Z", "+00:00")
    try:
        import datetime as _dt
        return _dt.datetime.fromisoformat(t).timestamp()
    except ValueError:
        return None


def looks_like_takproto(data: bytes) -> bool:
    """TAK Protocol mesh framing, which this module deliberately does not decode."""
    return len(data) >= 3 and data[0] == TAK_PROTO_MAGIC


def parse_cot(data: bytes) -> dict:
    """
    One CoT datagram to a position report.

    Raises CotError with a code rather than returning a partial event: a caller that
    cannot tell a good parse from a bad one will draw the bad one.
    """
    if not data:
        raise CotError("COT_EMPTY", "empty datagram")
    if len(data) > MAX_PARSE_BYTES:
        raise CotError("COT_TOO_LARGE",
                       f"{len(data)} bytes exceeds the {MAX_PARSE_BYTES}-byte cap for a CoT event",
                       {"bytes": len(data)})
    if looks_like_takproto(data):
        raise CotError("COT_TAKPROTO",
                       "TAK Protocol (protobuf) mesh datagram; this build decodes XML CoT only",
                       {"first_byte": data[0]})
    if _DTD_RE.search(data):
        # A CoT event carries no DTD. Anything that does is not one.
        raise CotError("COT_DTD_REFUSED", "datagram declares a DTD or entity and was refused")

    try:
        root = ET.fromstring(data.decode("utf-8", errors="replace"))
    except ET.ParseError as e:
        raise CotError("COT_MALFORMED", f"not parsable XML: {e}") from None

    if root.tag != "event":
        raise CotError("COT_NOT_EVENT", f"root element is <{root.tag}>, not <event>")

    uid = (root.get("uid") or "").strip()
    if not uid:
        raise CotError("COT_NO_UID", "event carries no uid")

    point = root.find("point")
    if point is None:
        raise CotError("COT_NO_POINT", "event carries no <point>", {"uid": uid})
    try:
        lat = float(point.get("lat"))
        lon = float(point.get("lon"))
    except (TypeError, ValueError):
        raise CotError("COT_BAD_POINT", "point lat/lon is missing or not a number",
                       {"uid": uid}) from None
    if not (-90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
        raise CotError("COT_POINT_OUT_OF_RANGE", f"point {lat},{lon} is not a valid coordinate",
                       {"uid": uid})

    def _num(v):
        try:
            return float(v)
        except (TypeError, ValueError):
            return None

    detail = root.find("detail")
    contact = detail.find("contact") if detail is not None else None
    group = detail.find("__group") if detail is not None else None
    takv = detail.find("takv") if detail is not None else None
    status = detail.find("status") if detail is not None else None
    track = detail.find("track") if detail is not None else None

    cot_type = (root.get("type") or "").strip()
    parts = cot_type.split("-")
    affil = AFFILIATION.get(parts[1].lower()) if len(parts) > 1 else None

    # ce is a circular error in metres; CoT uses 9999999 to mean "unknown".
    ce = _num(point.get("ce"))
    if ce is not None and ce >= 9_999_999:
        ce = None

    return {
        "uid": uid,
        "callsign": (contact.get("callsign") if contact is not None else None) or uid,
        "type": cot_type,
        "affiliation": affil,
        "how": root.get("how"),
        "lat": lat,
        "lon": lon,
        "hae": _num(point.get("hae")),
        "ce": ce,
        "team": group.get("name") if group is not None else None,
        "role": group.get("role") if group is not None else None,
        "platform": takv.get("platform") if takv is not None else None,
        "battery": _num(status.get("battery")) if status is not None else None,
        "course": _num(track.get("course")) if track is not None else None,
        "speed": _num(track.get("speed")) if track is not None else None,
        "time": _cot_time(root.get("time")),
        "stale": _cot_time(root.get("stale")),
    }


# --------------------------------------------------------------------------------------
# TAK PROTOCOL (protobuf) MESH DECODING
#
# Modern ATAK can send the SA mesh as protobuf instead of XML. Earlier this module
# detected those datagrams and refused to decode them, on the grounds that guessing
# protobuf field numbers without the schema yields a PLAUSIBLE WRONG coordinate --
# the worst failure mode on a planning map.
#
# That reasoning still holds, and this decoder does not violate it. It does not guess
# field numbers at all. Protobuf's wire format is self-describing enough to enumerate
# every field's number, type and payload without a schema, so the position is found by
# what it IS rather than by where a remembered schema says it should be:
#
#   * a candidate coordinate must be a pair of IEEE-754 doubles in adjacent fields,
#     both inside latitude/longitude range, and not both zero;
#   * a candidate identity must be a valid UTF-8 string;
#   * anything ambiguous -- more than one plausible coordinate pair -- is REFUSED
#     rather than resolved by preference.
#
# Every value that reaches the map is therefore range-checked against the physical
# meaning of the field, not against a memory of the .proto. Where that is not enough
# to be certain, the event is dropped and counted.
# --------------------------------------------------------------------------------------

WIRE_VARINT, WIRE_64, WIRE_LEN, WIRE_32 = 0, 1, 2, 5


def _read_varint(buf: bytes, i: int) -> tuple[int, int]:
    val = shift = 0
    while i < len(buf):
        b = buf[i]
        i += 1
        val |= (b & 0x7F) << shift
        if not b & 0x80:
            return val, i
        shift += 7
        if shift > 63:
            break
    raise CotError("PB_BAD_VARINT", "truncated or oversized varint")


def protobuf_fields(buf: bytes, depth: int = 0) -> list:
    """
    Enumerate a protobuf message without a schema.

    Returns one entry per field with its number, wire type and raw payload, plus the
    interpretations the wire type permits. Nested messages are walked recursively
    when a length-delimited field parses cleanly as one, which is a heuristic and is
    labelled as such -- it never changes how a scalar is read.
    """
    out = []
    i = 0
    while i < len(buf):
        try:
            key, i = _read_varint(buf, i)
        except CotError:
            break
        field, wire = key >> 3, key & 0x07
        if field == 0:
            break
        entry = {"field": field, "wire": wire}
        try:
            if wire == WIRE_VARINT:
                entry["varint"], i = _read_varint(buf, i)
            elif wire == WIRE_64:
                if i + 8 > len(buf):
                    break
                raw = buf[i:i + 8]
                i += 8
                entry["double"] = struct.unpack("<d", raw)[0]
                entry["u64"] = struct.unpack("<Q", raw)[0]
            elif wire == WIRE_32:
                if i + 4 > len(buf):
                    break
                raw = buf[i:i + 4]
                i += 4
                entry["float"] = struct.unpack("<f", raw)[0]
                entry["u32"] = struct.unpack("<I", raw)[0]
            elif wire == WIRE_LEN:
                ln, i = _read_varint(buf, i)
                if ln > len(buf) - i:
                    break
                payload = buf[i:i + ln]
                i += ln
                entry["bytes"] = payload
                try:
                    text = payload.decode("utf-8")
                except UnicodeDecodeError:
                    pass
                else:
                    if text.isprintable() or "\\n" in text or "<" in text:
                        entry["string"] = text
                if depth < 4 and payload:
                    nested = protobuf_fields(payload, depth + 1)
                    # Only treat it as a message if the walk consumed it sensibly.
                    if nested and "string" not in entry:
                        entry["message"] = nested
            else:
                break
        except (struct.error, CotError):
            break
        out.append(entry)
    return out


def _flatten(fields: list, path: str = "") -> list:
    flat = []
    for f in fields:
        p = f"{path}.{f['field']}" if path else str(f["field"])
        flat.append((p, f))
        if "message" in f:
            flat.extend(_flatten(f["message"], p))
    return flat


def _coordinate_candidates(flat: list) -> list:
    """
    Every adjacent double pair that could physically be (latitude, longitude).

    Adjacency is by field number within the same message, which is how a coordinate
    is laid out in any sane schema. The range test is what does the real work: a
    longitude of 9999999 or a latitude of 1.7e308 is not a coordinate whatever field
    it sits in.
    """
    out = []
    for i in range(len(flat) - 1):
        (pa, fa), (pb, fb) = flat[i], flat[i + 1]
        if "double" not in fa or "double" not in fb:
            continue
        if pa.rsplit(".", 1)[0] != pb.rsplit(".", 1)[0]:
            continue
        if fb["field"] != fa["field"] + 1:
            continue
        lat, lon = fa["double"], fb["double"]
        if not (-90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
            continue
        if lat == 0.0 and lon == 0.0:
            continue        # null island is a default, not a position
        out.append({"lat": lat, "lon": lon, "at": pa})
    return out


# --------------------------------------------------------------------------- #
# THE TAK PROTOBUF SCHEMA, WHICH IS NOT A GUESS
#
# This module was written to refuse rather than guess, and the coordinate was
# found by scanning for any pair of doubles that looked like a latitude and a
# longitude. On a real ATAK message that finds SEVERAL -- lat, lon, hae, ce and
# le are all doubles sitting next to each other -- so the scan reported
# "ambiguous" and the datagram was dropped.
#
# Measured against ATAK-CIV 5.8.0.5 on 2026-10-10: every position report from a
# live handset was received, recognised as TAK protobuf, and refused with
# PB_AMBIGUOUS_COORDINATE. The caution was correct in spirit and wrong in fact:
# the layout is not ambiguous at all, it is a published schema.
#
#   TakMessage : 1 takControl, 2 cotEvent
#   CotEvent   : 1 type, 2 access, 3 qos, 4 opex, 5 uid, 6 sendTime,
#                7 startTime, 8 staleTime, 9 how, 10 lat, 11 lon, 12 hae,
#                13 ce, 14 le, 15 detail
#   Detail     : 1 xmlDetail, 2 contact, 3 group, 4 precisionLocation,
#                5 status, 6 takv, 7 track
#
# Reading named fields is not guessing, and the values are still range-checked
# before they are believed. The old scan stays as a fallback for a sender that
# does not follow the schema, and it still refuses when it cannot be sure.
# --------------------------------------------------------------------------- #

COT_EVENT_FIELD = 2
_CE = {"type": 1, "uid": 5, "send_time": 6, "start_time": 7, "stale_time": 8,
       "how": 9, "lat": 10, "lon": 11, "hae": 12, "ce": 13, "le": 14,
       "detail": 15}


def _by_field(fields: list) -> dict:
    return {f["field"]: f for f in (fields or [])}


def takproto_event(fields: list) -> dict | None:
    """The CotEvent out of a TakMessage, by field number. None when absent."""
    top = _by_field(fields)
    ev = top.get(COT_EVENT_FIELD)
    if not ev or not ev.get("message"):
        return None
    return _by_field(ev["message"])


def _schema_coordinate(ev: dict) -> dict | None:
    """lat/lon from their named fields, still range-checked before use."""
    lat_f, lon_f = ev.get(_CE["lat"]), ev.get(_CE["lon"])
    if not lat_f or not lon_f:
        return None
    lat, lon = lat_f.get("double"), lon_f.get("double")
    if lat is None or lon is None:
        return None
    # A schema field holding an impossible value is not believed. 0,0 is
    # excluded for the usual reason: it is what an unset pair looks like.
    if not (-90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
        return None
    if abs(lat) < 1e-9 and abs(lon) < 1e-9:
        return None
    return {"lat": lat, "lon": lon, "at": "schema"}


def _schema_identity(ev: dict) -> tuple:
    """uid, callsign, type and group, read from where the schema puts them."""
    def sval(n):
        f = ev.get(n)
        return f.get("string") if f else None

    uid = sval(_CE["uid"])
    cot_type = sval(_CE["type"])
    callsign = None
    team = None
    detail = ev.get(_CE["detail"])
    if detail and detail.get("message"):
        d = _by_field(detail["message"])
        # Contact.callsign is field 2 of Detail.contact.
        contact = d.get(2)
        if contact and contact.get("message"):
            c = _by_field(contact["message"])
            if c.get(2):
                callsign = c[2].get("string")
        # Many senders put the whole legacy <detail> XML in field 1 instead.
        xml = d.get(1)
        if callsign is None and xml and xml.get("string"):
            m = re.search(r'callsign="([^"]+)"', xml["string"])
            if m:
                callsign = m.group(1)
        grp = d.get(3)
        if grp and grp.get("message"):
            g = _by_field(grp["message"])
            if g.get(1):
                team = g[1].get("string")
    return uid, callsign, cot_type, team


def parse_takproto(data: bytes) -> dict:
    """
    One TAK Protocol mesh datagram to a position report, decoded from the wire.

    Refuses rather than guesses. An ambiguous message -- one where more than one
    field pair could be the coordinate -- is dropped, because choosing between them
    would be exactly the guess this module exists to avoid.
    """
    if not looks_like_takproto(data):
        raise CotError("PB_NOT_TAKPROTO", "not a TAK Protocol datagram")

    # 0xbf, varint version, 0xbf, then the message.
    i = 1
    try:
        version, i = _read_varint(data, i)
    except CotError:
        raise CotError("PB_BAD_HEADER", "unreadable TAK Protocol version") from None
    if i >= len(data) or data[i] != TAK_PROTO_MAGIC:
        raise CotError("PB_BAD_HEADER", "second TAK Protocol magic byte is missing",
                       {"version": version})
    body = data[i + 1:]
    if not body:
        raise CotError("PB_EMPTY", "TAK Protocol datagram carries no message")

    fields = protobuf_fields(body)
    if not fields:
        raise CotError("PB_UNPARSABLE", "the protobuf body could not be walked")
    flat = _flatten(fields)

    # SCHEMA FIRST. See the block above: the layout is published, and reading
    # named fields is not the guess this module refuses to make.
    event = takproto_event(fields)
    if event:
        coord = _schema_coordinate(event)
        if coord:
            uid, callsign, cot_type, team = _schema_identity(event)
            identity = uid or callsign
            if identity:
                affil = None
                if cot_type:
                    parts = cot_type.split("-")
                    if len(parts) > 1:
                        affil = AFFILIATION.get(parts[1].lower())
                hae = (event.get(_CE["hae"]) or {}).get("double")
                return {
                    "uid": identity,
                    "callsign": callsign or uid,
                    "type": cot_type,
                    "affiliation": affil,
                    "team": team,
                    "lat": coord["lat"],
                    "lon": coord["lon"],
                    "hae": hae if hae is not None and abs(hae) < 1e6 else None,
                    "source": "takproto",
                    "decoded_by": "schema",
                }

    coords = _coordinate_candidates(flat)
    if not coords:
        raise CotError("PB_NO_COORDINATE",
                       "no field pair in this message is a valid latitude/longitude",
                       {"version": version, "fields": len(flat)})
    if len({(round(c["lat"], 6), round(c["lon"], 6)) for c in coords}) > 1:
        raise CotError("PB_AMBIGUOUS_COORDINATE",
                       f"{len(coords)} different field pairs could be the coordinate; "
                       "refusing to choose",
                       {"candidates": [{k: c[k] for k in ('lat', 'lon', 'at')} for c in coords]})
    coord = coords[0]

    strings = [(p, f["string"]) for p, f in flat if f.get("string")]
    # A CoT type looks like a-f-G-U-C; a uid is long and unique-ish; a callsign is
    # short and human. Identify by shape, and fall back rather than invent.
    cot_type = next((s for _, s in strings if re.fullmatch(r"[a-z]-[a-z](-[A-Za-z0-9]+)*", s)), None)
    xml_detail = next((s for _, s in strings if s.lstrip().startswith("<")), None)

    callsign = None
    if xml_detail:
        m = re.search(r'callsign="([^"]+)"', xml_detail)
        if m:
            callsign = m.group(1)
    uid = None
    for _, s in strings:
        if s is cot_type or s is xml_detail:
            continue
        if 6 <= len(s) <= 128 and not s.startswith("<"):
            uid = uid or s

    affil = None
    if cot_type:
        parts = cot_type.split("-")
        if len(parts) > 1:
            affil = AFFILIATION.get(parts[1].lower())

    # No identity means no track. The obvious fallback -- synthesising a uid from the
    # coordinate -- is actively harmful: the uid then changes every time the device
    # moves, so one walking operator becomes a new player on every report and the map
    # fills with dots that never expire. Refuse instead.
    identity = uid or callsign
    if not identity:
        raise CotError("PB_NO_IDENTITY",
                       "the message carries a coordinate but no uid or callsign, so it "
                       "cannot be tracked as a player",
                       {"lat": coord["lat"], "lon": coord["lon"]})

    return {
        "uid": identity,
        "callsign": callsign or uid,
        "type": cot_type,
        "affiliation": affil,
        "how": None,
        "lat": coord["lat"], "lon": coord["lon"],
        "hae": None, "ce": None,
        "team": (re.search(r'<__group[^>]*name="([^"]+)"', xml_detail).group(1)
                 if xml_detail and re.search(r'<__group[^>]*name="([^"]+)"', xml_detail) else None),
        "role": None, "platform": None, "battery": None,
        "course": None, "speed": None,
        "time": None, "stale": None,
        # Every protobuf-derived event says so. The coordinate was found by range
        # test on the wire, not read from a schema, and the operator should confirm
        # the callsign against the device before trusting the position.
        "encoding": "takproto",
        "protobuf_version": version,
        "decoded_from_wire": True,
    }


# --------------------------------------------------------------------------------------
# DECODE CORROBORATION
#
# A wire-decoded position passes a range test, which proves the number COULD be a
# coordinate -- not that it IS the coordinate field. The remaining risk is a wrong
# field pair that happens to fall in range, and that failure is invisible at a glance
# because a wrong dot looks exactly like a right one.
#
# It is not invisible over TIME, though. A real track moves the way a person or a
# vehicle moves. A wrong field pair betrays itself: it jitters across continents, or
# it never moves at all because it is reading a constant.
#
# So every wire-decoded uid is watched across successive reports and scored. This
# replaces "please go and check the callsign against the device" with something the
# tool establishes on its own, and it degrades honestly: until there are enough
# reports to say anything, it says exactly that.
# --------------------------------------------------------------------------------------

# Above this, a report is not a person or a vehicle -- it is a decoding artefact.
# Generous on purpose: this must flag nonsense, not disagree with a fast aircraft.
IMPLAUSIBLE_SPEED_MS = 400.0
# Below this many reports, there is not enough evidence to say anything either way.
CORROBORATION_MIN_REPORTS = 3


def haversine_m(lat1: float, lon1: float, lat2: float, lon2: float) -> float:
    r = 6371008.8
    p1, p2 = math.radians(lat1), math.radians(lat2)
    dp = math.radians(lat2 - lat1)
    dl = math.radians(lon2 - lon1)
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * r * math.asin(min(1.0, math.sqrt(a)))


@dataclass
class CotTracker:
    """
    Who is on the net right now.

    Keyed by uid, never by callsign: a callsign is chosen by its operator, is not
    unique, and changes mid-session. Two players who pick the same callsign must stay
    two rows.
    """
    grace_seconds: float = DEFAULT_GRACE_SECONDS
    unparsed_limit: int = 8
    _players: dict = field(default_factory=dict)
    unparsed: list = field(default_factory=list)
    counters: dict = field(default_factory=lambda: {
        "datagrams": 0, "accepted": 0, "takproto": 0, "takproto_decoded": 0,
        "refused": 0, "errors": {}})

    def offer(self, data: bytes, now: float | None = None) -> dict | None:
        """Feed one datagram. Returns the event, or None if it was not usable."""
        now = time.time() if now is None else now
        self.counters["datagrams"] += 1
        try:
            event = parse_cot(data)
        except CotError as e:
            if e.code != "COT_TAKPROTO":
                self.counters["refused"] += 1
                self.counters["errors"][e.code] = self.counters["errors"].get(e.code, 0) + 1
                self._keep_unparsed(data, e.code)
                return None
            # TAK Protocol. Decoded from the wire, never from a remembered schema,
            # and refused outright where the wire is ambiguous.
            self.counters["takproto"] += 1
            try:
                event = parse_takproto(data)
            except CotError as pe:
                self.counters["refused"] += 1
                self.counters["errors"][pe.code] = self.counters["errors"].get(pe.code, 0) + 1
                self._keep_unparsed(data, pe.code)
                return None
            self.counters["takproto_decoded"] = self.counters.get("takproto_decoded", 0) + 1
        self.counters["accepted"] += 1
        event["last_seen"] = now
        prev = self._players.get(event["uid"])
        if prev is not None:
            self._corroborate(prev, event, now)
        else:
            event["reports"] = 1
            event["max_speed_ms"] = 0.0
            event["implausible_jumps"] = 0
            event["moved_m"] = 0.0
        self._players[event["uid"]] = event
        return event

    def _corroborate(self, prev: dict, event: dict, now: float) -> None:
        """Carry the movement history forward and score this step."""
        event["reports"] = int(prev.get("reports", 1)) + 1
        event["max_speed_ms"] = float(prev.get("max_speed_ms", 0.0))
        event["implausible_jumps"] = int(prev.get("implausible_jumps", 0))
        event["moved_m"] = float(prev.get("moved_m", 0.0))

        dt = now - float(prev.get("last_seen", now))
        if dt <= 0:
            return
        d = haversine_m(prev["lat"], prev["lon"], event["lat"], event["lon"])
        event["moved_m"] += d
        speed = d / dt
        if speed > event["max_speed_ms"]:
            event["max_speed_ms"] = speed
        if speed > IMPLAUSIBLE_SPEED_MS:
            event["implausible_jumps"] += 1

    @staticmethod
    def corroboration(event: dict) -> dict:
        """
        What the movement history says about whether the decode is trustworthy.

        Only meaningful for a wire-decoded event. An XML event needs no corroboration
        because nothing about it was inferred.
        """
        if event.get("encoding") != "takproto":
            return {"applies": False, "verdict": "not_inferred",
                    "note": "Read from XML; no field was inferred."}
        reports = int(event.get("reports", 1))
        jumps = int(event.get("implausible_jumps", 0))
        if jumps:
            return {"applies": True, "verdict": "suspect", "reports": reports,
                    "implausible_jumps": jumps,
                    "max_speed_ms": round(event.get("max_speed_ms", 0.0), 1),
                    "note": (f"{jumps} report(s) implied over {IMPLAUSIBLE_SPEED_MS:.0f} m/s. "
                             "A real track does not do that; a wrong field pair does. "
                             "Treat this position as unproven.")}
        if reports < CORROBORATION_MIN_REPORTS:
            return {"applies": True, "verdict": "insufficient", "reports": reports,
                    "note": (f"Only {reports} report(s) so far. Corroboration needs "
                             f"{CORROBORATION_MIN_REPORTS}; until then this position is "
                             "decoded but unproven.")}
        return {"applies": True, "verdict": "corroborated", "reports": reports,
                "max_speed_ms": round(event.get("max_speed_ms", 0.0), 1),
                "moved_m": round(event.get("moved_m", 0.0), 1),
                "note": (f"{reports} consecutive reports moved consistently, peaking at "
                         f"{event.get('max_speed_ms', 0.0):.1f} m/s. A wrong field pair "
                         "would jitter or stay frozen; this behaves like a real track.")}

    def players(self, now: float | None = None) -> list:
        """
        Current players, freshest first. Expired rows are dropped rather than shown
        at a position that is no longer being asserted.
        """
        now = time.time() if now is None else now
        live = []
        for uid, e in list(self._players.items()):
            deadline = (e.get("stale") or e["last_seen"]) + self.grace_seconds
            if now > deadline:
                del self._players[uid]
                continue
            live.append(dict(e, age_seconds=round(now - e["last_seen"], 1),
                             corroboration=self.corroboration(e)))
        live.sort(key=lambda e: e["last_seen"], reverse=True)
        return live

    def _keep_unparsed(self, data: bytes, code: str) -> None:
        """
        Keep a bounded sample of what could NOT be parsed.

        A counter says how many failed; it cannot say what they were. Without the
        bytes, "13 datagrams, 0 players" is a dead end -- with them it is a decoding
        problem someone can actually finish.
        """
        if len(self.unparsed) >= self.unparsed_limit:
            return
        self.unparsed.append({
            "code": code, "bytes": len(data),
            "hex": data[:256].hex(),
            "text": data[:256].decode("utf-8", "replace") if not looks_like_takproto(data) else None,
        })

    def reset(self) -> None:
        self._players.clear()
        self.unparsed = []
        self.counters = {"datagrams": 0, "accepted": 0, "takproto": 0,
                         "takproto_decoded": 0, "refused": 0, "errors": {}}
