"""KMZ/KML overlay ingest: vector parse, raster detection, fail-soft rejects."""
import io
import json
import os
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "runtime"))
import caddx_kmz as kmz  # noqa: E402

POLY_KML = """<?xml version="1.0" encoding="UTF-8"?>
<kml xmlns="http://www.opengis.net/kml/2.2">
<Document><name>NIJ ROZ.kmz</name>
  <Style id="s"><PolyStyle><fill>0</fill></PolyStyle></Style>
  <Placemark><name>Zone</name><styleUrl>#s</styleUrl>
    <Polygon><outerBoundaryIs><LinearRing><coordinates>
      -79.35,35.10,0 -79.35,35.09,0 -79.28,35.08,0 -79.28,35.11,0 -79.35,35.10,0
    </coordinates></LinearRing></outerBoundaryIs></Polygon>
  </Placemark>
  <Placemark><LineString><coordinates>-79.3,35.1 -79.2,35.2</coordinates></LineString></Placemark>
  <Placemark><Point><coordinates>-79.25,35.15</coordinates></Point></Placemark>
</Document></kml>"""

RASTER_KML = """<?xml version="1.0"?>
<kml xmlns="http://www.opengis.net/kml/2.2"><Document><name>ras</name>
  <GroundOverlay><Icon><href>img.png</href></Icon>
    <LatLonBox><north>35.2</north><south>35.0</south><east>-79.2</east><west>-79.4</west></LatLonBox>
  </GroundOverlay>
</Document></kml>"""


def _kmz_bytes(kml_text):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        z.writestr("doc.kml", kml_text)
    return buf.getvalue()


class TestKmzOverlay(unittest.TestCase):
    def test_vector_parse(self):
        p = kmz.parse_kml_text(POLY_KML)
        self.assertEqual(p["feature_count"], 3)
        kinds = sorted(f["type"] for f in p["features"])
        self.assertEqual(kinds, ["line", "point", "polygon"])
        poly = next(f for f in p["features"] if f["type"] == "polygon")
        self.assertEqual(len(poly["coordinates"]), 5)
        self.assertEqual(poly["coordinates"][0], [-79.35, 35.10])
        self.assertEqual(poly["style"].get("fill"), False)
        self.assertAlmostEqual(p["bounds"]["west"], -79.35, places=2)

    def test_ingest_writes_overlay_package(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "in.kmz")
            open(src, "wb").write(_kmz_bytes(POLY_KML))
            m = kmz.ingest_kmz_overlay(src, d)
            self.assertEqual(m["kind"], "overlay")
            self.assertEqual(m["name"], "NIJ ROZ")        # trailing .kmz stripped
            self.assertFalse(m["raster_pending"])
            self.assertEqual(m["render_status"], "ingested")
            self.assertTrue(m["path"].endswith(".overlay.json"))
            doc = json.loads(open(m["path"]).read())
            self.assertEqual(doc["schema"], kmz.OVERLAY_SCHEMA)
            self.assertEqual(doc["feature_count"], 3)

    def test_raster_kmz_marked_pending_not_dropped(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "r.kmz")
            open(src, "wb").write(_kmz_bytes(RASTER_KML))
            m = kmz.ingest_kmz_overlay(src, d)
            self.assertTrue(m["raster_pending"])
            self.assertEqual(len(m["rasters"]), 1)
            self.assertIn("retile", m["note"].lower())

    def test_raw_kml_accepted(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "x.kml")
            open(src, "w").write(POLY_KML)
            m = kmz.ingest_kmz_overlay(src, d)
            self.assertEqual(m["feature_count"], 3)

    def test_empty_rejected_at_ingest(self):
        empty = '<?xml version="1.0"?><kml xmlns="http://www.opengis.net/kml/2.2"><Document><name>e</name></Document></kml>'
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "e.kmz")
            open(src, "wb").write(_kmz_bytes(empty))
            with self.assertRaises(kmz.MapTileError) as cm:
                kmz.ingest_kmz_overlay(src, d)
            self.assertEqual(cm.exception.code, "KMZ_EMPTY")

    def test_bad_xml_rejected(self):
        with self.assertRaises(kmz.MapTileError) as cm:
            kmz.parse_kml_text("<kml><not closed")
        self.assertEqual(cm.exception.code, "KMZ_BAD_XML")

    def test_missing_file_rejected(self):
        with self.assertRaises(kmz.MapTileError) as cm:
            kmz.read_kmz("/no/such/file.kmz")
        self.assertEqual(cm.exception.code, "KMZ_NOT_FOUND")

    def test_bad_zip_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "b.kmz")
            open(src, "wb").write(b"PK\x03\x04 not really a zip")
            with self.assertRaises(kmz.MapTileError) as cm:
                kmz.read_kmz(src)
            self.assertEqual(cm.exception.code, "KMZ_BAD_ZIP")


if __name__ == "__main__":
    unittest.main()
