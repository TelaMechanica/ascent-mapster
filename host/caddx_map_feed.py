"""Host -> goggles map-engine position bridge.

The on-goggles `ascent_map_engine` draws own-ship from telemetry it receives
itself (CRSF/MAVLink on /dev/ttyS2, or its bench UDP ports). On the Ascent FPV
stack the goggles frequently have NO such feed: the UART mirror tap may not be
loaded, and the flight controller only pushes MSP DisplayPort (OSD text), never
MSP_RAW_GPS. Meanwhile Ascent Control DOES resolve a position host-side (its
tiered maps_aircraft: OSD-text scrape today, MSP/CRSF/MAVLink if available).

This module forwards whatever position the host already has to the engine, so the
goggles map shows own-ship with no firmware change and no FC change. It emits a
standard CRSF GPS frame (type 0x02) to the engine's CRSF bench UDP port, which the
engine binds by default on all interfaces (INADDR_ANY) -- verified on hardware:
  ENGINE CRSF bench UDP bound port=15551
so the host can reach it over the RNDIS link at the goggles' device IP with no
device-side change at all.

The frame is byte-for-byte what the engine's own `a_crsf_feed` accepts: 36.. no,
the CRSF framing -- addr, len=17, type=0x02, 15-byte big-endian payload, CRC8
(poly 0xD5 over type+payload). Address 0xC8 (flight controller) so it passes the
engine's STRICT address filter. This mirrors the C test builder `mk_crsf_gps`.

The socket binds an explicit source IP / interface (never a default route): the
goggles' device IP is shared across RNDIS units, so "destination IP is not
identity" still holds here.
"""
from __future__ import annotations

import platform
import socket
import struct
from typing import Optional

SCHEMA = "ascent.map_feed.v1"
ENGINE_CRSF_UDP_PORT = 15551   # ascent_map_engine CRSF_PORT (bound by default)
ENGINE_MAV_UDP_PORT = 15550    # reserved; CRSF is the implemented path
IP_UNICAST_IF = 31

CRSF_ADDR_FC = 0xC8            # flight controller; passes the engine STRICT filter
CRSF_TYPE_GPS = 0x02
CRSF_GPS_LEN = 17             # type + 15 payload + crc

# MAVLink v1 GPS_RAW_INT (msgid 24). The engine binds its MAVLink UDP port by
# default too and decodes GPS_RAW_INT's lat/lon/cog/sats/fix. v1 base payload is
# 30 bytes; the engine zero-extends, matching its own test (mk_mav_v1 L=30).
MAV_STX_V1 = 0xFE
MAV_MSG_GPS_RAW_INT = 24
MAV_CRC_EXTRA_GPS_RAW_INT = 24   # from the engine's a_mav_crc_extra table
MAV_GPS_RAW_INT_LEN = 30


class MapFeedError(RuntimeError):
    def __init__(self, code: str, message: str, evidence: Optional[dict] = None):
        super().__init__(message)
        self.code = code
        self.evidence = evidence or {}


def crsf_crc8(data: bytes) -> int:
    """CRSF CRC8, poly 0xD5 -- identical to the engine's a_crsf_crc8."""
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0xD5) & 0xFF if (crc & 0x80) else (crc << 1) & 0xFF
    return crc


def build_crsf_gps_frame(lat: float, lon: float, *, course_deg: float = 0.0,
                         satellites: int = 0, groundspeed_kmh: float = 0.0,
                         altitude_m: float = 0.0) -> bytes:
    """A CRSF GPS (0x02) frame the engine's parser accepts. Mirrors mk_crsf_gps.

    Big-endian payload: lat/lon as deg*1e7 (int32), groundspeed km/h*10 (u16),
    heading centidegrees (u16), altitude metres+1000 (u16), satellites (u8)."""
    lat_e7 = max(-2_147_483_648, min(2_147_483_647, int(round(lat * 1e7))))
    lon_e7 = max(-2_147_483_648, min(2_147_483_647, int(round(lon * 1e7))))
    gs = max(0, min(0xFFFF, int(round(groundspeed_kmh * 10))))
    hdg_cd = int(round(course_deg * 100)) % 36000
    alt_off = max(0, min(0xFFFF, int(round(altitude_m)) + 1000))
    sats = max(0, min(0xFF, int(satellites)))

    f = bytearray(19)
    f[0] = CRSF_ADDR_FC
    f[1] = CRSF_GPS_LEN
    f[2] = CRSF_TYPE_GPS
    struct.pack_into(">i", f, 3, lat_e7)
    struct.pack_into(">i", f, 7, lon_e7)
    struct.pack_into(">H", f, 11, gs)
    struct.pack_into(">H", f, 13, hdg_cd)
    struct.pack_into(">H", f, 15, alt_off)
    f[17] = sats
    f[18] = crsf_crc8(bytes(f[2:18]))   # CRC over type + 15 payload bytes
    return bytes(f)


def mav_crc(data: bytes, crc_extra: int) -> int:
    """MAVLink X.25 CRC (CRC-16/MCRF4XX) with the trailing CRC_EXTRA byte --
    identical accumulation to the engine's a_mav_crc / crc_accumulate()."""
    acc = 0xFFFF
    for b in list(data) + [crc_extra & 0xFF]:
        tmp = (b ^ (acc & 0xFF)) & 0xFF
        tmp = (tmp ^ (tmp << 4)) & 0xFF
        acc = ((acc >> 8) ^ (tmp << 8) ^ (tmp << 3) ^ (tmp >> 4)) & 0xFFFF
    return acc


def build_mav_gps_raw_int(lat: float, lon: float, *, course_deg: float = 0.0,
                          satellites: int = 0, fix: int = 3, seq: int = 0) -> bytes:
    """A MAVLink v1 GPS_RAW_INT (msgid 24) frame the engine decodes. Little-endian.

    Carries lat/lon (deg*1e7), course-over-ground (centideg) and sats/fix -- the
    same fields CRSF GPS does, plus an explicit fix type. Mirrors the engine test
    builder mk_gps_raw_int at L=30 (base message; engine zero-extends)."""
    lat_e7 = max(-2_147_483_648, min(2_147_483_647, int(round(lat * 1e7))))
    lon_e7 = max(-2_147_483_648, min(2_147_483_647, int(round(lon * 1e7))))
    cog_cd = int(round(course_deg * 100)) % 36000
    pl = bytearray(MAV_GPS_RAW_INT_LEN)
    struct.pack_into("<i", pl, 8, lat_e7)
    struct.pack_into("<i", pl, 12, lon_e7)
    struct.pack_into("<H", pl, 26, cog_cd)
    pl[28] = fix & 0xFF
    pl[29] = max(0, min(0xFF, int(satellites)))
    # CRC covers L, seq, sysid, compid, msgid and the payload, then CRC_EXTRA.
    hdr_pl = bytes([MAV_GPS_RAW_INT_LEN, seq & 0xFF, 1, 1, MAV_MSG_GPS_RAW_INT]) + bytes(pl)
    crc = mav_crc(hdr_pl, MAV_CRC_EXTRA_GPS_RAW_INT)
    return bytes([MAV_STX_V1]) + hdr_pl + bytes([crc & 0xFF, (crc >> 8) & 0xFF])


def _pin_interface(sock: socket.socket, if_index) -> None:
    if platform.system().lower() != "windows":
        return
    if not if_index or int(if_index) <= 0:
        raise MapFeedError("NO_INTERFACE",
                           "feeding the goggles map requires the resolved interface index")
    sock.setsockopt(socket.IPPROTO_IP, IP_UNICAST_IF, struct.pack("!I", int(if_index)))


def send_position(host: str, lat: float, lon: float, *,
                  source_ip: Optional[str] = None, if_index: Optional[int] = None,
                  course_deg: float = 0.0, satellites: int = 0,
                  groundspeed_kmh: float = 0.0, altitude_m: float = 0.0,
                  wire: str = "crsf", port: Optional[int] = None) -> dict:
    """Send one position frame to the engine. `wire` selects the format/port:
    "crsf" -> CRSF GPS on UDP/15551 (default), "mavlink" -> GPS_RAW_INT on
    UDP/15550. Both ports are bound by the engine by default. Never raises."""
    wire = "mavlink" if str(wire).lower() == "mavlink" else "crsf"
    if port is None:
        port = ENGINE_MAV_UDP_PORT if wire == "mavlink" else ENGINE_CRSF_UDP_PORT
    out = {"ok": False, "host": host, "port": port, "wire": wire, "bytes": 0,
           "error": None}
    if not source_ip:
        out["error"] = ("feeding the goggles map requires an exact source IP; resolve "
                        "the device binding first")
        return out
    try:
        if wire == "mavlink":
            frame = build_mav_gps_raw_int(lat, lon, course_deg=course_deg,
                                          satellites=satellites)
        else:
            frame = build_crsf_gps_frame(lat, lon, course_deg=course_deg,
                                         satellites=satellites,
                                         groundspeed_kmh=groundspeed_kmh,
                                         altitude_m=altitude_m)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            _pin_interface(s, if_index)
            s.bind((source_ip, 0))   # destination IP alone is not identity
            s.settimeout(1.0)
            sent = s.sendto(frame, (host, port))
        out["ok"] = True
        out["bytes"] = sent
    except MapFeedError as e:
        out["error"] = f"{e.code}: {e}"
    except OSError as e:
        out["error"] = f"{type(e).__name__}: {e}"
    return out


def describe() -> dict:
    return {
        "schema": SCHEMA,
        "feature": "Host -> goggles map-engine own-ship position bridge",
        "wire": f"CRSF GPS (0x02) to UDP/{ENGINE_CRSF_UDP_PORT} (default) "
                f"or MAVLink GPS_RAW_INT to UDP/{ENGINE_MAV_UDP_PORT}",
        "why": ("the engine often has no ttyS2/CRSF/MAVLink feed and the FC only "
                "pushes MSP DisplayPort; the host already has the position, so it "
                "forwards it with no firmware or FC change"),
        "device_change_required": False,
        # Proven on hardware 2026-10-12: an injected CRSF GPS frame to
        # 192.168.3.102:15551 flipped the engine status to aircraft_valid=1 with
        # the exact injected lat/lon/course/sats and aircraft_source=CRSF.
        "hardware_verified": True,
    }


def selftest() -> dict:
    # Frame matches the engine's CRSF GPS layout (mirrors the C test mk_crsf_gps).
    f = build_crsf_gps_frame(38.034, 128.539, course_deg=90.0, satellites=12,
                             groundspeed_kmh=12.3, altitude_m=500.0)
    assert len(f) == 19, len(f)
    assert f[0] == CRSF_ADDR_FC and f[1] == 17 and f[2] == CRSF_TYPE_GPS
    assert struct.unpack_from(">i", f, 3)[0] == 380340000, "lat deg*1e7"
    assert struct.unpack_from(">i", f, 7)[0] == 1285390000, "lon deg*1e7"
    assert struct.unpack_from(">H", f, 11)[0] == 123, "groundspeed km/h*10"
    assert struct.unpack_from(">H", f, 13)[0] == 9000, "heading centideg"
    assert struct.unpack_from(">H", f, 15)[0] == 1500, "altitude m+1000"
    assert f[17] == 12, "satellites"
    assert f[18] == crsf_crc8(bytes(f[2:18])), "crc8"
    # Negative coords round-trip with sign.
    g = build_crsf_gps_frame(-33.86, -58.37)
    assert struct.unpack_from(">i", g, 3)[0] == -338600000
    assert struct.unpack_from(">i", g, 7)[0] == -583700000
    # MAVLink GPS_RAW_INT frame (msgid 24, L=30, little-endian).
    mf = build_mav_gps_raw_int(38.034, 128.539, course_deg=90.0, satellites=11)
    assert len(mf) == 38, len(mf)                 # STX+5 hdr+30 payload+2 crc
    assert mf[0] == MAV_STX_V1 and mf[1] == 30 and mf[5] == MAV_MSG_GPS_RAW_INT
    assert struct.unpack_from("<i", mf, 6 + 8)[0] == 380340000, "lat deg*1e7 LE"
    assert struct.unpack_from("<i", mf, 6 + 12)[0] == 1285390000, "lon deg*1e7 LE"
    assert struct.unpack_from("<H", mf, 6 + 26)[0] == 9000, "cog centideg"
    assert mf[6 + 29] == 11, "satellites"
    crc = mav_crc(bytes(mf[1:36]), MAV_CRC_EXTRA_GPS_RAW_INT)
    assert mf[36] == (crc & 0xFF) and mf[37] == (crc >> 8), "mavlink crc"
    # send_position refuses without a source IP (no unbound socket), both wires.
    r = send_position("192.168.3.102", 1.0, 2.0)
    assert r["ok"] is False and "source IP" in r["error"]
    rm = send_position("192.168.3.102", 1.0, 2.0, wire="mavlink")
    assert rm["ok"] is False and rm["wire"] == "mavlink" and rm["port"] == ENGINE_MAV_UDP_PORT
    return {"ok": True}


if __name__ == "__main__":
    import json
    print(json.dumps(selftest()))
    print(json.dumps(describe(), indent=2))
