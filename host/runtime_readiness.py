"""Standalone shim for the one symbol the vendored RC modules need.

map_rc_control.py and map_rc_source.py import ``target_key`` from
``runtime_readiness``. In AC/AC+ that module is a large readiness engine that is
NOT vendored into the standalone widget (it belongs to the receiver/host
hand-off). ``target_key`` itself is a tiny pure function, lifted verbatim from
runtime/runtime_readiness.py so the identity tuple is byte-for-byte compatible
with the host should the two ever meet.
"""


def target_key(target):
    return tuple((target or {}).get(k) for k in
                 ('device_id', 'host', 'port', 'source_ip', 'model',
                  'firmware', 'serial_number', 'hardware'))
