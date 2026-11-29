"""Standalone shim for the few symbols the vendored modules need.

``map_rc_control.py`` and ``map_rc_source.py`` import ``target_key``; the
vendored ``caddx_vrx_runtime`` bridge client imports ``SCHEMA``,
``ReadinessError`` and ``native_display_target``. In AC/AC+ ``runtime_readiness``
is a large readiness engine that is NOT vendored into the standalone widget (it
belongs to the receiver/host hand-off). The handful of symbols below are lifted
verbatim from runtime/runtime_readiness.py so the identity tuple and the bridge
client's error/schema types are byte-for-byte compatible with the host should the
two ever meet.

The standalone widget never constructs a readiness guard (it passes
``readiness_guard=None`` to the bridge adapter), so the guard-driven engine is
not needed here -- only these pure definitions, so the vendored client imports
and its guard-free call path runs unchanged.
"""

SCHEMA = 'ascent.runtime_readiness.v1'


def target_key(target):
    return tuple((target or {}).get(k) for k in
                 ('device_id', 'host', 'port', 'source_ip', 'model',
                  'firmware', 'serial_number', 'hardware'))


def native_display_target(target):
    """Exact native protocol applicability; live adapter evidence is still required."""
    target = target or {}
    return (target.get('qualification') is None
            and target.get('model') == 'Ascent_VRX'
            and target.get('firmware') == 'Ascent_G_Gnd_19_2_14'
            and target.get('hardware') == 'FPV-Ascent-Gnd-485-V1.1-1.0'
            and bool(target.get('serial_number')))


class ReadinessError(RuntimeError):
    def __init__(self, code, message, evidence=None):
        super().__init__(message)
        self.code, self.evidence = code, evidence or {}
