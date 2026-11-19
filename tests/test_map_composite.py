"""Geometry, asset boundaries and transactional map composition."""
import hashlib
import sqlite3
import struct
import threading
import zlib
import zipfile
from pathlib import Path
import pytest
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/"runtime"))
import caddx_map_composite as composite
import caddx_map_tiles as tiles


def png(r=0,g=0,b=255,a=255):
    def chunk(tag,data):return struct.pack('>I',len(data))+tag+data+struct.pack('>I',zlib.crc32(tag+data)&0xffffffff)
    return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',256,256,8,6,0,0,0))+chunk(b'IDAT',zlib.compress((b'\0'+bytes([r,g,b,a])*256)*256))+chunk(b'IEND',b'')


def grg(path,box='<LatLonBox><north>60</north><south>10</south><east>60</east><west>10</west></LatLonBox>',extra=''):
    with zipfile.ZipFile(path,'w') as f:
        f.writestr('doc.kml',f'<kml xmlns="http://www.opengis.net/kml/2.2"><Document>{extra}<GroundOverlay><Icon><href>images/grg.png</href></Icon>{box}</GroundOverlay></Document></kml>')
        f.writestr('images/grg.png',png(255,0,0))
    return path


def base(path):
    with sqlite3.connect(path) as db:
        for statement in tiles.SCHEMA:db.execute(statement)
        db.execute('INSERT INTO ATAK_metadata VALUES (?,?)',('projection',tiles.PROJECTION_WEB_MERCATOR))
        for x in (0,1):db.execute('INSERT INTO tiles VALUES (?,?,?)',(tiles.tile_key(1,x,0),'base',png()))
    return path


class Renderer:
    def __init__(self,layers,work):pass
    def render(self,*args):return png(255,0,0),100
    def close(self):pass


def test_composite_preserves_original_and_nonintersecting_tiles(tmp_path):
    source=base(tmp_path/'base.sqlite');overlay=grg(tmp_path/'grg.kmz');out=tmp_path/'new.sqlite'
    digest=hashlib.sha256(source.read_bytes()).digest()
    result=composite.flatten(source,overlay,out,renderer=Renderer)
    assert result['tiles_changed']==1 and result['network_downloads']==0
    assert hashlib.sha256(source.read_bytes()).digest()==digest
    with sqlite3.connect(out) as db:
        assert db.execute('SELECT tile FROM tiles WHERE key=?',(tiles.tile_key(1,0,0),)).fetchone()[0]==png()
        assert db.execute('SELECT tile FROM tiles WHERE key=?',(tiles.tile_key(1,1,0),)).fetchone()[0]==png(255,0,0)
    with pytest.raises(tiles.MapTileError,match='never overwritten'):composite.flatten(source,overlay,out,renderer=Renderer)


def test_cancel_failure_and_no_overlap_do_not_publish(tmp_path):
    source=base(tmp_path/'base.sqlite');overlay=grg(tmp_path/'grg.kmz');out=tmp_path/'new.sqlite'
    event=threading.Event();event.set()
    with pytest.raises(tiles.MapTileError,match='cancelled'):composite.flatten(source,overlay,out,renderer=Renderer,cancel=event)
    assert not out.exists()
    class Broken(Renderer):
        def render(self,*args):raise RuntimeError('codec failed')
    with pytest.raises(RuntimeError):composite.flatten(source,overlay,out,renderer=Broken)
    assert not out.exists()
    grg(overlay,box='<LatLonBox><north>-10</north><south>-20</south><east>60</east><west>10</west></LatLonBox>')
    with pytest.raises(tiles.MapTileError,match='does not cover'):composite.flatten(source,overlay,out,renderer=Renderer)
    assert not out.exists()


def test_rotation_quad_and_invalid_placement(tmp_path):
    from xml.etree.ElementTree import fromstring
    p=composite.corners(fromstring('<GroundOverlay><LatLonBox><north>2</north><south>0</south><east>2</east><west>0</west><rotation>90</rotation></LatLonBox></GroundOverlay>'))
    assert p[0]==pytest.approx([2,0])
    p=composite.corners(fromstring('<GroundOverlay><LatLonQuad><coordinates>0,0 2,0 3,2 0,1</coordinates></LatLonQuad></GroundOverlay>'))
    assert p[2]==[3,2]
    for coords in ('0,0 0,1 1,1 1,0','0,0 1,1 1,0 0,1','nan,0 1,0 1,1 0,1'):
        with pytest.raises(tiles.MapTileError):composite.corners(fromstring(f'<GroundOverlay><LatLonQuad><coordinates>{coords}</coordinates></LatLonQuad></GroundOverlay>'))


def test_unsupported_kml_and_asset_escape_are_refused(tmp_path):
    path=grg(tmp_path/'grg.kmz',extra='<Placemark><Point><coordinates>1,1</coordinates></Point></Placemark>')
    with pytest.raises(tiles.MapTileError,match='raster GroundOverlay'):composite.read_grg(path)
    with zipfile.ZipFile(path,'w') as f:f.writestr('doc.kml','<kml><GroundOverlay><Icon><href>../outside.png</href></Icon></GroundOverlay></kml>')
    with pytest.raises(tiles.MapTileError,match='local assets'):composite.read_grg(path)


def test_geodetic_grid_and_transparent_noop(tmp_path):
    assert composite.overlaps(1,2,0,tiles.PROJECTION_GEODETIC,{'west':10,'east':60,'north':60,'south':10})
    assert not composite.overlaps(1,0,0,tiles.PROJECTION_GEODETIC,{'west':10,'east':60,'north':60,'south':10})
    source=base(tmp_path/'base.sqlite');overlay=grg(tmp_path/'grg.kmz')
    class Transparent(Renderer):
        def render(self,*args):return args[-1],0
    with pytest.raises(tiles.MapTileError,match='does not cover'):composite.flatten(source,overlay,tmp_path/'no.sqlite',renderer=Transparent)
