"""Mapster configuration/observation facade. Aircraft execution lives on VRX.

No aircraft worker, decision cache or persistence here. SELF/OBSERVED remain
explicit host-session sources; the receiver CAS and engine enforce one owner.
"""
from dataclasses import dataclass
import caddx_rc_actions as rc
from runtime_readiness import target_key


@dataclass(frozen=True)
class HostZoomRun:
    generation: int
    adapter: object
    target: tuple
    widget_id: str
    settings: str
    stop: object

AIRCRAFT = {rc.SOURCE_AIRCRAFT_CRSF, rc.SOURCE_AIRCRAFT_MAVLINK}
STATES = ('off','waiting_input','stale_input','channel_absent','sender_mismatch',
          'epoch_changed_restart_required','watching','no_map','invalid_configuration')


def encode(binding):
    b = binding.state()
    bands = b['bands']
    if len(bands) > 8 or b['hysteresis'] > 2047 or not 0 <= b['min_interval_s'] <= 60:
        raise rc.RcActionError('MAP_RC_BAD_CONFIG', 'Receiver supports at most 8 bands, hysteresis 0..2047 and interval 0..60s.')
    v = [1,0,0,1 if b['source']==rc.SOURCE_AIRCRAFT_CRSF else 2,b['channel'],b['system_id'],b['component_id'],b['port'],
         b['hysteresis'],round(b['min_interval_s']*1000),len(bands),b['zoom_min'] or 0,b['zoom_max'] or 0]
    if not bands and b['zoom_min'] is None:
        raise rc.RcActionError('MAP_RC_BAD_CONFIG', 'Configure bands or a zoom range first.')
    for band in bands:
        if not 0 <= band['min'] <= band['max'] <= 2047:
            raise rc.RcActionError('MAP_RC_BAD_CONFIG', 'Receiver band bounds must be 0..2047 CRSF ticks.')
        v.extend((band['min'],band['max'],band['zoom']))
    v.extend([0]*(37-len(v)))
    return {f'field_{i}':v[i] for i in range(3,37)}


def decode(v):
    if v is None:
        return None
    if (not isinstance(v,list) or len(v)!=37 or any(type(n) is not int or n<0 for n in v)
            or v[0]!=1 or v[3] not in (1,2) or v[10]>8):
        raise rc.RcActionError('MAP_RC_SCHEMA_UNKNOWN','Installed receiver configuration schema is invalid or unsupported.')
    return rc.ZoomBinding(channel=v[4],source=rc.SOURCE_AIRCRAFT_CRSF if v[3]==1 else rc.SOURCE_AIRCRAFT_MAVLINK,
        enabled=bool(v[2]),system_id=v[5],component_id=v[6],port=v[7],hysteresis=v[8],min_interval_s=v[9]/1000,
        bands=[dict(min=v[13+i*3],max=v[14+i*3],zoom=v[15+i*3]) for i in range(v[10])],
        zoom_min=None if v[10] else v[11],zoom_max=None if v[10] else v[12]).state()


class MapRcControl:
    def __init__(self, host, adapter, source_document):
        self.host,self.adapter,self.source_document=host,adapter,source_document

    @property
    def _binding(self):  # Live/HID assignment projection only
        return self.host._binding

    def _read(self):
        adapter=self.adapter()
        guard=getattr(adapter,'readiness_guard',None)
        if guard is None:
            raise rc.RcActionError('RC_IDENTITY_UNKNOWN','Connect the selected receiver runtime to inspect aircraft zoom control.')
        guard.check()
        target=target_key(guard.target)
        doc=adapter.get_map_rc_control()
        self._check(adapter,target)
        if doc.get('owner')!='vrx_map_engine':
            raise rc.RcActionError('MAP_RC_SCHEMA_UNKNOWN','Installed runtime has no receiver-owned aircraft zoom contract.')
        decode(doc.get('config'))
        return adapter,target,doc

    def _check(self,adapter,target):
        guard=getattr(adapter,'readiness_guard',None)
        if self.adapter() is not adapter or guard is None or target_key(guard.target)!=target:
            raise rc.RcActionError('RC_TARGET_CHANGED','Receiver changed during operation; result belongs to the original receiver. Inspect before retrying.')
        guard.check()

    def _mutate(self, action, fields=None, expected_target=None):
        adapter,target,doc=self._read()
        if expected_target is not None and list(target) != expected_target:
            raise rc.RcActionError('RC_TARGET_CHANGED', 'Selected receiver differs from the reviewed configuration target.')
        revision=(doc.get('config') or [0,0])[1]
        self._check(adapter,target)
        reply=adapter.configure_map_rc(action,revision,fields)
        self._check(adapter,target)
        # The named operation's durable acknowledgement is not engine acceptance.
        if type(reply.get('revision')) is not int or reply['revision']!=revision+1:
            raise rc.RcActionError('MAP_RC_OUTCOME_UNKNOWN','Configuration outcome unknown; read receiver state before retrying.')
        if action == 'apply':
            self._check(adapter, target)
            readback = adapter.get_map_rc_control().get('config')
            self._check(adapter, target)
            expected = [1, revision + 1] + [fields[f'field_{i}'] for i in range(2, 37)]
            if readback != expected:
                raise rc.RcActionError('MAP_RC_READBACK_MISMATCH', 'Saved receiver configuration differs from this Apply; inspect before retrying.')
        return self.state()

    def _fence_host(self):
        self.host.stop()
        with self.host._lock:
            draining=bool(self.host._thread and self.host._thread.is_alive())
        if draining:
            raise rc.RcActionError('RC_DRAINING','Host exchange is draining; inspect its result before enabling receiver control.')

    def set_binding(self,binding):
        if binding is not None and binding.source in AIRCRAFT:
            self._fence_host()
            fields=encode(binding)
            self.host.set_binding(None)
            return self._mutate('save',fields)
        # Host sources must never silently disarm or take over enabled aircraft control.
        _,_,doc=self._read()
        if doc.get('config') and doc['config'][2]:
            raise rc.RcActionError('MAP_RC_RECEIVER_ENABLED','Stop receiver aircraft zoom control explicitly before selecting a host session source.')
        return self.host.set_binding(binding)

    def apply_binding(self, binding, expected_target=None):
        if binding is None or binding.source not in AIRCRAFT:
            raise rc.RcActionError('MAP_RC_AIRCRAFT_REQUIRED', 'Apply to receiver requires an aircraft RC source.')
        fields = encode(binding)
        fields['field_2'] = int(binding.enabled)
        self._fence_host()
        self.host.set_binding(None)
        return self._mutate('apply', fields, expected_target)

    def start(self):
        if self.host._binding is not None:
            _,_,doc=self._read()
            if doc.get('config') and doc['config'][2]:
                raise rc.RcActionError('MAP_RC_RECEIVER_ENABLED','Receiver aircraft zoom control is enabled; stop it before starting a host source.')
            return self.host.start()
        self._fence_host()
        return self._mutate('start')

    def stop(self):
        self.host.stop()
        _,_,doc=self._read()
        if doc.get('config'):
            return self._mutate('stop')
        return self.state()

    def state(self):
        host=self.host.state()
        try:
            _,target,doc=self._read()
        except Exception as exc:
            if self.host._binding is not None:
                return dict(host,receiver_control_error={'code':getattr(exc,'code',type(exc).__name__),'message':str(exc)})
            return dict(host,owner='vrx_map_engine',control_state='runtime_unavailable',
                last_error={'code':getattr(exc,'code',type(exc).__name__),'message':str(exc)},
                note='Aircraft zoom requires the matching receiver engine and bridge. Installed runtime is unverified until read back.')
        if self.host._binding is not None:
            return dict(host,owner='host_session',receiver_control=doc,target=list(target),
                        note='SELF/OBSERVED require ASCENT running. No aircraft source fallback.')
        binding=decode(doc.get('config'))
        obs=doc.get('observation')
        bounds={'revision':2147483647,'state':8,'raw_plus_one':65536,'value_plus_one':2048,
                'decision_plus_one':23,'last_request_plus_one':23,'epoch':2**64-1,
                'publisher_pid':2147483647,'current':22,'requested':22}
        matched=bool(binding and isinstance(obs,dict) and obs.get('revision')==doc['config'][1]
            and all(type(obs.get(k)) is int and 0<=obs[k]<=maximum for k,maximum in bounds.items())
            and obs['epoch']>0 and obs['publisher_pid']>0)
        state=STATES[obs['state']] if matched and type(obs.get('state')) is int and 0<=obs['state']<len(STATES) else 'unconfigured' if binding is None else 'unavailable_or_pending'
        source=dict(state='current' if state=='watching' else state,channel=binding['channel'] if binding else None,
                    protocol=binding['source'] if binding else None,
                    raw_units='crsf_ticks' if binding and binding['source']=='aircraft_crsf' else 'microseconds')
        if matched:
            for key,out in [('raw_plus_one','raw_value'),('value_plus_one','value'),('decision_plus_one','decision')]:
                n=obs.get(key); source[out]=n-1 if type(n) is int and n>0 else None
            source.update(epoch=obs.get('epoch'),publisher_pid=obs.get('publisher_pid'),age_ms=obs.get('age_ms'))
        return dict(ok=True,operation_id=host['operation_id'],owner='vrx_map_engine',binding=binding,
            running=bool(matched and binding['enabled'] and state not in {'epoch_changed_restart_required','invalid_configuration'}),
            enabled_saved=bool(binding and binding['enabled']),control_state=state,source_status=source,source_value=source.get('value'),
            sources=list(rc.SOURCES),rc_source=self.source_document(),target=list(target),
            last_write={'zoom':obs['last_request_plus_one']-1} if matched and obs.get('last_request_plus_one',0)>0 else None,
            bridge_result={'state':'receiver_configuration_readback','reply':doc},
            engine_observation={'state':'observed' if matched else 'unavailable','reply':{'zoom':obs}},
            last_error=None if matched or binding is None else {'code':'MAP_RC_NOT_OBSERVED','message':'Matching engine configuration acceptance has not been observed.'},
            note='Aircraft control is saved on the VRX and runs without ASCENT. Engine state and rendered frames do not prove physical display.')
