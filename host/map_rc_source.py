"""Named aircraft RC observation; no UART, cache, queue or zoom executor."""
import math
import time


class RcSourceError(RuntimeError):
    def __init__(self, code, message):
        self.code = code
        super().__init__(message)


def read_aircraft_rc(adapter, binding, *, expected_target, clock=time.monotonic):
    guard = getattr(adapter, 'readiness_guard', None)
    if guard is None:
        raise RcSourceError('RC_IDENTITY_UNKNOWN', 'Aircraft RC requires a receiver-bound runtime adapter.')
    from runtime_readiness import target_key
    guard.check()
    if target_key(guard.target) != expected_target:
        raise RcSourceError('RC_TARGET_CHANGED', 'Receiver changed; stop and restart map zoom control explicitly.')
    protocol = 'crsf' if binding.source == 'aircraft_crsf' else 'mavlink'
    started = clock()
    doc = adapter.get_rc_status(protocol)
    guard.check()
    if target_key(guard.target) != expected_target:
        raise RcSourceError('RC_TARGET_CHANGED', 'Receiver changed during RC observation.')
    if (doc.get('protocol') != protocol or doc.get('direction') != 'rx' or
            doc.get('transport') != 'ttyS2_mirror'):
        raise RcSourceError('RC_SOURCE_MISMATCH', 'RC result is not from the selected serial RX source.')
    age = doc.get('age_ms')
    publication_age = doc.get('publication_age_ms')
    if any(isinstance(x, bool) or not isinstance(x, (float, int)) or not math.isfinite(x) or x < 0
           for x in (age, publication_age)):
        raise RcSourceError('RC_AGE_UNKNOWN', 'RC observation has no valid freshness evidence.')
    elapsed = max(0, (clock() - started) * 1000)
    age += elapsed
    available = doc.get('observed') is True and age <= 1000 and publication_age + elapsed <= 1000
    state = 'current' if available else 'stale' if doc.get('observed') is True else 'not_observed'
    raw = doc.get('channels')
    if not isinstance(raw, list) or len(raw) > 18:
        raise RcSourceError('RC_MALFORMED', 'RC channel list is malformed.')
    if protocol == 'mavlink' and (doc.get('system_id'), doc.get('component_id'), doc.get('port')) != (
            binding.system_id, binding.component_id, binding.port):
        raise RcSourceError('RC_MAV_SOURCE_MISMATCH', 'MAVLink system/component/port differs from the configured RC source.')
    units = 'crsf_ticks' if protocol == 'crsf' else 'microseconds'
    if doc.get('units') != units:
        raise RcSourceError('RC_UNITS_UNKNOWN', 'RC channel units do not match the selected protocol.')
    value = None
    if available:
        if len(raw) < binding.channel:
            state = 'channel_absent'
        else:
            value = raw[binding.channel - 1]
            if isinstance(value, bool) or not isinstance(value, int):
                raise RcSourceError('RC_MALFORMED', 'Selected RC channel is not an integer.')
            if protocol == 'mavlink':
                if value in (0, 65535):
                    value = None; state = 'channel_absent'
                elif not 750 <= value <= 2250:
                    raise RcSourceError('RC_VALUE_INVALID', 'MAVLink RC pulse width is outside the supported range.')
                else:
                    value = 172 + round((max(1000, min(2000, value)) - 1000) * 1639 / 1000)
            elif not 0 <= value <= 2047:
                raise RcSourceError('RC_VALUE_INVALID', 'CRSF RC ticks exceed the 11-bit range.')
    epoch = doc.get('epoch')
    if isinstance(epoch, bool) or not isinstance(epoch, int) or epoch <= 0:
        raise RcSourceError('RC_EPOCH_UNKNOWN', 'RC stream epoch is unknown.')
    return dict(state=state, protocol=f'Aircraft {protocol.upper()} — VRX serial RX mirror',
                channel_available=value is not None, channel=binding.channel,
                channel_count=len(raw), value=value, units='crsf_ticks', raw_units=units,
                raw_value=raw[binding.channel - 1] if len(raw) >= binding.channel else None,
                age_ms=age, publication_age_ms=publication_age + elapsed, epoch=epoch,
                publisher_pid=doc.get('publisher_pid'), message_id=doc.get('message_id'),
                system_id=doc.get('system_id'), component_id=doc.get('component_id'),port=doc.get('port'),
                observed_at=clock(), reader_running=True)
