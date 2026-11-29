"""Drive a host-side action from an RC channel value.

Today there is exactly one action -- map widget zoom -- because that is the only
thing the VRX runtime bridge carries (runtime/caddx_vrx_runtime.py).

WHERE THE CHANNEL VALUE COMES FROM
---------------------------------
Aircraft sources are passive CRSF 0x16 or MAVLink RC_CHANNELS/RAW observations
from Ground's existing ttyS2 RX mirror, carried by the named runtime bridge
operation. They require actual RC frames, current target/epoch and fresh input;
GPS telemetry alone does not establish RC channels. No UART is opened here.

SELF remains host-generated CRSF channels from LIVE; OBSERVED remains optional
MSP_RC frames on the LIVE OSD stream. Neither source is silently substituted for
an aircraft source. Source selection is separate from channel-to-zoom policy.

WHY HYSTERESIS AND A RATE LIMIT ARE NOT POLISH
----------------------------------------------
A stick resting exactly on a band boundary jitters by a few counts, which would
flap the zoom between two levels forever. And each zoom write is a TCP call to a
bridge on the aircraft's receiver, so an unbounded writer would hammer it at the
input rate. Both are therefore part of the binding rather than something a caller
is trusted to remember.

A WRITTEN ZOOM IS STILL NOT A DISPLAYED ZOOM. This module decides what zoom to
ask for; whether the widget honours it is the same open question recorded in
caddx_vrx_runtime, and nothing here claims otherwise.
"""
from __future__ import annotations

import time

# CRSF channel values. 172..1811 is the wire range; 992 is centre.
RC_MIN, RC_MID, RC_MAX = 172, 992, 1811

# Map tile zoom, matching caddx_map_tiles.
ZOOM_MIN, ZOOM_MAX = 0, 22

# How far the channel must move past a band edge before the band changes.
# A resting stick jitters by a few counts; without this the zoom flaps forever
# between two levels and every flap is a TCP write to the aircraft.
DEFAULT_HYSTERESIS = 30

# Minimum gap between two zoom writes. The bridge is a TCP call to the receiver,
# and the input source produces values far faster than a map can usefully redraw.
DEFAULT_MIN_INTERVAL_S = 0.5

SOURCE_SELF = 'self'          # channels this application is generating
SOURCE_OBSERVED = 'observed'  # channels pushed to us by a flight controller
SOURCE_AIRCRAFT_CRSF = 'aircraft_crsf'
SOURCE_AIRCRAFT_MAVLINK = 'aircraft_mavlink'
SOURCES = (SOURCE_SELF, SOURCE_OBSERVED, SOURCE_AIRCRAFT_CRSF, SOURCE_AIRCRAFT_MAVLINK)


class RcActionError(RuntimeError):
    def __init__(self, code: str, message: str, evidence=None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.evidence = evidence or {}


def _clamp(v, lo, hi):
    return max(lo, min(hi, v))


class ZoomBinding:
    """Map one RC channel onto a map zoom level.

    Two shapes, because two kinds of control are used for this:

      bands  -- an explicit list of {min, max, zoom}. This is what a 2- or
                3-position switch wants: each detent is a zoom level, and the
                operator says which.
      range  -- a linear map from the channel's travel onto zoom_min..zoom_max.
                This is what a pot or slider wants.

    Neither is a default. A binding with no shape does nothing, because guessing
    that a switch is really a slider would move the map for reasons the operator
    did not ask for.
    """

    def __init__(self, *, channel: int, bands=None, zoom_min=None, zoom_max=None,
                 hysteresis: int = DEFAULT_HYSTERESIS,
                 min_interval_s: float = DEFAULT_MIN_INTERVAL_S,
                 source: str = SOURCE_SELF, enabled: bool = True,
                 system_id: int = 1, component_id: int = 1, port: int = 0):
        if not 1 <= int(channel) <= 16:
            raise RcActionError('RC_BAD_CHANNEL',
                                f'channel must be 1..16, got {channel}',
                                {'channel': channel})
        if source not in SOURCES:
            raise RcActionError('RC_BAD_SOURCE',
                                f'source must be one of {", ".join(SOURCES)}',
                                {'source': source})
        if bands and (zoom_min is not None or zoom_max is not None):
            raise RcActionError('RC_AMBIGUOUS_SHAPE',
                                'give either bands or a zoom range, not both')
        self.channel = int(channel)
        for name, value, low in (('system_id', system_id, 1), ('component_id', component_id, 1), ('port', port, 0)):
            if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= 255:
                raise RcActionError('RC_BAD_MAV_IDENTITY', f'{name} is outside {low}..255')
            setattr(self, name, value)
        self.source = source
        self.enabled = bool(enabled)
        self.hysteresis = max(0, int(hysteresis))
        self.min_interval_s = max(0.0, float(min_interval_s))
        self.bands = [self._check_band(b) for b in (bands or [])]
        self.zoom_min = None if zoom_min is None else self._check_zoom(zoom_min)
        self.zoom_max = None if zoom_max is None else self._check_zoom(zoom_max)
        if (self.zoom_min is None) != (self.zoom_max is None):
            raise RcActionError('RC_INCOMPLETE_RANGE',
                                'a zoom range needs both zoom_min and zoom_max')
        if self.zoom_min is not None and self.zoom_min > self.zoom_max:
            raise RcActionError('RC_INVERTED_RANGE',
                                'zoom_min must not exceed zoom_max')

        self._last_zoom: int | None = None
        self._last_sent_at: float = 0.0
        self._last_value: int | None = None

    # -- validation ---------------------------------------------------------
    @staticmethod
    def _check_zoom(z) -> int:
        z = int(z)
        if not ZOOM_MIN <= z <= ZOOM_MAX:
            raise RcActionError('RC_BAD_ZOOM',
                                f'zoom must be {ZOOM_MIN}..{ZOOM_MAX}, got {z}',
                                {'zoom': z})
        return z

    def _check_band(self, b) -> dict:
        try:
            lo, hi, z = int(b['min']), int(b['max']), self._check_zoom(b['zoom'])
        except (KeyError, TypeError, ValueError):
            raise RcActionError('RC_BAD_BAND',
                                'each band needs min, max and zoom', {'band': b})
        if lo > hi:
            raise RcActionError('RC_BAD_BAND',
                                f'band min {lo} is above max {hi}', {'band': b})
        return {'min': lo, 'max': hi, 'zoom': z}

    # -- the decision -------------------------------------------------------
    def zoom_for(self, value: int) -> int | None:
        """The zoom this channel value asks for, or None if it asks for nothing."""
        v = _clamp(int(value), RC_MIN, RC_MAX)
        if self.bands:
            for b in self.bands:
                if b['min'] <= v <= b['max']:
                    return b['zoom']
            return None          # between bands: deliberately no opinion
        if self.zoom_min is None:
            return None          # no shape configured
        span = RC_MAX - RC_MIN
        frac = 0.0 if span <= 0 else (v - RC_MIN) / span
        return int(round(self.zoom_min + frac * (self.zoom_max - self.zoom_min)))

    def decide(self, value: int, *, now: float | None = None) -> int | None:
        """The zoom to WRITE, or None to write nothing.

        Returns a value only when it has actually changed, the input has moved
        past the hysteresis band, and the rate limit allows it. Everything else
        returns None, which the caller treats as "leave the map alone".
        """
        if not self.enabled:
            return None
        now = time.monotonic() if now is None else now
        v = _clamp(int(value), RC_MIN, RC_MAX)

        # Ignore movement smaller than the hysteresis band UNLESS nothing has been
        # decided yet -- the first reading has to be allowed through or a binding
        # never starts.
        if self._last_value is not None and self._last_zoom is not None:
            if abs(v - self._last_value) < self.hysteresis:
                return None

        z = self.zoom_for(v)
        if z is None:
            return None
        if z == self._last_zoom:
            self._last_value = v
            return None
        if self._last_sent_at and (now - self._last_sent_at) < self.min_interval_s:
            return None

        self._last_zoom = z
        self._last_value = v
        self._last_sent_at = now
        return z

    def reset(self) -> None:
        """Forget what was last sent, so the next reading is acted on.

        Called when the binding changes or the source is lost: holding a stale
        'last zoom' would otherwise suppress the first write after a reconnect.
        """
        self._last_zoom = None
        self._last_sent_at = 0.0
        self._last_value = None

    def state(self) -> dict:
        return {
            'channel': self.channel, 'source': self.source, 'enabled': self.enabled,
            'system_id': self.system_id, 'component_id': self.component_id, 'port': self.port,
            'bands': list(self.bands),
            'zoom_min': self.zoom_min, 'zoom_max': self.zoom_max,
            'hysteresis': self.hysteresis, 'min_interval_s': self.min_interval_s,
            'last_zoom': self._last_zoom, 'last_value': self._last_value,
        }

    @classmethod
    def from_dict(cls, d: dict) -> 'ZoomBinding':
        return cls(channel=d.get('channel', 0), bands=d.get('bands'),
                   zoom_min=d.get('zoom_min'), zoom_max=d.get('zoom_max'),
                   hysteresis=d.get('hysteresis', DEFAULT_HYSTERESIS),
                   min_interval_s=d.get('min_interval_s', DEFAULT_MIN_INTERVAL_S),
                   source=d.get('source', SOURCE_SELF),
                   enabled=d.get('enabled', True),
                   system_id=d.get('system_id', 1), component_id=d.get('component_id', 1),
                   port=d.get('port', 0))
