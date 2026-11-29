"""
The VRX runtime adapter: Ascent Control's client for `ascent_runtime_bridge`.

`caddx_widget_config.RuntimeAdapter` is the interface the editor depends on. This is
the bridge implementation. Named operations are gated by current bound runtime
evidence; command support, installed artifacts and physical output remain separate.

    Ascent Control -> THIS -> TCP -> ascent_runtime_bridge -> /tmp/ascent_map_zoom
                                                           -> ascent_map_engine

THE THREE THINGS THIS FILE IS CAREFUL ABOUT

1. **Destination IP is not identity.** Multiple Ascent units expose the same
   device-side address, so a socket that is merely *routed* to 192.168.3.102 may be
   talking to a different aircraft. Every connection here is bound to the local source
   address correlated to the selected physical device by USB ContainerId, exactly as
   the CGC path does, and fails closed with `NO_CORRELATED_NETWORK_BINDING` rather than
   picking an interface.

2. **A written zoom is not a displayed zoom.** The bridge writes an integer to a file
   the engine reads; the engine clamps to the levels present in the active database.
   So `get_widget_state` reports `requested_zoom` and says plainly that it is an input,
   not a report. The five-concept discipline applies here as much as it does to power:
   requested level, written value and displayed level are three different things.

3. **Capabilities come from the device, not from this file.** `get_capabilities`
   returns what the bridge reported. If a future bridge reports more, the editor opens
   up with no change here; if it reports less, the editor closes down. Nothing is
   assumed on the device's behalf.

The operations this transport does not carry -- position, resize, dataset --
raise rather than return a success the operator cannot verify. That is the interface's
own rule and it is not relaxed for being inconvenient.
"""
from __future__ import annotations

import json
import socket

import runtime_readiness as readiness
import caddx_display_profiles as dp
import caddx_widget_config as wc

DEFAULT_PORT = 50140
DEFAULT_TIMEOUT = 4.0
# install_map blocks for the whole device-side fetch and hash. See install_map().
INSTALL_TIMEOUT = 600.0
MAX_RESPONSE = 8192

# What the bridge calls a capability, and the field it maps to in our model. The two
# vocabularies are deliberately not merged: the device names what it can do, and this
# table is the one place the translation lives.
CAPABILITY_MAP = {
    "supports_custom_widgets": "supports_custom_widgets",
    "supports_dynamic_zoom": "dynamic_zoom",
    "supports_widget_position": "widget_position",
    "supports_widget_resize": "widget_resize",
    "supports_menu_aware_overlay": "menu_hide",
    "supports_widget_visibility": "widget_visibility",
    "supports_map_datasets": "map_datasets",
    "supports_opacity": "opacity",
}


class VrxRuntimeError(wc.WidgetConfigError):
    """A transport or device-side failure. Carries the bridge's own code where there is one."""


class VrxRuntimeAdapter(wc.RuntimeAdapter):
    """One request/response per call. No session, no retry, no reconnect loop.

    The bridge closes the connection after each reply, so there is no state to keep in
    sync and a failed call cannot leave a half-open session behind.
    """

    name = "vrx-bridge"

    def __init__(self, host: str, port: int = DEFAULT_PORT, *,
                 source_ip: str | None = None, timeout: float = DEFAULT_TIMEOUT, readiness_guard=None):
        self.host = host
        self.port = int(port)
        # The local address correlated to the selected device. None is permitted only
        # so a caller can construct the adapter before binding is known; `call` refuses.
        self.source_ip = source_ip
        self.timeout = float(timeout)
        self.readiness_guard = readiness_guard

    # -- transport ---------------------------------------------------------------

    def call(self, cmd: str, *, timeout: float | None = None, _cancel=None, **fields) -> dict:
        guard = getattr(self, "readiness_guard", None)
        try:
            if guard:
                expected = (guard.target.get('host'),guard.target.get('port'),guard.target.get('source_ip'))
                if (self.host,self.port,self.source_ip) != expected:
                    raise readiness.ReadinessError('RUNTIME_ENDPOINT_MISMATCH',
                        'This adapter endpoint does not match its receiver binding.')
                guard.permit(cmd, self.call)
            started = guard.context.clock() if guard else 0.0
            if _cancel and _cancel():
                raise VrxRuntimeError('RC_STOPPED', 'Map zoom control stopped before dispatch.', {'effects':'NONE'})
            reply = (self._exchange(cmd, timeout=timeout, _cancel=_cancel, **fields) if _cancel
                     else self._exchange(cmd, timeout=timeout, **fields))
            if guard:
                guard.observe(cmd, reply, started)
            return reply
        except readiness.ReadinessError as exc:
            if guard and exc.code in {"RUNTIME_TARGET_CHANGED","RUNTIME_ENDPOINT_MISMATCH",
                                      "HOST_KEY_CHANGED","DEVICE_CHANGED","RUNTIME_IDENTITY_UNKNOWN"}:
                guard.failed()
            raise VrxRuntimeError(exc.code, str(exc), exc.evidence) from exc
        except VrxRuntimeError:
            if guard:
                guard.failed()
            raise

    def _exchange(self, cmd: str, *, timeout: float | None = None, _cancel=None, **fields) -> dict:
        if not self.source_ip:
            raise VrxRuntimeError(
                "NO_CORRELATED_NETWORK_BINDING",
                "This unit has no correlated local interface, so a socket to it could "
                "reach a different aircraft. Multiple Ascent units expose the same "
                "device-side address; the interface is chosen by USB ContainerId, "
                "never by route.")
        request = json.dumps({"cmd": cmd, **fields}, separators=(",", ":")) + "\n"
        waited = self.timeout if timeout is None else float(timeout)
        # Created OUTSIDE the try, so every failure path below has something to
        # close. It used to be created inside, and bind/connect failures raised
        # without closing it -- the `finally: s.close()` belongs to the SECOND
        # try, not this one -- leaving the socket to refcounting while the raised
        # exception's traceback held the frame that owned it. probe() is on the
        # status path and runs repeatedly against an unreachable bridge, so that
        # was the common path, on Windows, where a bound-then-abandoned socket is
        # least forgiving.
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            s.settimeout(waited)
            # Bind before connect: this is what makes the destination address mean a
            # specific physical unit rather than whichever one the routing table likes.
            s.bind((self.source_ip, 0))
            s.connect((self.host, self.port))
        except socket.timeout:
            # BEFORE the OSError arm, because socket.timeout IS an OSError (it is
            # TimeoutError from 3.10). Falling through to that arm reported a
            # timed-out connect as "did not accept a connection" -- a refusal,
            # which is a different fault with a different repair: a wedged or
            # firewalled bridge versus nothing listening at all. The dedicated
            # BRIDGE_TIMEOUT below only ever covered the recv phase.
            s.close()
            raise VrxRuntimeError("BRIDGE_CONNECT_TIMEOUT",
                                  f"{self.host}:{self.port} did not answer a connection "
                                  f"from {self.source_ip} within {waited:g}s",
                                  {"host": self.host, "port": self.port,
                                   "source_ip": self.source_ip,
                                   "timeout_s": waited}) from None
        except OSError as e:
            s.close()
            raise VrxRuntimeError("BRIDGE_UNREACHABLE",
                                  f"{self.host}:{self.port} did not accept a connection "
                                  f"from {self.source_ip}: {type(e).__name__}",
                                  {"host": self.host, "port": self.port,
                                   "source_ip": self.source_ip}) from None
        try:
            if _cancel and _cancel():
                raise VrxRuntimeError('RC_STOPPED', 'Map zoom control stopped before send.', {'effects':'NONE'})
            s.sendall(request.encode("ascii"))
            chunks, total = [], 0
            while b"\n" not in b"".join(chunks):
                chunk = s.recv(4096)
                if not chunk:
                    break
                chunks.append(chunk)
                total += len(chunk)
                if total > MAX_RESPONSE:
                    raise VrxRuntimeError("BRIDGE_RESPONSE_TOO_LARGE",
                                          "the bridge sent more than one bounded line")
            raw = b"".join(chunks)
        except socket.timeout:
            waited = self.timeout if timeout is None else float(timeout)
            raise VrxRuntimeError("BRIDGE_TIMEOUT",
                                  f"no reply within {waited:g}s") from None
        except OSError as e:
            raise VrxRuntimeError("BRIDGE_IO_FAILED",
                                  f"{type(e).__name__} talking to the bridge") from None
        finally:
            s.close()

        if not raw.strip():
            raise VrxRuntimeError("BRIDGE_EMPTY_REPLY", "the bridge replied with nothing")
        try:
            doc = json.loads(raw.split(b"\n", 1)[0].decode("utf-8", "strict"))
        except (ValueError, UnicodeDecodeError):
            raise VrxRuntimeError("BRIDGE_REPLY_MALFORMED",
                                  "the bridge reply was not one line of JSON") from None
        if not isinstance(doc, dict):
            raise VrxRuntimeError("BRIDGE_REPLY_MALFORMED", "the reply was not an object")
        if doc.get("ok") is not True:
            raise VrxRuntimeError(str(doc.get("error") or "BRIDGE_REFUSED"),
                                  str(doc.get("message") or "the bridge refused the request"),
                                  {"cmd": cmd})
        return doc

    # -- interface ---------------------------------------------------------------

    def operation_readiness(self, command, *, purpose=None):
        guard = getattr(self, "readiness_guard", None)
        if guard is None:
            raise VrxRuntimeError("RUNTIME_IDENTITY_UNKNOWN", "No application receiver binding accompanies this adapter.")
        try:
            self.call("get_capabilities")
            if readiness.native_display_target(guard.target):
                self.call("get_display_mode")
            if purpose == "runtime_use":
                self.call("get_widget_state",widget_id="map")
            return guard.document(command,purpose=purpose)
        except readiness.ReadinessError as exc:
            raise VrxRuntimeError(exc.code, str(exc), exc.evidence) from exc

    def require_operation(self, command):
        verdict = self.operation_readiness(command)
        if verdict.get('may_proceed') is not True:
            raise VrxRuntimeError(verdict['state'],verdict['message'],verdict)
        return verdict

    def layout_readiness(self):
        guard = getattr(self, 'readiness_guard', None)
        if guard is None:
            return None
        actions = {'move':'set_widget_geometry','resize':'set_widget_geometry',
                   'opacity':'set_map_opacity','zoom':'set_map_zoom','dataset':'set_map_dataset'}
        try:
            return {action:guard.document(command) for action,command in actions.items()}
        except readiness.ReadinessError as exc:
            # This method describes eligibility for host layout/catalog reads.
            # A target refusal must block every action, not abort the HTTP
            # observation and strand the page on a loading indicator.
            guard.failed()
            return {action:dict(schema=readiness.SCHEMA, operation=command,
                                may_proceed=False, state=exc.code,
                                message=str(exc), evidence=exc.evidence)
                    for action,command in actions.items()}

    def get_capabilities(self) -> dp.Capabilities:
        """What the DEVICE reports. Unknown or absent flags stay False."""
        try:
            doc = self.call("get_capabilities")
            guard = getattr(self, "readiness_guard", None)
            if guard is not None and readiness.native_display_target(guard.target):
                # A capability reply replaces the shared evidence record. Read
                # the native display again so layout plans use this observation,
                # rather than losing their required display-profile evidence.
                self.call("get_display_mode")
        except VrxRuntimeError:
            # An unreachable bridge is not a claim that the unit can do nothing, but it
            # is the only safe thing to act on: report nothing and let the editor gate.
            return dp.Capabilities()
        fields = {}
        for wire, ours in CAPABILITY_MAP.items():
            value = doc.get(wire)
            if isinstance(value, bool):
                fields[ours] = value
        return dp.Capabilities(**fields)

    def get_display_profile(self) -> dp.DisplayProfile:
        doc = self.call("get_display_mode")
        if doc.get("resolution_known") is not True:
            raise VrxRuntimeError(
                "DISPLAY_MODE_UNAVAILABLE",
                "the unit did not report an active display mode, so no resolution is "
                "offered rather than a guessed one",
                {"source": doc.get("source")})
        width, height = doc.get("width"), doc.get("height")
        for v, n in ((width, "width"), (height, "height")):
            if isinstance(v, bool) or not isinstance(v, int) or not (1 <= v <= 16384):
                raise VrxRuntimeError("DISPLAY_MODE_INVALID",
                                      f"the unit reported an implausible {n}: {v!r}")
        return dp.detected_profile(width, height, self.get_capabilities(),
                                   name="Detected VRX display")

    def get_widget_state(self, widget_id: str) -> dict:
        doc = self.call("get_widget_state", widget_id=widget_id)
        return {
            "widget_id": doc.get("widget_id", widget_id),
            # Named for what it is. The engine clamps to the levels in the active
            # database, so this is the last value REQUESTED, not the level displayed.
            "requested_zoom": doc.get("requested_zoom"),
            "engine_running": doc.get("engine_running"),
            "zoom_path": doc.get("zoom_path"),
            "note": doc.get("note"),
        }

    def set_map_zoom(self, widget_id: str, zoom: int, *, cancel=None) -> dict:
        if isinstance(zoom, bool) or not isinstance(zoom, int):
            raise VrxRuntimeError("ZOOM_NOT_INTEGER", f"zoom must be an integer, got {zoom!r}")
        doc = (self.call("set_map_zoom", widget_id=widget_id, zoom=zoom, _cancel=cancel) if cancel
               else self.call("set_map_zoom", widget_id=widget_id, zoom=zoom))
        return {"widget_id": doc.get("widget_id", widget_id),
                "written": doc.get("written"),
                "engine_running": doc.get("engine_running"),
                "note": doc.get("note")}

    # -- not carried by this transport -------------------------------------------
    #
    # These are not "unimplemented in the client". The mechanisms do not exist on the
    # unit: the shim logged `QWidget::move NOT resolved`, resize has never been shown,
    # and dataset selection is proven only through the stop/rename/restart deploy
    # sequence, which is not a live call. Raising is the interface's rule.

    UNCARRIED = ("This transport carries map zoom and widget geometry. {what} is not "
                 "available because the mechanism has not been demonstrated on the VRX, "
                 "not because the client lacks the call.")

    def get_map_rc_control(self):
        return self.call('get_map_rc_control')

    def configure_map_rc(self, action, expected_revision, fields=None):
        if action not in {'save', 'apply', 'start', 'stop'}:
            raise VrxRuntimeError('MAP_RC_BAD_ACTION', 'use save, apply, start or stop')
        return self.call('configure_map_rc', action=action,
                         expected_revision=expected_revision, **(fields or {}))

    def get_rc_status(self, protocol: str) -> dict:
        """Passive RC from the existing VRX serial RX mirror; no UART ownership."""
        if protocol not in {"crsf", "mavlink"}:
            raise VrxRuntimeError("RC_PROTOCOL_REQUIRED", "choose crsf or mavlink explicitly")
        return self.call("get_rc_status", protocol=protocol)

    def get_map_status(self) -> dict:
        """What dataset is actually drawing, as the engine reports it.

        This is the only thing that can distinguish "the upload finished" from
        "the map is on screen", which is why install_map does not claim the
        second.
        """
        return self.call("get_map_status")

    def list_maps(self) -> dict:
        return self.call('list_maps')

    def select_map(self, *, map_id: str, token: str) -> dict:
        if map_id not in {'0', '1', '2', '3'} or not isinstance(token, str) or not token:
            raise VrxRuntimeError('MAP_SELECTION_INVALID', 'Refresh the stored maps and choose one.')
        return self.call('select_map', id=map_id, token=token)

    def validate_map_package_size(self, package_bytes):
        if isinstance(package_bytes,bool) or not isinstance(package_bytes,int) or package_bytes<=0:
            raise VrxRuntimeError('PACKAGE_SIZE_INVALID','The package must have a positive byte size.')
        legacy_limit=192*1024*1024
        if package_bytes<=legacy_limit:
            return
        caps=self.call('get_capabilities')
        if type(caps.get('map_transfer_size_schema')) is not int or caps.get('map_transfer_size_schema')!=1:
            raise VrxRuntimeError('MAP_TRANSFER_UPDATE_REQUIRED',
                'This receiver runtime limits map transfers to 192 MiB, including SD maps. '
                'Update the shared widget runtime in Widget Manager, then deploy the existing package again. '
                'The map does not need to be downloaded or built again.',
                {'package_bytes':package_bytes,'legacy_max_bytes':legacy_limit})
        store=self.get_map_status().get('store')or{}
        if store.get('target')!='sd' or store.get('sd_present')is not True:
            raise VrxRuntimeError('MAP_SD_REQUIRED','This package requires a currently mounted SD map destination.')
        free=store.get('free_bytes');headroom=caps.get('map_transfer_headroom_bytes')
        if (isinstance(free,bool)or not isinstance(free,int)or
                isinstance(headroom,bool)or not isinstance(headroom,int)or headroom<0):
            raise VrxRuntimeError('MAP_SPACE_UNKNOWN','Receiver map free space or reserved headroom is unknown.')
        if package_bytes+headroom>free:
            raise VrxRuntimeError('MAP_SPACE_INSUFFICIENT','The SD map destination cannot hold this package with reserved free space.')

    def install_map(self, *, host: str, port: int, package: str, sha256: str,
                    projection: str, name: str, tile_count: int = 0,
                    centre_lat: str | None = None,
                    centre_lon: str | None = None, package_bytes: int | None = None) -> dict:
        """Have the unit fetch a package from this host and activate it.

        The device pulls; nothing is pushed through this socket, because a
        multi-megabyte package does not belong in a JSON line protocol. The
        caller names a package on ITS OWN http server -- never a path on the
        device, which chooses its own staging and install locations.

        Returns when the transfer is verified and the dataset file is written.
        That is NOT success: activation is asynchronous and the engine can
        still refuse the package. Use wait_for_map() or poll get_map_status().
        """
        if projection not in ("EPSG:4326", "EPSG:3857"):
            raise VrxRuntimeError("PROJECTION_UNSUPPORTED",
                                  f"{projection!r} is not a projection this build can draw",
                                  {"supported": ["EPSG:4326", "EPSG:3857"]})
        # The wire is ASCII. json.dumps escapes anything else as \uXXXX, and the
        # device's parser refuses a backslash outright -- so a map called "Köln"
        # did not fail as "that name cannot be sent", it failed as
        # 'install_map needs a "package" filename', which points at the wrong
        # thing entirely. Refuse it here, where the real reason is known.
        for label, value in (("package", package), ("name", name)):
            try:
                value.encode("ascii")
            except UnicodeEncodeError:
                raise VrxRuntimeError(
                    "NAME_NOT_ASCII",
                    f"the {label} {value!r} contains characters the unit's protocol "
                    f"cannot carry. Rename the package using unaccented letters, "
                    f"digits, dot, dash or underscore.",
                    {"field": label, "value": value})
            if any(ord(c) < 0x20 for c in value):
                raise VrxRuntimeError(
                    "NAME_HAS_CONTROL_CHARACTERS",
                    f"the {label} contains a control character and cannot be sent",
                    {"field": label})

        fields = {"host": host, "port": int(port), "package": package,
                  "sha256": sha256, "projection": projection, "name": name,
                  "tile_count": int(tile_count)}
        if package_bytes is not None:
            self.validate_map_package_size(package_bytes)
            fields['package_bytes']=package_bytes
        # The default 4 s is sized for a status read. This call does not return
        # until the unit has pulled the whole package over RNDIS and hashed it,
        # which for a large one is minutes -- and a timeout here would report a
        # transfer that is in fact succeeding as a failure, while leaving the
        # single-client bridge busy finishing it. Bench: 3 MB in 0.2 s, so this
        # is slack, not an expected wait.
        if centre_lat is not None and centre_lon is not None:
            fields["centre_lat"] = str(centre_lat)
            fields["centre_lon"] = str(centre_lon)
        return self.call("install_map", timeout=INSTALL_TIMEOUT, **fields)

    def clear_map(self, *, delete_files: bool = False) -> dict:
        """Forget the active map, optionally deleting it from the unit.

        Two different things an operator means by "turn the map off":

          * `delete_files=False` -- the renderer stops drawing a map. The
            widget is still on screen, empty. Reversible by deploying again
            without re-sending anything.
          * `delete_files=True` -- the above, and the slot files are removed
            from persistent storage, which is what frees space.

        Neither stops the engine or takes the widget off the screen: that is a
        different operation and does not belong to a map command.
        """
        return self.call("remove_map" if delete_files else "clear_map")

    def wait_for_map(self, *, name: str, projection: str, since_generation: int,
                     timeout: float = 150.0, poll: float = 1.0,
                     since_failures: int | None = None) -> dict:
        """Block until the unit is actually drawing the map we asked for.

        Success requires ALL of: the generation advanced, the active name and
        projection are the ones requested, the renderer is ACTIVE, and the
        engine reports no dataset error. Any one of those missing is a failure
        with the engine's own reason attached -- never a success inferred from
        a completed transfer.
        """
        import time as _t
        deadline = _t.monotonic() + timeout
        last: dict = {}
        reads = 0
        last_transport_error: VrxRuntimeError | None = None
        while _t.monotonic() < deadline:
            try:
                last = self.get_map_status()
                reads += 1
            except VrxRuntimeError as e:
                # Swallowed so a single dropped poll does not abort an activation
                # that is simply taking its time -- but REMEMBERED, because if
                # every poll failed then the timeout below has nothing to do with
                # the engine and saying so would be inventing a cause.
                last_transport_error = e
                _t.sleep(poll)
                continue
            gen = last.get("dataset_generation")
            err = (last.get("last_dataset_error") or "").strip()
            failures = last.get('dataset_failures')
            new_failure = (since_failures is None or
                           (isinstance(failures, int) and failures > since_failures))
            if err and new_failure:
                raise VrxRuntimeError("DATASET_REJECTED", err, {"status": last})
            if (isinstance(gen, int) and gen > since_generation
                    and last.get("active_map_name") == name
                    and last.get("active_projection") == projection
                    and last.get("renderer") == "ACTIVE" and not err):
                return last
            _t.sleep(poll)
        if reads == 0:
            # Not one status read succeeded. The package may well be fine; what is
            # known is that the unit stopped answering. Reporting ACTIVATION_TIMED_OUT
            # here would tell the operator the transfer succeeded and the ENGINE
            # failed, sending them after the package and the map engine when the
            # fault was the transport -- the same misattribution this file is
            # careful about everywhere else.
            detail = f": {last_transport_error}" if last_transport_error else ""
            raise VrxRuntimeError(
                "ACTIVATION_UNOBSERVED",
                "the package was transferred and verified, but the unit never "
                "answered a status read afterwards, so whether it is drawing is "
                f"unknown{detail}",
                {"status": last, "status_reads": 0,
                 "transport_error": (last_transport_error.code
                                     if last_transport_error else None)})
        # ONE LAST READ BEFORE CALLING IT A FAILURE.
        #
        # Measured on the bench 2026-10-11: the deploy reported
        # ACTIVATION_TIMED_OUT and the unit was drawing the map -- correct
        # name, correct projection, renderer ACTIVE, generation advanced. The
        # only thing that had run out was our patience, and the operator was
        # told the deployment failed.
        #
        # 30 s was the old budget and it was set before maps went to the SD
        # card. That card is slower than the internal flash and the engine
        # polls its dataset file at 1 Hz before it even opens the database, so
        # the window has to allow for both. It is now 150 s, and the result of
        # the very last poll decides -- not the clock.
        try:
            last = self.get_map_status()
            reads += 1
        except VrxRuntimeError:
            pass
        gen = (last or {}).get("dataset_generation")
        if (isinstance(gen, int) and gen > since_generation
                and (last or {}).get("active_map_name") == name
                and (last or {}).get("active_projection") == projection
                and (last or {}).get("renderer") == "ACTIVE"):
            return last

        raise VrxRuntimeError(
            "ACTIVATION_TIMED_OUT",
            "the package was transferred and verified, but the unit did not report it "
            "drawing within the timeout", {"status": last, "status_reads": reads})

    def _uncarried(self, op: str, what: str):
        raise VrxRuntimeError("CAPABILITY_NOT_ON_DEVICE",
                              self.UNCARRIED.format(what=what), {"operation": op, "state": "OPERATION_UNIMPLEMENTED"})

    def set_widget_geometry(self, widget_id, g):
        """
        Send the whole rectangle in one call.

        Position and size reach the VRX through two different readers -- the shim
        polls geometry at 4 Hz, the engine polls size at 2 Hz and republishes as a
        new producer instance -- so sending them as two commands would let the unit
        sit in an intermediate rectangle nobody asked for. The bridge's
        set_widget_geometry writes size first and position second precisely so the
        settled state is correct whichever reader wins; using it keeps that
        guarantee instead of re-creating the race here.

        The device clamps position to the display surface, so the applied x/y may
        differ from the request. The reply carries the shim's own last-reported
        geometry alongside what was written, and the two are deliberately separate
        fields: one is intent, the other is observation.
        """
        for name, v in (("x", g.x), ("y", g.y), ("width", g.w), ("height", g.h)):
            if isinstance(v, bool) or not isinstance(v, int):
                raise VrxRuntimeError("GEOMETRY_INVALID",
                                      f"{name} must be an integer, got {v!r}")
        if widget_id == 'picker':
            # Older deployed bridges accepted widget_id but routed geometry to
            # Mapster. Global move/resize flags cannot qualify a Picker write.
            capabilities = self.call('get_capabilities')
            targets = capabilities.get('widget_geometry_targets')
            if not isinstance(targets, list) or 'picker' not in targets:
                raise VrxRuntimeError('PICKER_GEOMETRY_UNQUALIFIED',
                    'This receiver bridge has not established separate Picker geometry routing. '
                    'Picker placement was not sent; update the widget service before applying it.')
        return self.call("set_widget_geometry", widget_id=widget_id,
                         x=g.x, y=g.y, width=g.w, height=g.h)

    def get_widget_store(self):
        """The receiver's widget configuration, or None when it has none.

        Bounded on purpose: it returns the whole document and takes no
        arguments, so there is no path from here to reading an arbitrary file.

        A bridge that does not carry the command raises, and the caller treats
        that as UNREADABLE rather than as "no configuration" -- the difference
        matters, because only the latter may be seeded over.
        """
        doc = self.call("get_widget_store")
        store = doc.get("store")
        return store if isinstance(store, dict) and store else None

    def put_widget_store(self, document, *, expected_generation):
        """Compare-and-swap. The receiver refuses unless its committed
        generation is exactly `expected_generation`.

        `expected_generation == 0` is create-only: it succeeds only when the
        receiver has no store, so two racing seeds cannot both win.

        There is deliberately no force parameter. One would make the generation
        counter decorative, and the whole point of it is that neither side can
        overwrite the other without having read it first.
        """
        if not isinstance(expected_generation, int) or expected_generation < 0:
            raise VrxRuntimeError("EXPECTED_GENERATION_REQUIRED",
                                  "a configuration write must say which version "
                                  "it is replacing")
        if not isinstance(document, dict) or "generation" not in document:
            raise VrxRuntimeError("CONFIGURATION_INVALID",
                                  "the configuration must carry a generation")
        return self.call("put_widget_store", store=document,
                         expected_generation=expected_generation)

    def set_widget_visibility(self, widget_id, visible):
        """The manual SHOW / HIDE MAP escape hatch.

        VISIBILITY ONLY. It changes nothing about geometry, the zoom mapping or
        the installed package, which is what makes it safe to hand an operator
        as a way out of a visibility policy that is wrong in some way nobody
        predicted.

        Three states, not two. `auto` is the resting state and the one the unit
        boots in: it returns the decision to the overlay, which keeps the map up
        while the aircraft is armed and hides it for stock menus. A two-state
        control would have no way back to that.
        """
        mode = visible if isinstance(visible, str) else ("show" if visible else "hide")
        if mode not in ("auto", "show", "hide"):
            raise VrxRuntimeError("VISIBILITY_INVALID",
                                  "visibility must be auto, show or hide")
        return self.call("set_widget_visibility", widget_id=widget_id,
                         visibility=mode)

    def set_widget_opacity(self, widget_id, opacity):
        """
        How see-through the map is. 0.0 is invisible, 1.0 is the solid rectangle
        that shipped.

        WHAT IS CARRIED AND WHAT IS NOT. This writes the alpha byte of every
        pixel the engine publishes, and that part is deterministic. Whether the
        operator SEES through to the video is downstream of two things this
        adapter does not own: the overlay must be running ARGB32, or Qt copies
        the pixels without ever reading alpha; and what appears through the map
        is whatever the display controller composites beneath the Qt UI plane,
        which on this unit is not the same surface the video is on.

        So the bridge reports the command as carried, not as guaranteed visible,
        and the result is reported the same way. That is the same rule
        set_widget_visibility is written to.
        """
        try:
            v = float(opacity)
        except (TypeError, ValueError):
            raise VrxRuntimeError("OPACITY_INVALID",
                                  "opacity must be a number 0.0..1.0") from None
        if not (0.0 <= v <= 1.0):
            raise VrxRuntimeError("OPACITY_INVALID",
                                  f"opacity must be 0.0..1.0, got {v}")
        return self.call("set_map_opacity", widget_id=widget_id,
                         opacity=int(round(v * 255.0)))

    def set_widget_refresh(self, widget_id, hz):
        self._uncarried("set_widget_refresh", "Refresh rate")

    def set_map_dataset(self, widget_id, dataset):
        self._uncarried("set_map_dataset", "Dataset selection")


def probe(host: str, port: int = DEFAULT_PORT, *, source_ip: str | None = None,
          timeout: float = DEFAULT_TIMEOUT, readiness_guard=None) -> dict:
    """Is a bridge there, and what does it say it can do? Read-only; writes nothing."""
    adapter = VrxRuntimeAdapter(host, port, source_ip=source_ip, timeout=timeout, readiness_guard=readiness_guard)
    out = {"host": host, "port": port, "source_ip": source_ip,
           "reachable": False, "version": None, "capabilities": None,
           "display": None, "error": None, "message": None}
    try:
        caps = adapter.call("get_capabilities")
    except VrxRuntimeError as e:
        out["error"], out["message"] = e.code, str(e)
        return out
    out["reachable"] = True
    out["version"] = caps.get("version")
    out["capabilities"] = {k: caps.get(k) for k in CAPABILITY_MAP if k in caps}
    try:
        mode = adapter.call("get_display_mode")
        out["display"] = ({"width": mode.get("width"), "height": mode.get("height"),
                           "source": mode.get("source")}
                          if mode.get("resolution_known") is True
                          else {"resolution_known": False, "source": mode.get("source")})
    except VrxRuntimeError as e:
        # A bridge that answers capabilities but not display mode is still usable for
        # zoom; report the gap rather than failing the whole probe.
        out["display"] = {"resolution_known": False, "error": e.code}
    if readiness_guard:
        try:
            readiness_guard.check()
        except readiness.ReadinessError as exc:
            out.update(reachable=False,version=None,capabilities=None,display=None,error=exc.code,message=str(exc))
    return out
