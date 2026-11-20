"""PC-side raster GRG composition. Never changes input maps or contacts a receiver.

Windows imaging uses the shipped OS GDI+ codec through a bounded JSON worker.
KML GroundOverlay images support LatLonBox rotation and convex LatLonQuad.
Unsupported KML content is refused rather than silently disappearing.
"""
from __future__ import annotations
import base64
import hashlib
import json
import math
import os
from pathlib import Path, PurePosixPath
import shutil
import sqlite3
import subprocess
import tempfile
import queue
import threading
import time
import urllib.parse
import zipfile
from xml.etree import ElementTree as ET
if __package__:
    from . import caddx_map_tiles as tiles
else:
    import caddx_map_tiles as tiles
from caddx_tile_image import check

MAX_ARCHIVE = 512 * 1048576
MAX_IMAGE = 256 * 1048576
MAX_PIXELS = 64 * 1024 * 1024


def fail(message, code='GRG_UNSUPPORTED'):
    raise tiles.MapTileError(code, message)


def local(el):
    return el.tag.rsplit('}', 1)[-1]


def text(el, name, default=''):
    return next(((c.text or '').strip() for c in el.iter() if local(c) == name), default)


def corners(go):
    quad = next((c for c in go.iter() if local(c) == 'LatLonQuad'), None)
    if quad is not None:
        try:
            pts = [[float(v) for v in p.split(',')[:2]] for p in text(quad, 'coordinates').split()]
        except ValueError:
            fail('The GRG corner coordinates are invalid.')
        if len(pts) != 4 or any(len(p) != 2 for p in pts):
            fail('A GRG LatLonQuad must have exactly four corners.')
    else:
        try:
            box = next(c for c in go.iter() if local(c) == 'LatLonBox')
            n, s, e, w = [float(text(box, k)) for k in ('north', 'south', 'east', 'west')]
            r = math.radians(float(text(box, 'rotation', '0')))
        except (ValueError, StopIteration):
            fail('The GRG needs valid LatLonBox or LatLonQuad placement.')
        if not s < n or not w < e:
            fail('The GRG bounds are reversed or cross the date line; this conversion does not support that placement.')
        cx, cy = (e+w)/2, (n+s)/2
        pts = [[cx+(x-cx)*math.cos(r)-(y-cy)*math.sin(r),
                cy+(x-cx)*math.sin(r)+(y-cy)*math.cos(r)] for x, y in ((w,s),(e,s),(e,n),(w,n))]
    if any(not math.isfinite(v) for p in pts for v in p) or any(not -180 <= x <= 180 or not -85.05112878 <= y <= 85.05112878 for x,y in pts):
        fail('GRG placement must be finite and within longitude ±180 and latitude ±85.0511.')
    cross = []
    for i in range(4):
        a,b,c=pts[i],pts[(i+1)%4],pts[(i+2)%4]
        cross.append((b[0]-a[0])*(c[1]-b[1])-(b[1]-a[1])*(c[0]-b[0]))
    if min(cross) <= 1e-15 or max(x for x,y in pts)-min(x for x,y in pts)>180:
        fail('GRG corners must form a convex counterclockwise quadrilateral without a date-line crossing.')
    return pts


def read_grg(path):
    """Validate placement and local assets; no network links or general extraction."""
    path=Path(path)
    if not path.is_file() or path.stat().st_size > MAX_ARCHIVE:
        fail('Choose a local KMZ/KML no larger than 512 MiB.', 'GRG_FILE_INVALID')
    archive=zipfile.ZipFile(path) if zipfile.is_zipfile(path) else None
    try:
        if archive:
            names=archive.namelist()
            kmls=[n for n in names if n.lower().endswith('.kml')]
            doc=next((n for n in kmls if n.lower()=='doc.kml'),None)
            if doc is None:
                if len(kmls)!=1:fail('The KMZ needs one main KML document; linked/superoverlay KMZ is not supported.')
                doc=kmls[0]
            if archive.getinfo(doc).file_size>8*1048576:fail('The KML document exceeds 8 MiB.')
            data=archive.read(doc)
        else:
            doc=path.name
            if path.stat().st_size>8*1048576:fail('The KML document exceeds 8 MiB.')
            data=path.read_bytes()
        root=ET.fromstring(data)
        unsupported={'NetworkLink','Model','ScreenOverlay','Placemark','PhotoOverlay'}
        if any(local(e) in unsupported for e in root.iter()):
            fail('This conversion supports raster GroundOverlay GRGs. Vector placemarks, linked KML and screen/model overlays cannot be flattened by this operation.')
        layers=[]
        def visible_overlays(node,visible=True):
            visible=visible and next(((c.text or '').strip()!='0' for c in node if local(c)=='visibility'),True)
            if local(node)=='GroundOverlay':
                if visible:yield node
            else:
                for child in node:yield from visible_overlays(child,visible)
        for go in visible_overlays(root):
            if text(go,'visibility','1')=='0':continue
            href=urllib.parse.unquote(text(go,'href')).replace('\\','/')
            ref=PurePosixPath(href)
            if not href or urllib.parse.urlsplit(href).scheme or ref.is_absolute() or '..' in ref.parts or ':' in href:
                fail('GRG images must be local assets inside the KMZ or beside its KML.')
            if archive:
                name=str(PurePosixPath(doc).parent/ref)
                info=archive.getinfo(name)
                if info.file_size>MAX_IMAGE:fail('A GRG image exceeds 256 MiB.')
                blob=archive.read(name)
            else:
                asset=(path.parent/Path(*ref.parts)).resolve()
                if path.parent.resolve() not in asset.parents:fail('GRG image escaped the KML directory.')
                if asset.stat().st_size>MAX_IMAGE:fail('A GRG image exceeds 256 MiB.')
                blob=asset.read_bytes()
            from caddx_tile_image import sniff
            image=sniff(blob)
            if image['width']*image['height']>MAX_PIXELS:fail('A GRG image exceeds 64 megapixels.')
            if sum(l['image_info']['width']*l['image_info']['height'] for l in layers)+image['width']*image['height']>MAX_PIXELS:
                fail('Combined GRG images exceed 64 megapixels.')
            pts=corners(go)
            color=text(go,'color','ffffffff')
            if len(color)!=8 or any(c not in '0123456789abcdefABCDEF' for c in color):fail('The GRG color is invalid.')
            layers.append({'name':text(go,'name',Path(href).name),'corners':pts,'color':color,
                           'order':int(text(go,'drawOrder','0')),'image':blob,'image_info':image})
        if not layers:fail('No visible raster GroundOverlay was found in this KMZ/KML.')
        if sum(l['image_info']['width']*l['image_info']['height'] for l in layers)>MAX_PIXELS:
            fail('Combined GRG images exceed 64 megapixels.')
        if len(layers)>32:fail('At most 32 GRG images can be composed in one operation.')
        return sorted(layers,key=lambda x:x['order'])
    except (ET.ParseError,zipfile.BadZipFile,KeyError,OSError,ValueError) as e:
        if isinstance(e,tiles.MapTileError):raise
        fail('The GRG could not be read: '+str(e),'GRG_INVALID')
    finally:
        if archive:archive.close()


def summary(layers):
    pts=[p for layer in layers for p in layer['corners']]
    return {'images':[{'name':l['name'],'corners':l['corners'],'width':l['image_info']['width'],
                       'height':l['image_info']['height'],'opacity':int(l['color'][:2],16)/255} for l in layers],
            'bounds':{'west':min(p[0] for p in pts),'east':max(p[0] for p in pts),
                      'south':min(p[1] for p in pts),'north':max(p[1] for p in pts)}}


def overlaps(z,x,y,projection,bounds):
    n=2**z
    if projection==tiles.PROJECTION_WEB_MERCATOR:
        w=x/n*360-180;e=(x+1)/n*360-180
        north=math.degrees(math.atan(math.sinh(math.pi*(1-2*y/n))))
        south=math.degrees(math.atan(math.sinh(math.pi*(1-2*(y+1)/n))))
    else:
        w=x/(2*n)*360-180;e=(x+1)/(2*n)*360-180
        north=90-y/n*180;south=90-(y+1)/n*180
    return w<bounds['east'] and e>bounds['west'] and south<bounds['north'] and north>bounds['south']


class WindowsRenderer:
    def __init__(self,layers,work):
        if os.name!='nt':fail('GRG image composition requires the Windows AC runtime.','GRG_IMAGING_UNAVAILABLE')
        init=[]
        for i,l in enumerate(layers):
            p=work/f'image-{i}.bin';p.write_bytes(l['image'])
            init.append({'path':str(p),'corners':l['corners'],'color':l['color']})
        script=Path(__file__).parent/'device_tools'/'map_compositor.ps1'
        executable=Path(os.environ.get('SystemRoot',r'C:\Windows'))/'System32/WindowsPowerShell/v1.0/powershell.exe'
        self.proc=subprocess.Popen([str(executable),'-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',str(script)],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,encoding='utf-8',creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
        self.lines=queue.Queue()
        def read_lines():
            for line in self.proc.stdout:self.lines.put(line)
            self.lines.put(None)
        threading.Thread(target=read_lines,daemon=True).start()
        try:
            reply=self.exchange({'layers':init})
            if reply.get('ready') is not True:fail('The Windows image compositor did not initialize.','GRG_IMAGING_FAILED')
        except BaseException:
            self.close()
            raise
    def exchange(self,request):
        self.proc.stdin.write(json.dumps(request)+'\n');self.proc.stdin.flush()
        try:line=self.lines.get(timeout=45)
        except queue.Empty:
            self.proc.kill()
            fail('The Windows image compositor timed out.','GRG_IMAGING_FAILED')
        if not line:fail('The Windows image compositor stopped.','GRG_IMAGING_FAILED')
        reply=json.loads(line)
        if reply.get('error'):fail(reply['error'],'GRG_IMAGING_FAILED')
        return reply
    def render(self,z,x,y,projection,blob):
        reply=self.exchange({'z':z,'x':x,'y':y,'mercator':projection==tiles.PROJECTION_WEB_MERCATOR,'tile':base64.b64encode(blob).decode('ascii')})
        return base64.b64decode(reply['tile'],validate=True),int(reply['pixels'])
    def close(self):
        try:self.proc.stdin.close()
        except (OSError,ValueError):pass
        try:self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:self.proc.kill();self.proc.wait()
        self.proc.stdout.close();self.proc.stderr.close()


def flatten(base,grg,output,*,progress=None,cancel=None,renderer=WindowsRenderer):
    """Copy a base and alter intersecting existing tiles only; publish on success."""
    base,output=Path(base).resolve(),Path(output).resolve()
    if base==output or output.exists():fail('Choose a new output map name; existing maps are never overwritten.','COMPOSITE_EXISTS')
    layers=read_grg(grg);bounds=summary(layers)['bounds']
    output.parent.mkdir(parents=True,exist_ok=True)
    progress=progress or (lambda p:None)
    def cancelled():
        if cancel and cancel.is_set():fail('Composition cancelled; original map retained.','BUILD_CANCELLED')
    with tempfile.TemporaryDirectory(prefix='.grg-',dir=output.parent) as tmp:
        work=Path(tmp);candidate=work/'map.sqlite';engine=None
        src=tiles.open_package_readonly(base)
        try:
            src.execute('BEGIN')
            meta=dict(src.execute('SELECT key,value FROM ATAK_metadata'))
            projection=tiles.package_projection(meta)
            total=src.execute('SELECT count(*) FROM tiles').fetchone()[0]
            if shutil.disk_usage(output.parent).free < base.stat().st_size+64*1048576:
                fail('Not enough PC disk space for a separate base-map copy.','COMPOSITE_SPACE_REQUIRED')
            progress({'phase':'COPYING BASE MAP','tiles_total':total,'stored':0})
            dst=sqlite3.connect(candidate)
            try:
                src.backup(dst,pages=512,progress=lambda *args:cancelled())
                engine=renderer(layers,work)
                changed=pixels=0
                progress({'phase':'COMPOSITING GRG'})
                for i,(key,blob) in enumerate(src.execute('SELECT key,tile FROM tiles'),1):
                    cancelled();split=tiles.key_split(key)
                    if split is None:fail('The base has an invalid tile key.','PACKAGE_INVALID')
                    if overlaps(*split,projection,bounds):
                        check(blob)
                        image,count=engine.render(*split,projection,blob)
                        check(image)
                        if count:
                            dst.execute('UPDATE tiles SET tile=? WHERE key=?',(image,key));changed+=1;pixels+=count
                    if i%50==0 or i==total:progress({'stored':i,'tiles_total':total,'tiles_changed':changed,'zoom':split[0]})
                if not pixels:fail('The GRG does not cover any existing base-map pixels. Check placement and base coverage.','GRG_NO_OVERLAP')
                for k,v in {'name':output.stem,'composite_grg':Path(grg).name,'composite_base':base.name,'built_by':'Ascent Control','composite_tiles':str(changed)}.items():
                    dst.execute('DELETE FROM ATAK_metadata WHERE key=?',(k,));dst.execute('INSERT INTO ATAK_metadata VALUES (?,?)',(k,v))
                dst.commit()
            finally:
                if engine:engine.close()
                dst.close()
        finally:src.close()
        cancelled();progress({'phase':'VALIDATING COMPOSITE'})
        zooms={};formats={}
        validation=tiles.open_package_readonly(candidate)
        try:
            required={'tiles','ATAK_metadata','ATAK_catalog','android_metadata'}
            tables={r[0] for r in validation.execute("SELECT name FROM sqlite_master WHERE type='table'")}
            if not required<=tables:fail('The base map schema is incomplete.','COMPOSITE_INVALID')
            for key,blob in validation.execute('SELECT key,tile FROM tiles'):
                cancelled()
                split=tiles.key_split(key)
                if split is None:fail('Invalid composite tile key.','COMPOSITE_INVALID')
                info=check(blob)
                zooms[str(split[0])]=zooms.get(str(split[0]),0)+1
                formats[info['format']]=formats.get(info['format'],0)+1
        finally:validation.close()
        cancelled()
        # Same-volume exclusive atomic publish: library readers never see a partial map.
        os.link(candidate,output)
    digest=hashlib.sha256()
    with output.open('rb') as f:
        for chunk in iter(lambda:f.read(1024*1024),b''):digest.update(chunk)
    return {'path':str(output),'name':output.stem,'file_bytes':output.stat().st_size,'sha256':digest.hexdigest(),
            'tiles_stored':total,'tiles_missing':0,'tiles_changed':changed,'overlay_pixels':pixels,
            'zooms':zooms,'zoom_min':min(map(int,zooms)),'zoom_max':max(map(int,zooms)),
            'requested_zoom_min':min(map(int,zooms)),'requested_zoom_max':max(map(int,zooms)),
            'formats_detected':formats,'source':{'name':base.stem+' + '+Path(grg).stem},
            'projection':projection,'grg':Path(grg).name,'base_preserved':True,'network_downloads':0}
