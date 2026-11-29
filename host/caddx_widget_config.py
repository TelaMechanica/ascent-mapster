"""
Versioned widget configuration, and the interface a VRX runtime must satisfy.

`caddx_display_profiles` owns the target screen and the arithmetic. This module owns
the *document* an operator authors, and the boundary between the editor and whatever
transport eventually carries a change to the unit.

The separation matters (§15): map dataset management, widget presentation and the map
runtime are three concerns. This file is presentation only -- x/y/w/h, opacity,
visibility, refresh -- plus the map *settings* the widget carries. It builds no map,
transfers no file and knows no protocol.

**Nothing here writes to a device.** `RuntimeAdapter` defines the editor contract.
`NullAdapter` refuses live calls; caddx_vrx_runtime supplies the installed-bridge
implementation. The planner consumes injected operation verdicts without owning a
transport, evidence cache or device state.
"""
from __future__ import annotations

import json
from dataclasses import dataclass, field

import caddx_display_profiles as dp

SCHEMA_VERSION = 1
SCHEMA = "ascent.widget_layout.v1"

WIDGET_TYPES = ("map", "picker")
REFRESH_HZ_RANGE = (1, 30)


class WidgetConfigError(ValueError):
    def __init__(self, code: str, message: str, evidence: dict | None = None):
        super().__init__(message)
        self.code = code
        self.evidence = evidence or {}


def _num(value, lo, hi, name, integer=False):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise WidgetConfigError("FIELD_NOT_NUMERIC", f"{name} must be a number, got {value!r}")
    if not (lo <= value <= hi):
        raise WidgetConfigError("FIELD_OUT_OF_RANGE", f"{name} must be {lo}..{hi}, got {value}")
    return int(value) if integer else float(value)


@dataclass
class DisplaySettings:
    opacity: float = 1.0
    refresh_hz: int = 15
    hide_during_system_menu: bool = True

    def validate(self) -> None:
        _num(self.opacity, 0.0, 1.0, "display.opacity")
        _num(self.refresh_hz, *REFRESH_HZ_RANGE, name="display.refresh_hz", integer=True)

    def as_dict(self) -> dict:
        return {"opacity": self.opacity, "refresh_hz": self.refresh_hz,
                "hide_during_system_menu": self.hide_during_system_menu}


@dataclass
class MapSettings:
    """
    What the map widget shows. Deliberately NOT a zoom *range*: the engine discovers
    the levels present in the loaded database, so a range stored here would be a
    second, stale copy of a fact the database already carries.
    """
    dataset: str = "default"
    default_zoom: int | None = None
    show_scale: bool = True
    show_aircraft: bool = True
    show_waypoints: bool = True
    show_external_objects: bool = True

    def validate(self) -> None:
        if not isinstance(self.dataset, str) or not self.dataset.strip():
            raise WidgetConfigError("DATASET_EMPTY", "map.dataset must be a non-empty name")
        if self.default_zoom is not None:
            _num(self.default_zoom, 0, 22, "map.default_zoom", integer=True)

    def as_dict(self) -> dict:
        return {"dataset": self.dataset, "default_zoom": self.default_zoom,
                "show_scale": self.show_scale, "show_aircraft": self.show_aircraft,
                "show_waypoints": self.show_waypoints,
                "show_external_objects": self.show_external_objects}


@dataclass
class Widget:
    id: str
    type: str = "map"
    enabled: bool = True
    display_profile: str = "custom-1920x1080"
    geometry: dp.Geometry = field(default_factory=lambda: dp.Geometry(0, 0, 640, 360))
    display: DisplaySettings = field(default_factory=DisplaySettings)
    map: MapSettings = field(default_factory=MapSettings)

    def validate(self, profile: dp.DisplayProfile | None = None) -> dict:
        if not isinstance(self.id, str) or not self.id.strip():
            raise WidgetConfigError("WIDGET_ID_EMPTY", "a widget needs an id")
        if self.type not in WIDGET_TYPES:
            raise WidgetConfigError("WIDGET_TYPE_UNKNOWN",
                                    f"type must be one of {WIDGET_TYPES}, got {self.type!r}")
        self.display.validate()
        self.map.validate()
        if profile is None:
            return {"ok": True, "warnings": [], "geometry_checked": False}
        check = dp.validate_geometry(self.geometry, profile)
        return {"ok": check["ok"], "warnings": check["warnings"],
                "clipped": check["clipped"], "geometry_checked": True}

    def as_dict(self, profile: dp.DisplayProfile | None = None) -> dict:
        d = {"schema_version": SCHEMA_VERSION, "id": self.id, "type": self.type,
             "enabled": self.enabled, "display_profile": self.display_profile,
             "geometry_px": self.geometry.as_dict(),
             "display": self.display.as_dict(), "map": self.map.as_dict()}
        # Normalized geometry is emitted only where it MEANS something. Without an
        # established resolution there is nothing to normalise against, and writing a
        # placeholder would be inventing the very number this project refuses to guess.
        if profile is not None and profile.usable:
            d["geometry_norm"] = dp.to_normalized(self.geometry, profile)
        return d


@dataclass
class Layout:
    """One authored screen. Versioned, because it will outlive this schema."""
    display_profile: str = "custom-1920x1080"
    widgets: list = field(default_factory=list)

    def as_dict(self, profile: dp.DisplayProfile | None = None) -> dict:
        return {"schema": SCHEMA, "schema_version": SCHEMA_VERSION,
                "display_profile": self.display_profile,
                "widgets": [w.as_dict(profile) for w in self.widgets]}

    def to_json(self, profile: dp.DisplayProfile | None = None) -> str:
        return json.dumps(self.as_dict(profile), indent=2, sort_keys=True)


def widget_from_dict(d: dict) -> Widget:
    if not isinstance(d, dict):
        raise WidgetConfigError("WIDGET_NOT_OBJECT", "a widget must be an object")
    ver = d.get("schema_version", SCHEMA_VERSION)
    if not isinstance(ver, int) or ver > SCHEMA_VERSION:
        raise WidgetConfigError(
            "SCHEMA_TOO_NEW",
            f"widget schema_version {ver!r} is newer than this build understands "
            f"({SCHEMA_VERSION}). Refusing rather than reading it with the wrong rules.",
            {"found": ver, "supported": SCHEMA_VERSION})
    g = d.get("geometry_px")
    if not isinstance(g, dict) or not all(k in g for k in ("x", "y", "w", "h")):
        raise WidgetConfigError("GEOMETRY_MISSING",
                                "a widget needs geometry_px with x, y, w and h")
    for k in ("x", "y", "w", "h"):
        if isinstance(g[k], bool) or not isinstance(g[k], int):
            raise WidgetConfigError("GEOMETRY_NOT_INTEGER",
                                    f"geometry_px.{k} must be an integer, got {g[k]!r}")
    disp = d.get("display") or {}
    mp = d.get("map") or {}
    w = Widget(
        id=d.get("id", ""), type=d.get("type", "map"),
        enabled=bool(d.get("enabled", True)),
        display_profile=d.get("display_profile", "custom-1920x1080"),
        geometry=dp.Geometry(g["x"], g["y"], g["w"], g["h"]),
        display=DisplaySettings(
            opacity=disp.get("opacity", 1.0),
            refresh_hz=disp.get("refresh_hz", 15),
            hide_during_system_menu=bool(disp.get("hide_during_system_menu", True))),
        map=MapSettings(
            dataset=mp.get("dataset", "default"),
            default_zoom=mp.get("default_zoom"),
            show_scale=bool(mp.get("show_scale", True)),
            show_aircraft=bool(mp.get("show_aircraft", True)),
            show_waypoints=bool(mp.get("show_waypoints", True)),
            show_external_objects=bool(mp.get("show_external_objects", True))))
    w.validate()
    return w


def layout_from_dict(d: dict) -> Layout:
    if not isinstance(d, dict):
        raise WidgetConfigError("LAYOUT_NOT_OBJECT", "a layout must be an object")
    ver = d.get("schema_version", SCHEMA_VERSION)
    if not isinstance(ver, int) or ver > SCHEMA_VERSION:
        raise WidgetConfigError("SCHEMA_TOO_NEW",
                                f"layout schema_version {ver!r} is newer than this build "
                                f"understands ({SCHEMA_VERSION})", {"found": ver})
    widgets = d.get("widgets")
    if not isinstance(widgets, list):
        raise WidgetConfigError("WIDGETS_NOT_LIST", "layout.widgets must be a list")
    return Layout(display_profile=d.get("display_profile", "custom-1920x1080"),
                  widgets=[widget_from_dict(w) for w in widgets])


def migrate_layout(layout: Layout, src: dp.DisplayProfile, dst: dp.DisplayProfile,
                   mode: str = "scale") -> dict:
    """
    Move a whole layout to another display, reporting exactly what happened to each
    widget. The caller chooses the rule; nothing rescales silently.
    """
    moved, notes = [], []
    for w in layout.widgets:
        r = dp.adapt_geometry(w.geometry, src, dst, mode=mode)
        nw = Widget(id=w.id, type=w.type, enabled=w.enabled, display_profile=dst.id,
                    geometry=r["geometry"], display=w.display, map=w.map)
        moved.append(nw)
        notes.append({"id": w.id, "from": r["from"]["px"], "to": r["geometry_px"],
                      "warnings": r["warnings"], "clipped": r["clipped"]})
    return {"layout": Layout(display_profile=dst.id, widgets=moved),
            "mode": mode, "from_profile": src.id, "to_profile": dst.id,
            "widgets": notes,
            "any_clipped": any(n["clipped"] for n in notes),
            "note": (f"{len(moved)} widget(s) moved from {src.width}×{src.height} to "
                     f"{dst.width}×{dst.height} using '{mode}'.")}


# --------------------------------------------------------------------------- #
# The runtime adapter boundary
# --------------------------------------------------------------------------- #

class RuntimeAdapter:
    """
    What a VRX runtime must provide for the editor to apply a layout live.

    The editor depends on THIS, never on a transport. A versioned config file plus a
    notification, a Unix socket, a management endpoint or a small daemon can each
    satisfy it without the GUI knowing which was chosen.

    Every method raises by default. An adapter that has not implemented an operation
    must say so rather than return a success the operator cannot verify.
    """
    name = "abstract"

    def get_capabilities(self) -> dp.Capabilities:
        raise NotImplementedError("get_capabilities")

    def get_display_profile(self) -> dp.DisplayProfile:
        raise NotImplementedError("get_display_profile")

    def get_widget_state(self, widget_id: str) -> dict:
        raise NotImplementedError("get_widget_state")

    def set_widget_geometry(self, widget_id: str, g: dp.Geometry) -> dict:
        raise NotImplementedError("set_widget_geometry")

    def set_widget_visibility(self, widget_id: str, visible: bool) -> dict:
        raise NotImplementedError("set_widget_visibility")

    def set_widget_opacity(self, widget_id: str, opacity: float) -> dict:
        raise NotImplementedError("set_widget_opacity")

    def set_widget_refresh(self, widget_id: str, hz: int) -> dict:
        raise NotImplementedError("set_widget_refresh")

    def set_map_dataset(self, widget_id: str, dataset: str) -> dict:
        raise NotImplementedError("set_map_dataset")

    def set_map_zoom(self, widget_id: str, zoom: int) -> dict:
        raise NotImplementedError("set_map_zoom")


class NullAdapter(RuntimeAdapter):
    """
    The only adapter that exists today.

    It reports no capabilities and refuses every live call, which is the truthful
    state: the VRX shim has not demonstrated widget positioning or resize, and no
    configuration transport has been agreed. The editor is fully usable against it --
    author, validate, save, migrate -- and simply cannot apply.
    """
    name = "null"

    REASON = ("No VRX runtime configuration transport is connected. The layout editor "
              "works offline: author, validate, save and migrate are all available. "
              "Applying a layout to a unit needs a runtime adapter, and none exists "
              "yet -- see docs/WIDGET_LAYOUT.md.")

    def get_capabilities(self) -> dp.Capabilities:
        return dp.Capabilities()

    def get_display_profile(self) -> dp.DisplayProfile:
        raise WidgetConfigError("NO_RUNTIME_ADAPTER", self.REASON)

    def _refuse(self, op: str):
        raise WidgetConfigError("NO_RUNTIME_ADAPTER", self.REASON, {"operation": op})

    def get_widget_state(self, widget_id): self._refuse("get_widget_state")
    def set_widget_geometry(self, widget_id, g): self._refuse("set_widget_geometry")
    def set_widget_visibility(self, widget_id, visible): self._refuse("set_widget_visibility")
    def set_widget_opacity(self, widget_id, opacity): self._refuse("set_widget_opacity")
    def set_widget_refresh(self, widget_id, hz): self._refuse("set_widget_refresh")
    def set_map_dataset(self, widget_id, dataset): self._refuse("set_map_dataset")
    def set_map_zoom(self, widget_id, zoom): self._refuse("set_map_zoom")


ACTIVE_ADAPTER: RuntimeAdapter = NullAdapter()


def apply_plan(widget: Widget, caps: dp.Capabilities, operation_readiness=None) -> dict:
    """
    What could actually be applied live for this widget, and what could not, and why.

    This is what the editor shows beside Apply. Each blocked action names the
    capability that blocks it, so "greyed out" is never unexplained.
    """
    wanted = [("move", "Position"), ("resize", "Size"), ("opacity", "Opacity"),
              ("menu_hide", "Hide during system menus"), ("zoom", "Default zoom"),
              ("dataset", "Map dataset")]
    if widget.type == "picker":
        wanted = wanted[:2]
    allowed, blocked = [], []
    for action, label in wanted:
        why = caps.blocking(action)
        gate = dp.gate_state(action, caps)
        entry = {"action": action, "label": label, "state": gate["state"],
                 "capability": gate["capability"],
                 "proven_on_hardware": gate["proven_on_hardware"],
                 "evidence": gate["evidence"]}
        verdict = (operation_readiness or {}).get(action)
        if verdict is not None:
            entry['runtime_readiness'] = verdict
            if verdict.get('may_proceed') is not True:
                why = verdict.get('message') or 'Operation readiness is unknown.'
                if entry['state'] == dp.GATE_AVAILABLE:
                    entry['state'] = dp.GATE_AWAITING_TRANSPORT
        if why:
            entry["reason"] = why
        (blocked if why else allowed).append(entry)
    # Two reasons an action can be blocked, and they are not the same news. One is
    # waiting for a transport to carry a proven mechanism; the other has never been
    # shown to work at all. Counting them separately is what lets the editor avoid
    # calling runtime zoom experimental because widget move is unproven.
    awaiting = [b for b in blocked if b["state"] == dp.GATE_AWAITING_TRANSPORT]
    unproven = [b for b in blocked if b["state"] == dp.GATE_NOT_PROVEN]
    return {"widget": widget.id, "can_apply": bool(allowed),
            "allowed": allowed, "blocked": blocked,
            "awaiting_transport": awaiting, "not_proven": unproven,
            "adapter": ACTIVE_ADAPTER.name,
            "note": (("Each action requires its own executor, current receiver evidence and "
                      "mechanism qualification; availability does not verify physical output.")
                     if operation_readiness is not None else ("Blocked actions are capability-gated, not unimplemented in this "
                     "editor. A capability becomes true when a bench run proves it.")),
            "transport_note": (("Action-specific readiness is shown on each row. Missing or stale "
                 "evidence is not proof that an operation is unsupported. Design and save remain local.")
                if operation_readiness is not None else (
                f"{len(awaiting)} action(s) are proven on the VRX and waiting only on a "
                f"runtime transport; {len(unproven)} have not been demonstrated on "
                "hardware at all. Design and save work for both."))}
