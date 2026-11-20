"""Parse a KMZ/KML into a normalized map OVERLAY, host-side.

WHAT THIS IS, AND WHAT IT IS NOT. This ingests a .kmz (a zipped .kml, plus any
assets) into an "overlay"-kind package that the PACKAGE LIBRARY can list. It
extracts vector features -- Placemark Polygon / LineString / Point with their
colour and fill -- in WGS84 lon/lat, which is exactly the shape the map engine
already draws its own vector objects in.

IMPORTANT HONESTY. Ingesting is not rendering. Overlays do NOT display on the VRX
yet: that needs a map-engine (firmware) change to composite an overlay layer.
This module, and the library entry it produces, say so with a named pending
state. It never pretends an overlay is on the glasses.

RASTER KMZ (a <GroundOverlay> image draped on the map) is DETECTED and recorded
as a pending "raster overlay -- needs reproject+retile+engine", not dropped
silently and not retiled here (that is the firmware-track task).

Pure stdlib: zipfile + xml.etree. Fail-soft -- a malformed archive raises a
NAMED MapTileError, never a traceback at the operator.
"""
from __future__ import annotations

import json
import re
import zipfile
from pathlib import Path
from xml.etree import ElementTree as ET

try:
    if __package__:
        from .caddx_map_tiles import MapTileError
    else:
        from caddx_map_tiles import MapTileError
except Exception:                                    # pragma: no cover - import shim
    class MapTileError(RuntimeError):
        def __init__(self, code, message, evidence=None):
            super().__init__(message)
            self.code, self.message, self.evidence = code, message, evidence or {}

OVERLAY_SCHEMA = "ascent.map_overlay.v1"
_SAFE_NAME = re.compile(r"[^A-Za-z0-9._ -]+")


def _local(tag: str) -> str:
    """Tag without its XML namespace, so KML's default ns doesn't trip matching."""
    return tag.rsplit("}", 1)[-1] if "}" in tag else tag


def _findall_local(root, name: str):
    return [e for e in root.iter() if _local(e.tag) == name]


def _text(el) -> str:
    return (el.text or "").strip() if el is not None else ""


def _parse_coords(text: str):
    """KML coordinate string 'lon,lat[,alt] lon,lat[,alt] ...' -> [[lon,lat],...]."""
    pts = []
    for tok in (text or "").replace("\n", " ").split():
        parts = tok.split(",")
        if len(parts) >= 2:
            try:
                pts.append([float(parts[0]), float(parts[1])])
            except ValueError:
                continue
    return pts


def _first_child_text(el, name: str) -> str:
    for c in el.iter():
        if _local(c.tag) == name:
            return _text(c)
    return ""


def _styles(root) -> dict:
    """Map '#styleId' -> {'color':abgr_hex, 'fill':bool} from <Style> / <StyleMap>.

    KML colour is aabbggrr hex; we keep it as-is plus a convenience line colour.
    Best-effort: a missing style just yields defaults at draw time.
    """
    out = {}
    for st in _findall_local(root, "Style"):
        sid = st.get("id")
        if not sid:
            continue
        entry = {}
        for ls in _findall_local(st, "LineStyle"):
            c = _first_child_text(ls, "color")
            if c:
                entry["line_color"] = c
        for ps in _findall_local(st, "PolyStyle"):
            c = _first_child_text(ps, "color")
            if c:
                entry["fill_color"] = c
            f = _first_child_text(ps, "fill")
            if f != "":
                entry["fill"] = f not in ("0", "false", "False")
        out["#" + sid] = entry
    # StyleMap normal -> concrete style
    for sm in _findall_local(root, "StyleMap"):
        sid = sm.get("id")
        if not sid:
            continue
        normal = None
        for pair in _findall_local(sm, "Pair"):
            if _first_child_text(pair, "key") == "normal":
                normal = _first_child_text(pair, "styleUrl")
        if normal:
            out["#" + sid] = out.get(normal, {})
    return out


def parse_kml_text(xml_text: str) -> dict:
    """Parse KML text into normalized features. Raises MapTileError on bad XML."""
    try:
        root = ET.fromstring(xml_text)
    except ET.ParseError as e:
        raise MapTileError("KMZ_BAD_XML", f"the KML could not be parsed: {e}") from None

    doc_name = ""
    for d in _findall_local(root, "Document"):
        doc_name = _first_child_text(d, "name")
        break
    if not doc_name:
        for n in _findall_local(root, "name"):
            doc_name = _text(n)
            break

    styles = _styles(root)
    features = []
    for pm in _findall_local(root, "Placemark"):
        name = _first_child_text(pm, "name")
        style_ref = _first_child_text(pm, "styleUrl")
        style = styles.get(style_ref, {})
        for poly in _findall_local(pm, "Polygon"):
            ring = None
            for ob in _findall_local(poly, "outerBoundaryIs"):
                ring = _first_child_text(ob, "coordinates")
            if ring:
                features.append({"type": "polygon", "name": name,
                                 "coordinates": _parse_coords(ring), "style": style})
        for ls in _findall_local(pm, "LineString"):
            features.append({"type": "line", "name": name,
                             "coordinates": _parse_coords(_first_child_text(ls, "coordinates")),
                             "style": style})
        for pt in _findall_local(pm, "Point"):
            features.append({"type": "point", "name": name,
                             "coordinates": _parse_coords(_first_child_text(pt, "coordinates")),
                             "style": style})

    # Raster GroundOverlay(s): detected, recorded as pending -- NOT retiled here.
    rasters = []
    for go in _findall_local(root, "GroundOverlay"):
        href = ""
        for ic in _findall_local(go, "Icon"):
            href = _first_child_text(ic, "href")
        box = {}
        for llb in _findall_local(go, "LatLonBox"):
            for k in ("north", "south", "east", "west", "rotation"):
                v = _first_child_text(llb, k)
                if v:
                    try:
                        box[k] = float(v)
                    except ValueError:
                        pass
        rasters.append({"href": href, "latlonbox": box})

    pts = [c for f in features for c in f["coordinates"]]
    bounds = None
    if pts:
        lons = [p[0] for p in pts]
        lats = [p[1] for p in pts]
        bounds = {"west": min(lons), "east": max(lons),
                  "south": min(lats), "north": max(lats)}
    return {"name": doc_name, "features": features, "rasters": rasters,
            "bounds": bounds, "feature_count": len(features)}


def read_kmz(src_path) -> dict:
    """Open a .kmz (or raw .kml), return parse_kml_text(...) of its doc.kml."""
    src = Path(src_path)
    if not src.is_file():
        raise MapTileError("KMZ_NOT_FOUND", f"no file at {src}")
    data = src.read_bytes()
    if data[:2] == b"PK":                                # a zip -> KMZ
        try:
            with zipfile.ZipFile(src) as z:
                names = z.namelist()
                kml = next((n for n in names if n.lower() == "doc.kml"), None) \
                    or next((n for n in names if n.lower().endswith(".kml")), None)
                if not kml:
                    raise MapTileError("KMZ_NO_KML", "the .kmz contains no .kml document")
                xml_text = z.read(kml).decode("utf-8", "replace")
        except zipfile.BadZipFile:
            raise MapTileError("KMZ_BAD_ZIP", "the .kmz is not a valid archive") from None
    else:                                                # raw .kml
        xml_text = data.decode("utf-8", "replace")
    return parse_kml_text(xml_text)


def ingest_kmz_overlay(src_path, dest_dir) -> dict:
    """Ingest a .kmz/.kml as an 'overlay'-kind package in dest_dir.

    Writes <name>.overlay.json (schema ascent.map_overlay.v1). Returns the
    manifest dict. Raises MapTileError (named) on a bad file. Vector features are
    normalized to WGS84 lon/lat; raster GroundOverlays are recorded as pending.
    """
    parsed = read_kmz(src_path)
    src = Path(src_path)
    raw_name = parsed["name"] or src.stem
    raw_name = re.sub(r"\.(kmz|kml)$", "", raw_name, flags=re.I)
    name = _SAFE_NAME.sub("_", raw_name).strip(" ._-") or "overlay"
    if parsed["feature_count"] == 0 and not parsed["rasters"]:
        raise MapTileError("KMZ_EMPTY",
                           "no drawable features (polygon/line/point) or GroundOverlay "
                           "were found in the KMZ")
    raster_pending = bool(parsed["rasters"])
    doc = {
        "schema": OVERLAY_SCHEMA, "kind": "overlay", "name": name,
        "feature_count": parsed["feature_count"], "bounds": parsed["bounds"],
        "features": parsed["features"],
        "raster_pending": raster_pending,
        "rasters": parsed["rasters"],
        "imported_from": src.name,
        # Named pending state -- NOT a claim it displays on the VRX.
        "render_status": "ingested",
        "note": ("Ingested from KMZ. On-VRX display requires the VRX overlay engine "
                 "(firmware), which is not yet built." + (
                     " This KMZ also contains a raster GroundOverlay, which additionally "
                     "needs reproject+retile (pending)." if raster_pending else "")),
    }
    dest = Path(dest_dir)
    dest.mkdir(parents=True, exist_ok=True)
    out = dest / (name + ".overlay.json")
    out.write_text(json.dumps(doc, indent=2, sort_keys=True), encoding="utf-8")
    result = dict(doc)
    result["ok"] = True
    result["path"] = str(out)
    result["bytes"] = out.stat().st_size
    return result
