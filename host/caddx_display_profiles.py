"""
Display profiles and widget geometry for the VRX screen-layout editor.

A layout is authored against a *target display*, not against the window the editor
happens to be drawn in. This module owns that target: its resolution, its safe area,
what its runtime can actually do, and how a layout moves between two of them.

Three rules shape everything here.

1. **No resolution is invented.** A profile whose geometry this project has not
   established is marked ``resolution_known = False`` and carries no width or height
   until an operator supplies one or a connected VRX reports it. Guessing a panel size
   produces a layout that is silently wrong on the only screen that matters.

2. **Capabilities describe what is PROVEN, not what is planned.** ``widget_position``
   and ``widget_resize`` are False everywhere, because the VRX shim logged
   ``QWidget::move NOT resolved`` and no positioning mechanism has been demonstrated on
   hardware. A capability flips to True when a bench run proves it, not when the code
   to use it is written.

3. **Pixels are authoritative, normalized coordinates are the migration path.** A
   layout authored for an exact profile is stored in that profile's pixels. The
   normalized form exists so the same layout can be *offered* on a different display,
   and moving it is always an explicit, named choice -- never a silent rescale.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field, asdict

SCHEMA = "ascent.display_profiles.v1"

# Snapping targets the editor offers. Not a constraint on stored geometry.
GRID_SIZES = (1, 4, 8, 16, 32)
DEFAULT_GRID = 8


class ProfileError(ValueError):
    def __init__(self, code: str, message: str, evidence: dict | None = None):
        super().__init__(message)
        self.code = code
        self.evidence = evidence or {}


# --------------------------------------------------------------------------- #
# Capability provenance
#
# `Capabilities` answers "what does THIS connected runtime offer right now". That is
# not the same question as "has this project ever demonstrated the mechanism on
# hardware", and collapsing the two mislabels real work.
#
# Concretely: runtime zoom IS hardware-proven on the bench VRX -- the engine writes
# through /tmp/ascent_map_zoom, clamps to the levels present in the loaded database,
# and the physical display repaints. Widget positioning is NOT: the shim logged
# `QWidget::move NOT resolved`. With no adapter connected both flags read False, and
# a UI driven by the flag alone would show them identically -- calling a proven
# feature experimental and an unproven one merely unavailable.
#
# So provenance is recorded separately, and the two combine into three states:
#
#   available          - the connected runtime offers it; live apply is real
#   awaiting_transport - proven on hardware, but nothing is connected to drive it
#   not_proven         - never demonstrated; design and save only
#
# A `proven` entry moves to True on bench evidence, never on written code.
# --------------------------------------------------------------------------- #

GATE_AVAILABLE = "available"
GATE_AWAITING_TRANSPORT = "awaiting_transport"
GATE_NOT_PROVEN = "not_proven"

CAPABILITY_PROVENANCE = {
    "supports_custom_widgets": {
        "proven": True,
        "evidence": "The map widget renders on the physical VRX display through the "
                    "GlassesUI shim; redraw was fixed in Phase2B.",
    },
    "dynamic_zoom": {
        "proven": True,
        "evidence": "Live zoom changes repaint the physical display. The engine "
                    "discovers the zoom levels in the active database and clamps to "
                    "them, so no level range is asserted here.",
    },
    "widget_position": {
        "proven": True,
        "evidence": "Hardware-proven 2026-10-03 (Phase2D, shim ff88813f...). Seven "
                    "of seven cases: four corners, centre, and both clamp limits, "
                    "verified from the unit's own composited video with no restart "
                    "of GlassesUI, the map engine or ar_ldy_gnd. The old "
                    "`QWidget::move NOT resolved` log was correct but misread: "
                    "move(int,int) is inline in qwidget.h and is exported by no Qt "
                    "build. The exported setGeometry(const QRect&) resolves, and is "
                    "the same form GlassesUI itself imports.",
    },
    "widget_resize": {
        "proven": True,
        "evidence": "Hardware-proven 2026-10-03 (Phase2E, engine 7211d573... / shim "
                    "c9b6d861..., frame contract v3). Five geometries -- 320x180, "
                    "480x270, 600x340, 800x450, 1024x576 -- each with a byte-exact "
                    "frame file and the map verified rendered at that size. "
                    "sigbus=0, torn_retries=0, seq_regress=0. Sizes above 1024x576 "
                    "are NOT proven; 1920x1080 in particular is untested and costs "
                    "materially more tmpfs.",
    },
    "opacity": {
        "proven": False,
        "evidence": "Implemented end to end 2026-10-10 and NOT yet seen on "
                    "hardware. The bridge carries set_map_opacity, the engine "
                    "stamps the alpha byte of every published pixel, and the "
                    "default 255 is byte-identical to what shipped. Two things "
                    "between that and a visible result are unsettled: the "
                    "overlay must run ARGB32 (ASCENT_OVERLAY_FMT=argb32) or Qt "
                    "straight-copies the pixels and never reads alpha; and what "
                    "shows through is whatever the display controller "
                    "composites beneath the Qt UI plane, which on a Rockchip "
                    "fb0 is not the surface the FPV video is on. So this may "
                    "read as see-through-to-video or see-through-to-black and "
                    "only the bench distinguishes them. Stays False until it "
                    "has been looked at.",
    },
    "menu_hide": {
        "proven": True,
        "evidence": "Hardware-proven 2026-10-03 (Phase2C-rev, Gate 3, shim "
                    "0ae982b9...). Opening "
                    "the stock menu hides the map; closing it restores the map; "
                    "map_hides=1 map_shows=1 with no false positives at rest. The "
                    "earlier layering defect was real and is fixed: GlassesUI shows "
                    "its menu as a plain QWidget, so activeWindow/activePopupWidget/"
                    "activeModalWidget could never see it. The shim now interposes "
                    "QWidget show/hide/setVisible and watches what the host does.",
    },
    "map_datasets": {
        # Deliberately False. Loading a SQLite package IS proven, but only through the
        # documented stop-engine / atomic-rename / restart-engine sequence. Switching
        # dataset by a live call is a different mechanism and has not been shown.
        "proven": False,
        "evidence": "SQLite package loading is proven, but only via the deploy "
                    "sequence (stop the map engine, rename, restart). Selecting a "
                    "dataset through a live call has not been demonstrated.",
    },
}

# Which capability flag governs which editor action. One table, used by both
# `Capabilities.blocking` and `gate_state`, so the two cannot drift apart.
ACTION_CAPABILITY = {
    "move": "widget_position",
    "resize": "widget_resize",
    "opacity": "opacity",
    "menu_hide": "menu_hide",
    "zoom": "dynamic_zoom",
    "dataset": "map_datasets",
}

#: What each action is called in a sentence addressed to an operator.
ACTION_NOUN = {
    "move": "live widget positioning",
    "resize": "live widget resizing",
    "opacity": "opacity control",
    "menu_hide": "menu-aware presentation",
    "zoom": "live zoom",
    "dataset": "live dataset selection",
}


def block_reason(action: str) -> str:
    """Why `action` cannot be applied live, composed from ONE source of truth.

    There used to be a second one. `Capabilities.BLOCK_REASON` held a hand-written
    sentence per action, and three of them had gone stale against
    CAPABILITY_PROVENANCE in the same file:

      * move   -- "has not demonstrated a safe widget-move mechanism
                   (QWidget::move NOT resolved)", while the provenance records
                   widget_position hardware-proven on 2026-10-03, seven of seven
                   cases, and says in as many words that the `QWidget::move NOT
                   resolved` log "was correct but misread". The refusal string was
                   repeating the misreading its own evidence entry corrects.
      * resize -- "has never been demonstrated on hardware", against five proven
                   geometries.
      * menu_hide -- "the custom map still draws above stock system menus. This is
                   a known defect on the unit", against an entry recording that the
                   layering defect "was real and is fixed".

    Telling an operator that a hardware-proven mechanism was never demonstrated is
    the exact failure CAPABILITY_PROVENANCE was introduced to prevent, so the fix
    is structural rather than three reworded strings: the reason is now DERIVED, and
    a future capability cannot drift from its evidence because there is nowhere for
    it to drift to.

    Two facts, stated separately and neither inferred from the other:

      1. the gate -- no connected target reports the capability. True whether
         nothing is connected at all or a bridge is connected and reports it
         false; `Capabilities` cannot tell those apart, so this says only what is
         common to both rather than guessing which one applies.
      2. the provenance -- whether the MECHANISM is proven, in its own words.

    Keeping them apart is what stops "this target cannot do it" being read as
    "this cannot be done", which is how the three stale strings read.
    """
    flag = ACTION_CAPABILITY.get(action)
    if flag is None:
        raise ProfileError("UNKNOWN_ACTION", f"no capability governs {action!r}")
    noun = ACTION_NOUN.get(action, action)
    prov = CAPABILITY_PROVENANCE.get(flag) or {}
    evidence = str(prov.get("evidence") or "").strip()
    head = (f"No connected target reports {noun}, so it cannot be applied live. "
            f"Editing and saving are unaffected.")
    if prov.get("proven"):
        return (f"{head} The mechanism itself is proven on the VRX, so this "
                f"describes the connected target and not the feature: {evidence}")
    return f"{head} {evidence}" if evidence else head


def capability_proven(flag: str) -> bool:
    """Has this project demonstrated the mechanism on hardware at all?"""
    return bool(CAPABILITY_PROVENANCE.get(flag, {}).get("proven"))


def gate_state(action: str, caps: "Capabilities") -> dict:
    """
    The three-state verdict for one editor action.

    `awaiting_transport` exists so the UI can say "this works on the VRX; nothing is
    connected to drive it" instead of the flatly wrong "experimental".
    """
    flag = ACTION_CAPABILITY.get(action)
    if flag is None:
        raise ProfileError("UNKNOWN_ACTION", f"no capability governs {action!r}")
    prov = CAPABILITY_PROVENANCE.get(flag, {})
    if getattr(caps, flag):
        state = GATE_AVAILABLE
    elif prov.get("proven"):
        state = GATE_AWAITING_TRANSPORT
    else:
        state = GATE_NOT_PROVEN
    return {"action": action, "capability": flag, "state": state,
            "proven_on_hardware": bool(prov.get("proven")),
            "evidence": prov.get("evidence", "")}


@dataclass(frozen=True)
class Capabilities:
    """
    What a display's runtime can actually do.

    Every default here is the conservative one. The editor gates live actions on these,
    and a False value must mean "not demonstrated on hardware" rather than "not
    implemented yet in the GUI" -- the operator cannot tell the difference from the
    screen, so the flag has to mean the stronger thing.
    """
    supports_custom_widgets: bool = False
    # Both hardware-proven 2026-10-03. move(int,int) is inline in qwidget.h and is
    # exported by no Qt build, which is what the old "NOT resolved" log meant; the
    # exported QRect/QSize forms resolve and work.
    widget_position: bool = False      # default False: the DEVICE must assert it
    widget_resize: bool = False        # default False: the DEVICE must assert it
    opacity: bool = False
    menu_hide: bool = False            # stock menus are still obscured -- known defect
    # The manual SHOW / HIDE MAP escape hatch. Default False and asserted by the
    # DEVICE, like position and resize: a bridge too old to carry the command
    # must not be offered a control that silently does nothing.
    widget_visibility: bool = False
    dynamic_zoom: bool = False
    map_datasets: bool = False

    def as_dict(self) -> dict:
        return asdict(self)

    def blocking(self, action: str) -> str | None:
        """Why `action` cannot be applied live, or None if it can."""
        flag = ACTION_CAPABILITY.get(action)
        if flag is None:
            raise ProfileError("UNKNOWN_ACTION", f"no capability governs {action!r}")
        return None if getattr(self, flag) else block_reason(action)


@dataclass(frozen=True)
class SafeArea:
    left: int = 0
    top: int = 0
    right: int = 0
    bottom: int = 0

    def as_dict(self) -> dict:
        return asdict(self)


@dataclass
class DisplayProfile:
    id: str
    name: str
    width: int | None = None
    height: int | None = None
    orientation: str = "landscape"
    safe_area: SafeArea | None = None
    capabilities: Capabilities = field(default_factory=Capabilities)
    resolution_known: bool = True
    source: str = "builtin"          # builtin | detected | custom
    note: str = ""

    def __post_init__(self):
        if self.resolution_known:
            for v, n in ((self.width, "width"), (self.height, "height")):
                if not isinstance(v, int) or v <= 0:
                    raise ProfileError("PROFILE_BAD_SIZE",
                                       f"{self.id}: {n} must be a positive integer")
            if self.safe_area is None:
                self.safe_area = SafeArea(0, 0, self.width, self.height)
        elif self.width or self.height:
            raise ProfileError(
                "PROFILE_SIZE_WITHOUT_EVIDENCE",
                f"{self.id}: a profile with resolution_known=False must carry no size. "
                "An invented panel resolution produces a layout that is wrong on the "
                "only screen that matters.")

    @property
    def usable(self) -> bool:
        return bool(self.resolution_known and self.width and self.height)

    def describe(self) -> dict:
        d = {"id": self.id, "name": self.name, "orientation": self.orientation,
             "resolution_known": self.resolution_known, "source": self.source,
             "usable": self.usable, "note": self.note,
             "capabilities": self.capabilities.as_dict()}
        if self.usable:
            d.update({"width": self.width, "height": self.height,
                      "safe_area": self.safe_area.as_dict(),
                      "label": f"{self.width}×{self.height}"})
        else:
            d["label"] = "RESOLUTION NOT ESTABLISHED"
        return d


# --------------------------------------------------------------------------- #
# The built-in set
#
# Only one resolution appears below, and it is the one an operator supplies rather
# than one this project measured. Every named Ascent variant is present so it can be
# SELECTED, and every one of them is resolution_known=False until a connected unit
# reports its mode or an operator enters it. The alternative -- guessing -- is how a
# layout ends up authored against a screen that does not exist.
# --------------------------------------------------------------------------- #

def _builtin() -> list:
    unknown = ("Resolution not established by this project. Connect the unit and "
               "auto-detect, or enter it as a custom profile.")
    return [
        DisplayProfile(id="auto", name="Auto-detect from connected VRX",
                       resolution_known=False, source="builtin",
                       note="Uses the active display mode reported by the connected VRX."),
        DisplayProfile(id="ascent-max-vrx", name="Ascent MAX VRX",
                       resolution_known=False, source="builtin", note=unknown),
        DisplayProfile(id="ascent-industrial-vrx", name="Ascent Industrial VRX",
                       resolution_known=False, source="builtin", note=unknown),
        DisplayProfile(id="ascent-pro-vrx", name="Ascent Pro VRX",
                       resolution_known=False, source="builtin", note=unknown),
        DisplayProfile(id="custom-1920x1080", name="Custom 1920×1080",
                       width=1920, height=1080, source="builtin",
                       note="A generic 1080p target for authoring. Not a claim about "
                            "any Ascent panel."),
    ]


BUILTIN_PROFILES = _builtin()


def profiles(extra: list | None = None) -> list:
    return list(BUILTIN_PROFILES) + list(extra or [])


def get_profile(profile_id: str, extra: list | None = None) -> DisplayProfile:
    for p in profiles(extra):
        if p.id == profile_id:
            return p
    raise ProfileError("PROFILE_UNKNOWN", f"no display profile {profile_id!r}",
                       {"available": [p.id for p in profiles(extra)]})


def custom_profile(width: int, height: int, name: str | None = None,
                   caps: Capabilities | None = None) -> DisplayProfile:
    """An operator-supplied resolution. Capabilities stay conservative unless given."""
    for v, n in ((width, "width"), (height, "height")):
        if not isinstance(v, int) or not (1 <= v <= 16384):
            raise ProfileError("PROFILE_BAD_SIZE", f"{n} must be 1..16384, got {v!r}")
    return DisplayProfile(id=f"custom-{width}x{height}",
                          name=name or f"Custom {width}×{height}",
                          width=width, height=height, source="custom",
                          capabilities=caps or Capabilities(),
                          orientation="landscape" if width >= height else "portrait")


def detected_profile(width: int, height: int, caps: Capabilities,
                     name: str = "Detected display") -> DisplayProfile:
    """A profile built from what a connected VRX actually reported."""
    p = custom_profile(width, height, name=name, caps=caps)
    p.id = "detected"
    p.source = "detected"
    p.note = "Reported by the connected VRX."
    return p


# --------------------------------------------------------------------------- #
# Geometry
# --------------------------------------------------------------------------- #

@dataclass(frozen=True)
class Geometry:
    """Widget rectangle in a profile's native pixels."""
    x: int
    y: int
    w: int
    h: int

    def as_dict(self) -> dict:
        return {"x": self.x, "y": self.y, "w": self.w, "h": self.h}

    @property
    def right(self) -> int:
        return self.x + self.w

    @property
    def bottom(self) -> int:
        return self.y + self.h


def validate_geometry(g: Geometry, profile: DisplayProfile, *, allow_offscreen=False) -> dict:
    """
    Check a rectangle against a profile. Returns findings; raises only on nonsense.

    Being partly outside the safe area is a WARNING, not an error -- an operator may
    deliberately bleed a widget to an edge, and refusing that would be the tool
    overruling them. Being entirely off the panel is an error, because it cannot be
    what anyone meant.
    """
    if not profile.usable:
        raise ProfileError("PROFILE_NOT_USABLE",
                           f"{profile.id} has no established resolution, so geometry "
                           "cannot be validated against it")
    for v, n in ((g.w, "w"), (g.h, "h")):
        if not isinstance(v, int) or v <= 0:
            raise ProfileError("GEOMETRY_EMPTY", f"{n} must be a positive integer, got {v!r}")
    for v, n in ((g.x, "x"), (g.y, "y")):
        if not isinstance(v, int):
            raise ProfileError("GEOMETRY_NOT_INTEGER", f"{n} must be an integer, got {v!r}")

    W, H = profile.width, profile.height
    fully_off = g.right <= 0 or g.bottom <= 0 or g.x >= W or g.y >= H
    if fully_off and not allow_offscreen:
        raise ProfileError("GEOMETRY_OFFSCREEN",
                           f"{g.as_dict()} lies entirely outside {W}×{H}",
                           {"profile": profile.id})

    sa = profile.safe_area
    warnings = []
    if g.x < 0 or g.y < 0 or g.right > W or g.bottom > H:
        warnings.append("Extends past the panel edge and will be clipped.")
    if g.x < sa.left or g.y < sa.top or g.right > sa.right or g.bottom > sa.bottom:
        warnings.append("Extends outside the safe area.")
    if g.w > W or g.h > H:
        warnings.append("Larger than the panel.")
    return {"ok": not warnings, "warnings": warnings,
            "clipped": g.x < 0 or g.y < 0 or g.right > W or g.bottom > H}


def clamp_to_profile(g: Geometry, profile: DisplayProfile) -> Geometry:
    """Move and shrink a rectangle to fit. Position yields before size."""
    if not profile.usable:
        raise ProfileError("PROFILE_NOT_USABLE", f"{profile.id} has no resolution")
    w = min(g.w, profile.width)
    h = min(g.h, profile.height)
    x = max(0, min(g.x, profile.width - w))
    y = max(0, min(g.y, profile.height - h))
    return Geometry(x, y, w, h)


def to_normalized(g: Geometry, profile: DisplayProfile) -> dict:
    if not profile.usable:
        raise ProfileError("PROFILE_NOT_USABLE", f"{profile.id} has no resolution")
    W, H = profile.width, profile.height
    return {"x": round(g.x / W, 6), "y": round(g.y / H, 6),
            "w": round(g.w / W, 6), "h": round(g.h / H, 6)}


def from_normalized(norm: dict, profile: DisplayProfile) -> Geometry:
    if not profile.usable:
        raise ProfileError("PROFILE_NOT_USABLE", f"{profile.id} has no resolution")
    for k in ("x", "y", "w", "h"):
        if k not in norm or not isinstance(norm[k], (int, float)):
            raise ProfileError("NORMALIZED_INCOMPLETE", f"normalized geometry lacks {k!r}")
    W, H = profile.width, profile.height
    # Round half up so a round trip through the same profile is stable.
    return Geometry(int(math.floor(norm["x"] * W + 0.5)),
                    int(math.floor(norm["y"] * H + 0.5)),
                    max(1, int(math.floor(norm["w"] * W + 0.5))),
                    max(1, int(math.floor(norm["h"] * H + 0.5))))


# --------------------------------------------------------------------------- #
# Moving a layout between profiles
# --------------------------------------------------------------------------- #

ADAPT_MODES = ("keep_pixels", "scale", "recenter_fit")


def adapt_geometry(g: Geometry, src: DisplayProfile, dst: DisplayProfile,
                   mode: str = "scale") -> dict:
    """
    Move one rectangle from one display to another, by an explicitly named rule.

    There is deliberately no default that silently rescales without saying so: the
    caller picks a mode and the result reports what was done, what it produced and
    whether the outcome now needs attention.
    """
    if mode not in ADAPT_MODES:
        raise ProfileError("ADAPT_MODE_UNKNOWN", f"mode must be one of {ADAPT_MODES}")
    if not (src.usable and dst.usable):
        raise ProfileError("PROFILE_NOT_USABLE",
                           "both the source and target profile need an established "
                           "resolution before a layout can be moved between them")

    if mode == "keep_pixels":
        out = g
        note = (f"Kept exactly: {g.as_dict()} unchanged from {src.width}×{src.height} "
                f"to {dst.width}×{dst.height}.")
    elif mode == "scale":
        out = from_normalized(to_normalized(g, src), dst)
        note = (f"Scaled proportionally from {src.width}×{src.height} to "
                f"{dst.width}×{dst.height}.")
    else:  # recenter_fit
        sx, sy = dst.width / src.width, dst.height / src.height
        s = min(sx, sy)
        w = max(1, int(round(g.w * s)))
        h = max(1, int(round(g.h * s)))
        out = Geometry(int(round((dst.width - w) / 2)), int(round((dst.height - h) / 2)), w, h)
        note = (f"Fitted at the smaller axis scale ({s:.4f}) and centred on "
                f"{dst.width}×{dst.height}.")

    check = validate_geometry(out, dst, allow_offscreen=True)
    return {"mode": mode, "geometry": out, "geometry_px": out.as_dict(),
            "geometry_norm": to_normalized(out, dst),
            "from": {"profile": src.id, "px": g.as_dict()},
            "warnings": check["warnings"], "clipped": check["clipped"], "note": note}


def snap(value: int, grid: int) -> int:
    if grid not in GRID_SIZES:
        raise ProfileError("GRID_UNSUPPORTED", f"grid must be one of {GRID_SIZES}")
    return int(round(value / grid)) * grid


def snap_geometry(g: Geometry, grid: int = DEFAULT_GRID) -> Geometry:
    return Geometry(snap(g.x, grid), snap(g.y, grid),
                    max(grid, snap(g.w, grid)), max(grid, snap(g.h, grid)))
