/* ASCENT Mapster -- standalone widget UI.
 *
 * Ported from the AC/AC+ desktop (runtime/www/app.js: renderMaps() and its
 * mapsPickerPanel / mapsFormPanel / mapsEstimatePanel / mapsBuildPanel /
 * mapsLibraryPanel / mapStoragePanel / mapsDeployPanel / rcZoomPanel / cotPanel
 * panels and the bindMaps / bindDeploy / bindRcZoom / bindCot / initMapPicker
 * binders), made self-contained: the shared helpers it used (panel/notice/kv/esc/
 * pageHead/val, the app state and render loop) are inlined here, every fetch points
 * at the widget server's own /api routes, and Leaflet is loaded from the vendored
 * copy under /vendor/leaflet. It renders and degrades gracefully with no receiver:
 * the MAP BUILDER view is fully functional on this PC; receiver-dependent panels
 * (deploy, stored-map select, RC-zoom apply, receiver CoT) show the honest
 * RECEIVER_REQUIRED answer the host returns.
 *
 * The Widget Layout editor (geometry / display profiles) is NOT part of this
 * widget -- it is the Ascent Control host hand-off -- so that segmented tab shows
 * a hand-off notice rather than the editor.
 */
'use strict';

/* ---- inlined shared helpers (from app.js) -------------------------------- */
const $ = s => document.querySelector(s);
const $$ = s => [...document.querySelectorAll(s)];
const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const t = s => s;                      // no translation catalog in the standalone widget
const translateMarkup = h => h;
const safeErr = v => { const x=String(v??'').replace(/[A-Z]:\\[^:\r\n]+/gi,'<local-path>').replace(/\\\\[^:\r\n]+/g,'<network-path>'); if(/failed to fetch/i.test(x)) return 'LOCAL RUNTIME REQUEST FAILED'; return x.slice(0,240); };

const ERROR_SENTENCES = {
  LEGACY_MAP_LIBRARY_UNAVAILABLE: 'The older Ascent Control map library is unavailable.',
  RECEIVER_REQUIRED: 'A connected Ascent receiver is required. The map builder runs on this PC; deploying to a receiver is done by the Ascent Control host.',
  BROWSE_UNAVAILABLE: 'A native file chooser is not available here. Type the path to the file instead.',
  NO_HOST_POSITION: 'The standalone widget has no aircraft position to forward.',
  UNKNOWN_SOURCE: 'No such map source.',
  PACKAGE_UNVERIFIED: 'The map package did not verify, so it was not sent.',
};
const looksLikeCode = v => /^[A-Z][A-Z0-9]*(_[A-Z0-9]+)+$|^[A-Z]{3,}$/.test(String(v ?? '').trim());
function humanError(v){
  if (v && typeof v === 'object') return humanError(v.message || v.error || '');
  const raw = String(v ?? '').trim();
  if (!raw) return 'Something went wrong, and no reason was given.';
  if (!looksLikeCode(raw)) return safeErr(raw);
  if (ERROR_SENTENCES[raw]) return ERROR_SENTENCES[raw];
  const words = raw.toLowerCase().replace(/_/g, ' ');
  return safeErr(words.charAt(0).toUpperCase() + words.slice(1) + '.');
}

function pageHead(title){ return `<h2 class="page-head-visible">${esc(t(title))}</h2>`; }
function notice(text, cls=''){ return `<div class="notice ${cls}">${esc(t(text))}</div>`; }
function noticeHtml(html, cls=''){ return `<div class="notice ${cls}">${html}</div>`; }
function panel(title, body){ return `<div class="panel"><div class="panel-title">${esc(t(title))}</div><div class="panel-body">${translateMarkup(body)}</div></div>`; }
const val = (text, cls='') => ({ __kv:'styled', text, cls });
function valText(v,cls){
  if(v&&v.__kv==='styled') return `<span class="${esc(v.cls||'')}">${esc(t(v.text??'—'))}</span>`;
  return `<span class="${esc(cls||'')}">${esc(t(v??'—'))}</span>`;
}
function kv(k,v,mono=true){
  const tag = mono ? 'code' : 'span';
  const inner = (v && v.__kv === 'styled')
    ? `<${tag} class="${esc(v.cls)}">${esc(t(v.text ?? '—'))}</${tag}>`
    : `<${tag}>${esc(t(v ?? '—'))}</${tag}>`;
  return `<div class="kv"><span>${esc(t(k))}</span>${inner}</div>`;
}
function kvControl(k, html){ return `<div class="kv kv-control"><span>${esc(t(k))}</span><span>${html}</span></div>`; }
function loadingValues(){ return '<div class="empty">LOADING VALUES…</div>'; }
function advancedOn(){ return $('#advanced')?.checked === true; }
function noticeDetail(text, cls=''){ return advancedOn() ? notice(text, cls) : ''; }

/* These are AC+ host concerns (service mode, widget manager, nav, RC identity).
   In the standalone widget they are honest no-ops: the host-only panels degrade
   to RECEIVER_REQUIRED through the backend, so nothing here needs to fake them. */
const ident = () => null;
const receiverReadToken = () => 'standalone';
const serviceModeNotice = () => '';
const serviceModeIsUp = () => false;
const widgetPreflight = () => null;
const reloadWidgetPreflight = async () => {};
function rcIdentityPanel(){ return ''; }

/* ---- app state + render loop --------------------------------------------- */
const state = { view:'maps', mode:'configuration' };

async function fetchJson(url, allowError=false, timeoutMs=0){
  const opts = { cache:'no-store' };
  if (timeoutMs && typeof AbortSignal?.timeout === 'function') opts.signal = AbortSignal.timeout(timeoutMs);
  let r;
  try { r = await fetch(url, opts); }
  catch(e){ if(allowError) return { error: safeErr(e) }; throw e; }
  let d = {};
  try { d = await r.json(); } catch { d = {}; }
  if (!r.ok && !allowError) throw Error(d.message || d.error || String(r.status));
  if (!r.ok && allowError && d.ok === undefined && !d.error) d.error = String(r.status);
  return d;
}
async function post(url, body){
  const r = await fetch(url, {method:'POST', headers:{'Content-Type':'application/json'},
    body: JSON.stringify(body||{}), cache:'no-store'});
  const d = await r.json().catch(()=>({}));
  if (!r.ok || d.ok === false) throw Error(d.message || d.error || String(r.status));
  return d;
}

let _rendering = false;
function render(){
  if (state.view !== 'maps') return;
  _rendering = true;
  try { renderMaps(); } finally { _rendering = false; }
}

/* ---- maps state ---------------------------------------------------------- */
function mapsState(){
  state.maps = state.maps || {doc:null,est:null,error:null,busy:false,view:location.search==='?view=receiver'?'receiver':'packages',
    form:{source:'USGS - Usgsimageryonly',lat:'',lon:'',mgrs:'',width:5,height:'',
          zmin:12,zmax:16,budget:16384,name:''}};
  return state.maps;
}
function receiverAction(name){
  const document = mapsState().receiverDocument;
  if (!document) return false;
  const contract = document?.runtime_capabilities;
  if (contract) {
    const session = contract.receiver_session;
    return contract.schema === 'ascent.widget.runtime-capabilities.v1' &&
      !!session?.receiver_id && !!session.boot_id &&
      contract.operations?.['mapster.' + name]?.available === true;
  }
  const actions = document?.embedded_receiver_actions;
  return !Array.isArray(actions)||actions.includes(name);
}
function mapsBuildState(){ const m=mapsState(); return m.buildObservation||m.doc?.build; }
function cotState(){ state.cot=state.cot||{doc:null,ifaces:null,error:null,iface:'',markers:null}; return state.cot; }
function deployState(){
  state.deploy=state.deploy||{job:null,server:null,error:null,name:'',polling:false,
    manual:null,showManual:false,confirmRemove:false,clearResult:null,showOverlayResult:null};
  return state.deploy;
}

async function reloadMaps(){
  const m=mapsState();
  const hostOnly=m.view==='packages',request={};m.documentRequest=request;
  m.receiverDocument=null;
  try{
    const doc=await fetchJson(hostOnly?'/api/maps?host_only=1':'/api/maps',true,10000);
    if(m.documentRequest!==request)return;
    if(!doc||doc.error||doc.ok===false){ m.error=doc?.error||doc?.message||'MAP SOURCES UNAVAILABLE';queueMapBuildPoll();return; }
    m.doc=doc; m.error=null;
    if(!hostOnly&&doc.receiver_bound===false){
      m.view='packages';
      return reloadMaps();
    }
    if(!hostOnly)m.receiverDocument=doc;
    if(!m.buildObservation||!m.buildObservation.running)m.buildObservation=doc.build;
    queueMapBuildPoll();
    if(!hostOnly){ const c=cotState(); c.receiver=doc.vrx?.cot??null; c.receiverReadAt=Date.now(); }
  }catch(e){ if(m.documentRequest===request)m.error=e;queueMapBuildPoll(); }
}

async function reloadCot(){
  const c=cotState();
  try{
    const d=await fetchJson('/api/cot',true);
    if(!d||d.error||d.ok===false){ c.doc=null; c.error=d?.error||d?.message||'COT STATE UNAVAILABLE'; }
    else { c.doc=d; c.error=null; }
  }catch(e){ c.doc=null; c.error=e; }
  if(!c.ifaces){
    try{ const i=await fetchJson('/api/cot/interfaces',true); c.ifaces=i?.interfaces||[]; }catch{ c.ifaces=[]; }
  }
}

/* ---- Leaflet (vendored, on demand) --------------------------------------- */
const LEAFLET_JS='/vendor/leaflet/leaflet.js';
const LEAFLET_CSS='/vendor/leaflet/leaflet.css';
let _leafletLoad=null;
function loadLeaflet(){
  if(window.L) return Promise.resolve(window.L);
  if(_leafletLoad) return _leafletLoad;
  _leafletLoad=new Promise((resolve,reject)=>{
    const css=document.createElement('link'); css.rel='stylesheet'; css.href=LEAFLET_CSS;
    document.head.appendChild(css);
    const js=document.createElement('script'); js.src=LEAFLET_JS;
    js.onload=()=>resolve(window.L);
    js.onerror=()=>reject(new Error('vendor/leaflet/leaflet.js failed to load'));
    document.head.appendChild(js);
  });
  return _leafletLoad;
}

/* ---- build progress polling ---------------------------------------------- */
function paintMapBuildProgress(){
  const host=$('#mapBuildProgress');
  if(state.view==='maps'&&host){host.innerHTML=mapsBuildPanel();const cancel=$('#mapCancel');if(cancel)cancel.onclick=cancelMapBuild;}
}
async function cancelMapBuild(){
  const m=mapsState();
  try{ m.buildObservation=await post('/api/maps/cancel',{}); queueMapBuildPoll(); }
  catch(e){ m.error=e; }
  paintMapBuildProgress();
}
function queueMapBuildPoll(){
  const m=mapsState();
  if(!mapsBuildState()?.running||m.buildPollTimer||m.buildPollRequest)return;
  m.buildPollTimer=setTimeout(()=>{m.buildPollTimer=null;pollMapBuild();},1000);
}
async function pollMapBuild(){
  const m=mapsState();if(m.buildPollRequest)return;
  const original=mapsBuildState(); if(!original?.running)return;
  const token=JSON.stringify([original.target,original.started_at]);
  const request={};m.buildPollRequest=request;let finished=false;
  try{
    const reply=await fetchJson('/api/maps/build/state',true,10000);
    if(!reply?.ok||typeof reply.build?.running!=='boolean')throw Error('Build status unavailable');
    if(state.maps!==m||JSON.stringify([mapsBuildState()?.target,mapsBuildState()?.started_at])!==token)return;
    if(JSON.stringify([reply.build.target,reply.build.started_at])!==token)throw Error('Build identity changed');
    m.buildObservation=reply.build;m.buildPollError=null;finished=!reply.build.running;
  }catch(e){m.buildPollError='Build progress is temporarily unavailable; showing the last observation.';}
  finally{
    if(m.buildPollRequest===request)m.buildPollRequest=null;
    if(state.maps===m){
      paintMapBuildProgress();queueMapBuildPoll();
      if(finished)reloadMaps().then(()=>{if(state.view==='maps')render();});
    }
  }
}

/* ===========================================================================
   CoT panel + map players
   =========================================================================== */
function cotEncCell(x){
  if(x.encoding!=='takproto') return 'XML';
  const c=x.corroboration||{};
  if(c.verdict==='corroborated') return '<span class="good">wire ✓</span>';
  if(c.verdict==='suspect') return '<span class="bad">wire ⚠</span>';
  return '<span class="muted">wire …</span>';
}
function cotCorroborationNotice(ps){
  const wire=ps.filter(x=>x.encoding==='takproto');
  if(!wire.length) return '';
  const suspect=wire.filter(x=>x.corroboration?.verdict==='suspect');
  const ok=wire.filter(x=>x.corroboration?.verdict==='corroborated');
  const pending=wire.length-suspect.length-ok.length;
  if(suspect.length) return notice(
    `${suspect.length} wire-decoded position(s) moved implausibly fast between reports. `
    +`Treat those positions as unproven and send the unparsed samples on. `+esc(suspect[0].corroboration.note),'error');
  if(ok.length&&!pending) return notice(
    `Positions marked "wire ✓" were decoded from TAK Protocol messages without a schema, `
    +`and their movement across ${ok[0].corroboration.reports}+ reports is consistent with a real track.`);
  return notice(
    `Positions marked "wire …" came from TAK Protocol messages. Their movement is being watched: `
    +`after a few reports this will say whether the track behaves like a real one.`);
}

function cotPanel(){
  const c=cotState(); const d=c.doc;
  const ifs=c.ifaces||[];
  const opts=ifs.map(i=>{
    const tags=[]; if(!i.is_up) tags.push('DOWN');
    if(i.is_device_link) tags.push('AIRCRAFT LINK');
    else if(i.is_link_local) tags.push('link-local');
    return `<option value="${esc(i.ip)}"${i.ip===c.iface?' selected':''}>`
      +`${esc(i.ip)} — ${esc(i.name||i.description||'unnamed')}`
      +`${tags.length?' ('+esc(tags.join(', '))+')':''}</option>`;
  }).join('');
  const running=!!d?.running;
  let body='<p class="muted">Receive-only ATAK/CoT listener on this PC. It plots players on the map above and forwards each to the goggles; it never transmits to the network. Receiver-side CoT does not require this.</p>';
  body+=`<button class="secondary" id="cotReceiverRefresh"${c.receiverBusy?' disabled':''}>READ RECEIVER COT STATUS</button>`;
  if(c.receiverError)body+=notice(humanError(c.receiverError),'warn');
  const receiver=c.receiver;
  if(receiver?.observed===true){
    body+=kv('Receiver interfaces joined',String(receiver.joined_interfaces??0),false)
      +kv('Receiver datagrams',String(receiver.mesh_datagrams??0),false)
      +kv('Receiver contacts',String(receiver.contacts??0),false);
  }else if(c.receiverReadAt){
    body+=kv('Receiver CoT status','Unavailable',false);
  }
  body+=`<div class="kv"><span>PC interface</span><span>`
    +(ifs.length?`<select id="cotIface"${running?' disabled':''}>`
        +`<option value="">ALL usable interfaces (recommended)</option>${opts}</select>`
      :`<span class="muted">No IPv4 interface found on this host.</span>`)
    +`</span></div>`;
  body+=`<div class="kv"><label for="cotPort">PC UDP port</label><span>`
    +`<input id="cotPort" type="number" min="1" max="65535" step="1" placeholder="6969" value="${esc(running?(d.config.port??6969):(c.port??''))}"${running?' disabled':''}>`
    +`</span></div>`;
  body+=`<label class="switch-row"><span>ENABLE PC COT LISTENER / FORWARDING</span>`
    +`<input id="cotToggle" type="checkbox"${running?' checked':''}><i></i></label>`;
  const cnt=(d&&d.counters)||{};
  body+=kv('PC listener', running
      ? val(`RECEIVING — ${(d.players||[]).length} player(s) on ${(d.config.joined||[]).length} interface(s)`,'good')
      : val('OFF','muted'), false);
  if(running&&!((d&&d.players)||[]).length){
    const got=cnt.datagrams||0;
    body+=kv('Datagrams seen',String(got),false);
    if(!got){
      body+=notice('Nothing is arriving on this interface. The group is '
        +`${esc(d?.config?.group||'239.2.3.1')}:${d?.config?.port??6969}. `
        +'Check the sender is on the same network and that the access point forwards multicast.','warn');
    }else{
      body+=kv('Accepted',String(cnt.accepted||0),false)+kv('Refused',String(cnt.refused||0),false);
      const errs=Object.entries(cnt.errors||{});
      if(errs.length) body+=kv('Why',errs.map(([k,v])=>`${k} ×${v}`).join(', '),false);
      body+=notice('Datagrams are arriving and none became a player.','warn');
    }
  }
  if(advancedOn()) body+=kv('Group',`${d?.config?.group||'239.2.3.1'}:${d?.config?.port??6969}`,false);
  if(c.error) body+=notice(humanError(c.error),'error');
  if(d?.error) body+=notice(humanError(d.error),'error');
  if(running&&advancedOn()){
    const ps=d.players||[];
    body+=ps.length
      ? `<table><thead><tr><th>CALLSIGN</th><th>AFFILIATION</th><th>TEAM</th><th>POSITION</th><th>AGE</th><th>ENC</th></tr></thead><tbody>`
        +ps.map(x=>`<tr><td class="row-name">${esc(x.callsign)}</td>`
          +`<td>${esc(x.affiliation||'—')}</td><td>${esc(x.team||'—')}</td>`
          +`<td><code>${x.lat.toFixed(5)}, ${x.lon.toFixed(5)}</code></td>`
          +`<td>${x.age_seconds}s</td><td>${cotEncCell(x)}</td></tr>`).join('')
        +`</tbody></table>`+cotCorroborationNotice(ps)
      : `<p class="muted">No players yet.</p>`;
    if(d.diagnosis) body+=notice(esc(d.diagnosis),d.diagnosis_level||'warn');
    const fwd=d.forwarded_to_vrx;
    if(fwd!==undefined) body+=kv('Sent to goggles',
      (d.forward_errors?`<span class="bad">${d.forward_errors} failed</span> `:'')
      +`${fwd} forwarded to <code>${esc(d.forward_target||'—')}</code>`,false);
  }
  return panel('CURSOR ON TARGET',body);
}

function cotDrawPlayers(){
  const m=mapsState(), c=cotState();
  if(!m.mapObj||!window.L) return;
  const L=window.L; c.markers=c.markers||{}; const seen={};
  for(const p of (c.doc?.players||[])){
    seen[p.uid]=true;
    const colour=p.affiliation==='HOSTILE'?'#ff5c5c':p.affiliation==='NEUTRAL'?'#6ddf6d'
      :p.affiliation==='FRIEND'?'#4da3ff':'#d0b000';
    const label=`${p.callsign}${p.team?' · '+p.team:''}`;
    let mk=c.markers[p.uid];
    if(mk){ mk.setLatLng([p.lat,p.lon]); }
    else{
      mk=L.circleMarker([p.lat,p.lon],{radius:6,color:colour,weight:2,fillOpacity:0.7});
      mk.addTo(m.mapObj); c.markers[p.uid]=mk;
      if(mk.on) mk.on('click',ev=>{
        const cur=c.markers[p.uid]; if(!cur) return;
        const ll=cur.getLatLng();
        if(m.mapSetCentre) m.mapSetCentre(ll.lat,ll.lng);
        if(m.mapObj) m.mapObj.panTo(ll);
        if(ev&&ev.originalEvent&&L.DomEvent) L.DomEvent.stop(ev);
      });
    }
    if(mk.bindTooltip) mk.bindTooltip(label,{permanent:false});
  }
  for(const uid of Object.keys(c.markers)){
    if(!seen[uid]){ try{ c.markers[uid].remove(); }catch{} delete c.markers[uid]; }
  }
  mapsDrawAircraft(L,m);
}

function mapsDrawAircraft(L,m){
  const air=m.doc?.aircraft;
  if(!air?.available){ if(m.acMarker){ try{ m.acMarker.remove(); }catch{} m.acMarker=null; } return; }
  const style={radius:7,color:'#4da3ff',weight:3,fillOpacity:air.fresh?0.85:0.0,opacity:air.fresh?1:0.55};
  if(m.acMarker){ m.acMarker.setLatLng([air.lat,air.lon]); m.acMarker.setStyle(style); }
  else{
    m.acMarker=L.circleMarker([air.lat,air.lon],style).addTo(m.mapObj);
    if(m.acMarker.on) m.acMarker.on('click',ev=>{
      if(!m.acMarker) return; const ll=m.acMarker.getLatLng();
      if(m.mapSetCentre) m.mapSetCentre(ll.lat,ll.lng);
      if(m.mapObj) m.mapObj.panTo(ll);
      if(ev&&ev.originalEvent&&L.DomEvent) L.DomEvent.stop(ev);
    });
  }
  const age=Math.round((air.age_ms||0)/1000);
  if(m.acMarker.bindTooltip) m.acMarker.bindTooltip(
    `AIRCRAFT · ${air.source||'?'} · hdg ${Math.round(air.course_deg||0)}°`+(air.fresh?'':` · STALE ${age}s`),{permanent:false});
}

function bindCot(){
  const c=cotState();
  $('#cotReceiverRefresh')?.addEventListener('click',async()=>{
    if(c.receiverBusy)return; c.receiverBusy=true; c.receiverError=null;
    try{
      const r=await fetch('/api/cot/receiver',{cache:'no-store'});
      const d=await r.json();
      if(!r.ok||d.ok===false)throw Error(d.message||d.error||'Receiver status unavailable');
      c.receiver=d.vrx?.cot??null; c.receiverReadAt=Date.now();
    }catch(error){ c.receiver=null; c.receiverError=error; }
    finally{ c.receiverBusy=false; if(state.view==='maps')render(); }
  });
  const sel=$('#cotIface'); if(sel) sel.onchange=()=>{ c.iface=sel.value; };
  const port=$('#cotPort'); if(port) port.oninput=()=>{ c.port=port.value; };
  const btn=$('#cotToggle');
  if(btn) btn.onchange=async()=>{
    const running=!!c.doc?.running;
    try{
      if(running){
        await fetch('/api/cot/stop',{method:'POST',headers:{'Content-Type':'application/json'},body:'{}'});
        for(const uid of Object.keys(c.markers||{})){ try{ c.markers[uid].remove(); }catch{} }
        c.markers={};
      }else{
        if(port && !port.reportValidity()){ btn.checked=false; return; }
        const r=await fetch('/api/cot/start',{method:'POST',headers:{'Content-Type':'application/json'},
          body:JSON.stringify({interface:c.iface,port:c.port})});
        const d=await r.json();
        if(!r.ok) throw Error(d.message||d.error||`${r.status}`);
      }
      c.error=null;
    }catch(e){ await reloadCot(); c.error=e; render(); return; }
    await reloadCot(); render();
  };
  if(state.cotTimer){ clearInterval(state.cotTimer); state.cotTimer=null; }
  if(c.doc?.running){
    state.cotTimer=setInterval(async()=>{
      if(state.view!=='maps'){ clearInterval(state.cotTimer); state.cotTimer=null; return; }
      await reloadCot(); cotDrawPlayers();
    },2000);
  }
}

function aircraftReadout(air){
  if(!air||!air.available){
    const why={ 'NO_RUNTIME_CONNECTION':'no receiver link (host-only builder)',
                'NO_AIRCRAFT_FIX':'connected, but the aircraft has no GPS fix yet',
                'MAP_STATUS_UNAVAILABLE':'the map engine is not reporting' };
    return `<span class="muted">${esc(why[air?.reason]||'unavailable')}</span>`;
  }
  const age=Math.round((air.age_ms||0)/1000);
  const pos=`${Number(air.lat).toFixed(6)}, ${Number(air.lon).toFixed(6)}`;
  const det=`${air.source||'?'} · ${air.satellites??'?'} sats · hdg ${Math.round(air.course_deg||0)}°`;
  return air.fresh
    ? `<code class="good">${esc(pos)}</code> <span class="muted">${esc(det)}</span>`
    : `<code class="bad">${esc(pos)}</code> <span class="bad">STALE ${age}s</span> <span class="muted">${esc(det)}</span>`;
}

/* ===========================================================================
   Picker + form + estimate + build
   =========================================================================== */
function mapsPickerPanel(){
  const m=mapsState();
  const hostOnly=m.view==='packages';
  const air=m.doc?.aircraft;
  let body=`<div id="mapPick"></div>`;
  body+=`<div class="toolbar">`
    +`<input id="mapGoText" class="text-input" placeholder="MGRS or lat, lon" value="${esc(m.goText||'')}">`
    +`<button class="secondary" id="mapGoTo">GO</button>`
    +`<button class="secondary" id="mapUseCentre">USE MAP CENTRE</button>`
    +(hostOnly||!receiverAction('aircraft')?'':`<button class="secondary" id="mapUseAircraft"${air?.available?'':' disabled'}>AIRCRAFT</button>`
    +`<button class="secondary" id="mapFeedToggle">${m.doc?.engine_feed?.running?'STOP FEEDING GOGGLES':'FEED GOGGLES MAP'}</button>`)
    +`<span class="muted" id="mapPickState"></span></div>`;
  if(!hostOnly&&receiverAction('aircraft')){
    body+=`<div class="kv"><span>Aircraft</span><span>${aircraftReadout(air)}</span></div>`;
    if(air?.advice && air.advice.quality!=='good' && air.advice.message)
      body+= air.advice.quality==='none' ? notice(air.advice.message,'warn') : notice(air.advice.message);
  }
  if(m.goError) body+=notice(safeErr(m.goError),'error');
  if(m.mapError) body+=notice(safeErr(m.mapError),'error');
  else body+=notice('Click the map to set the centre, or drag the marker. The box is the area that will be packaged, drawn from the width and height below. The basemap is the source selected below, through the same URL the build uses — so gaps here are gaps in that provider.');
  return panel('AREA',body);
}

function mapsRectBounds(L){
  const f=mapsState().form;
  if(String(f.lat).trim()===''||String(f.lon).trim()==='') return null;
  const lat=Number(f.lat), lon=Number(f.lon);
  if(!isFinite(lat)||!isFinite(lon)) return null;
  if(Math.abs(lat)>90||Math.abs(lon)>180) return null;
  const w=Number(f.width)||0; const h=Number(f.height||f.width)||0;
  if(!(w>0&&h>0)) return null;
  const dLat=(h/2)/110.574;
  const dLon=(w/2)/(111.320*Math.max(0.01,Math.cos(lat*Math.PI/180)));
  return L.latLngBounds([lat-dLat,lon-dLon],[lat+dLat,lon+dLon]);
}

async function initMapPicker(){
  const m=mapsState();
  const host=$('#mapPick'); if(!host) return;
  let L;
  try{ L=await loadLeaflet(); }
  catch(e){ m.mapError=e; const s=$('#mapPickState'); if(s) s.textContent='map library unavailable'; return; }
  if(!L||state.view!=='maps') return;
  m.mapError=null;
  const f=m.form;
  const start=(isFinite(Number(f.lat))&&f.lat!=='')?[Number(f.lat),Number(f.lon)]:[39.8283,-98.5795];
  const map=L.map(host,{attributionControl:true}).setView(start,(f.lat==='')?4:11);
  m.mapObj=map;
  const layer=L.tileLayer(`/api/maps/tile?source=${encodeURIComponent(f.source)}&z={z}&x={x}&y={y}`,
    {maxZoom:20,attribution:esc(f.source)});
  layer.addTo(map); m.mapLayer=layer;
  let marker=null, rect=null;
  const redraw=()=>{
    const lat=Number(f.lat), lon=Number(f.lon);
    if(f.lat!==''&&isFinite(lat)&&isFinite(lon)){
      if(marker) marker.setLatLng([lat,lon]);
      else{
        marker=L.marker([lat,lon],{draggable:true}).addTo(map);
        marker.on('dragend',()=>{ const c=marker.getLatLng(); setCentre(c.lat,c.lng); });
      }
    }
    const b=mapsRectBounds(L);
    if(b){ if(rect) rect.setBounds(b); else rect=L.rectangle(b,{color:'#4da3ff',weight:2,fillOpacity:0.08}).addTo(map); }
    else if(rect){ rect.remove(); rect=null; }
    const st=$('#mapPickState');
    if(st) st.textContent=(f.lat==='')?'no centre set — click the map':`centre ${Number(f.lat).toFixed(5)}, ${Number(f.lon).toFixed(5)}`;
  };
  m.mapRedraw=redraw;
  const setCentre=(lat,lon)=>{
    f.lat=lat.toFixed(6); f.lon=lon.toFixed(6); f.mgrs='';
    const la=$('#mapLat'), lo=$('#mapLon'), mg=$('#mapMgrs');
    if(la) la.value=f.lat; if(lo) lo.value=f.lon; if(mg) mg.value='';
    redraw();
  };
  m.mapSetCentre=setCentre;
  map.on('click',e=>setCentre(e.latlng.lat,e.latlng.lng));
  redraw();
  if(m.view!=='packages')cotDrawPlayers();
  setTimeout(()=>map.invalidateSize(),0);
}

function mapsFormPanel(){
  const m=mapsState(); const f=m.form; const d=m.doc||{};
  const srcs=Object.keys(d.sources||{});
  const opts=srcs.map(n=>`<option value="${esc(n)}"${n===f.source?' selected':''}>${esc(n)}</option>`).join('');
  const zopt=(sel,lo,hi)=>Array.from({length:hi-lo+1},(_,i)=>lo+i)
    .map(z=>`<option value="${z}"${z===Number(sel)?' selected':''}>z${z}</option>`).join('');
  let body=`<div class="kv"><span>Source</span><span><select id="mapSrc">${opts}</select></span></div>`
    +`<div class="kv"><span>Centre — latitude</span><span><input id="mapLat" class="text-input" value="${esc(f.lat)}" placeholder="40.0150"></span></div>`
    +`<div class="kv"><span>Centre — longitude</span><span><input id="mapLon" class="text-input" value="${esc(f.lon)}" placeholder="-105.2705"></span></div>`
    +`<div class="kv"><span>…or MGRS</span><span><input id="mapMgrs" class="text-input" value="${esc(f.mgrs)}" placeholder="13TDE7691529457"></span></div>`
    +`<div class="kv"><span>Width (km)</span><span><input id="mapW" class="freq-input" value="${esc(f.width)}"></span></div>`
    +`<div class="kv"><span>Height (km, blank = square)</span><span><input id="mapH" class="freq-input" value="${esc(f.height)}"></span></div>`
    +`<div class="kv"><span>Minimum zoom</span><span><select id="mapZmin">${zopt(f.zmin,0,20)}</select></span></div>`
    +`<div class="kv"><span>Maximum zoom</span><span><select id="mapZmax">${zopt(f.zmax,0,20)}</select></span></div>`
    +`<div class="kv"><span>Size budget (MB)</span><span><input id="mapBudget" class="freq-input" value="${esc(f.budget)}"></span></div>`
    +`<div class="kv"><span>Package name (optional)</span><span><input id="mapName" class="text-input" value="${esc(f.name)}"></span></div>`;
  const est=m.est?.estimate;
  if(est){
    const mb=b=>`${(b/1048576).toFixed(b<10485760?1:0)} MB`;
    const sm=est.sample||{}; const rb=est.rectangle?.bounds;
    if(rb) body+=kv('Bounds',`${rb.south.toFixed(4)}, ${rb.west.toFixed(4)} → ${rb.north.toFixed(4)}, ${rb.east.toFixed(4)}`,false);
    body+=kv('Zoom range',`z${est.zmin}–z${est.zmax}`,false);
    body+=kv('Tiles per zoom',est.per_zoom.map(z=>`z${z.zoom}: ${z.tiles.toLocaleString()}`).join(' · '),false);
    body+=kv('Total tiles',est.tiles.toLocaleString(),false);
    body+=kv('Download',`${mb(est.download_bytes)} at ${(est.tile_bytes/1024).toFixed(1)} KB per tile `
      +(est.measured?'(measured from this source)':'(assumed — press ESTIMATE to measure)'),false);
    body+=kv('Final .sqlite',`${mb(est.sqlite_bytes)} — tiles plus ${((est.sqlite_overhead_ratio-1)*100).toFixed(1)}% measured SQLite overhead`,false);
    const dep=est.deployment;
    if(dep&&m.view!=='packages') body+=notice(esc(dep.message)+' '+esc(dep.scope),
      dep.level==='over_ceiling'?'error':(dep.level==='ok'?'':'warn'));
    if(sm.note) body+=notice(esc(sm.note), sm.finding==='no_coverage'?'error':(sm.measured?'':'warn'));
  }
  body+=notice(`The budget limits tile downloads for this PC build; it is not receiver free space. Longest side is capped at ${d.max_side_km??100} km.`,'warn');
  if(advancedOn()){
    body+=notice('Press ESTIMATE to size the area against the real provider: measured tile sizes across the bundled sources run from under 1 KB to ~98 KB, so a package is not predictable from its area alone.');
    body+=noticeDetail('Tiles are stored only if they are 256×256 JPEG or PNG, which is what the MAX renderer accepts. Anything else is REJECTED and counted — never resized, because a stretched tile draws a plausible, wrong map.');
  }
  body+=`<div class="toolbar">`
    +`<button class="secondary" id="mapEstimate">ESTIMATE</button>`
    +`<button class="action" id="mapBuild"${m.est?.budget?.fits?'':' disabled'}>BUILD PACKAGE</button></div>`;
  return panel('NEW MAP',body);
}

function mapsEstimatePanel(){
  const m=mapsState(); const e=m.est; if(!e) return '';
  const est=e.estimate, b=e.budget;
  const warn=(e.rectangle.warnings||[]).length;
  const verdict = b.fits ? (warn?val('PASS — WITH WARNINGS','warnc'):val('PASS','good')) : val('FAIL — OVER BUDGET','bad');
  let body=kv('Result',verdict,false)
    +kv('Size',`${(est.bytes/1048576).toFixed(1)} MB of a ${(b.budget_bytes/1048576).toFixed(0)} MB budget · ${est.tiles.toLocaleString()} tiles`,false);
  if(!b.fits) body+=notice(`Over by ${(b.over_by_bytes/1048576).toFixed(0)} MB — ${b.advice}.`,'error');
  (e.rectangle.warnings||[]).forEach(w=>{ body+=notice(w,'warn'); });
  body+=`<div class="toolbar">`
    +`<button class="secondary" id="estDetails">${m.estOpen?'HIDE DETAILS':'DETAILS'}</button></div>`;
  if(m.estOpen){
    body+=kv('Centre',`${e.rectangle.centre.lat.toFixed(5)}, ${e.rectangle.centre.lon.toFixed(5)}`)
      +kv('Centre (MGRS)',e.centre_mgrs)+kv('Area',`${e.rectangle.width_km} × ${e.rectangle.height_km} km`,false);
    body+=`<table><thead><tr><th>ZOOM</th><th>TILES</th><th>SIZE</th></tr></thead><tbody>`
      +est.per_zoom.map(r=>`<tr><td><code>z${r.zoom}</code></td><td>${r.tiles.toLocaleString()}</td>`
        +`<td>${(r.bytes/1048576).toFixed(1)} MB</td></tr>`).join('')+`</tbody></table>`;
  }
  return panel('ESTIMATE',body);
}

function mapsBuildPanel(){
  const b=mapsBuildState(); if(!b) return '';
  if(!b.running&&!b.result&&!b.error) return '';
  const bpct=(b.tiles_total>0)?Math.min(100,Math.round((b.stored||0)/b.tiles_total*100)):null;
  let body=kv('State',b.running
      ?`${b.phase||'FETCHING'} — ${b.stored??0}${b.tiles_total>0?` / ${b.tiles_total}`:''} tiles`+(bpct!=null?` (${bpct}%)`:'')
      :(b.error?'FAILED':'COMPLETE'),false);
  if(b.running) body+=`<div class="toolbar"><button class="secondary" id="mapCancel">CANCEL</button></div>`;
  if(b.error) body+=notice(humanError(b.error.message||b.error.code),'error');
  if(mapsState().buildPollError)body+=kv('Progress observation',mapsState().buildPollError,false);
  if(!advancedOn()){
    if(b.result) body+=kv('Built',`${b.target||'—'} · ${(b.result.file_bytes/1048576).toFixed(2)} MB`,false);
    return panel('BUILD',body);
  }
  body+=kv('Target',b.target||'—')+kv('Tiles stored',b.stored??0)+kv('Tiles missing',b.missing??0)+kv('Bytes',(b.bytes??0).toLocaleString());
  if(b.result){
    body+=kv('File',`${(b.result.file_bytes/1048576).toFixed(2)} MB`,false)+kv('SHA-256',b.result.sha256)
      +kv('Zooms stored',Object.entries(b.result.zooms||{}).map(([z,n])=>`z${z}:${n}`).join('  '))
      +kv('Requested zooms',`z${b.result.requested_zoom_min}–z${b.result.requested_zoom_max}`,false)
      +kv('Formats detected',Object.entries(b.result.formats_detected||{}).map(([k,v])=>`${k}:${v}`).join(', '));
    if(b.result.zoom_max!==b.result.requested_zoom_max)
      body+=notice('The stored zoom range is narrower than requested — the provider had no tiles at the top level.','warn');
  }
  return panel('BUILD',body);
}

function mapsLibraryPanel(){
  const m=mapsState(); const d=m.doc||{}; const pkgs=d.packages||[]; const ovs=d.overlays||[];
  let body=kv('Total on this PC',`${((d.packages_bytes||0)/1048576).toFixed(1)} MB`,false);
  if(advancedOn()){
    body+=kv('Directory',d.directory||'—')+kv('Overlays',ovs.length);
    if(d.device?.note)body+=notice(d.device.note);
  }
  body+=`<h3>TILE SOURCES</h3>`;
  body+=pkgs.length
    ? `<table><thead><tr><th>NAME</th><th>SOURCE</th><th>ZOOM</th><th>TILES</th><th>SIZE</th><th></th></tr></thead><tbody>`
      +pkgs.map(p=>`<tr><td class="row-name">${esc(p.name)}</td>`
        +`<td>${esc(p.source||'—')}${p.imported?' <span class="muted">· imported</span>':''}</td>`
        +`<td><code>${p.zoom_min!=null?`z${p.zoom_min}–z${p.zoom_max}`:'—'}</code></td>`
        +`<td>${p.tiles??'—'}</td><td>${(p.bytes/1048576).toFixed(2)} MB</td>`
        +`<td><button class="secondary" data-map-delete="${esc(p.name)}" aria-label="Delete ${esc(p.name)} from this PC"${m.deleteBusy?' disabled':''}>DELETE…</button></td></tr>`).join('')
      +`</tbody></table>`
    : '<div class="empty">NO TILE SOURCES YET</div>';
  if(m.deleteSelection){
    const names=m.deleteSelection;
    const target=names.length===1?`“${esc(names[0])}”`:`${names.length} maps`;
    body+=`<div class="toolbar" role="group" aria-label="Confirm map deletion">
      <span>Delete ${target} from this PC?</span>
      <button class="secondary" id="mapDeleteConfirm">DELETE</button>
      <button class="secondary" id="mapDeleteCancel">CANCEL</button></div>`;
  }
  if(m.deleteError)body+=notice(humanError(m.deleteError),'error');
  body+=`<div class="toolbar">`
    +`<input class="text-input" id="mapImportPath" spellcheck="false" autocomplete="off" placeholder="Map file (.sqlite)" value="${esc(m.importPath||'')}">`
    +`<button class="secondary" id="mapImportBrowse">BROWSE…</button>`
    +`<button class="action" id="mapImport"${m.importBusy?' disabled':''}>${m.importBusy?'IMPORTING…':'IMPORT MAP'}</button></div>`;
  body+=notice('Choose a .sqlite map file, including an ATAK cache. Mapster copies it into the library.');
  if(m.importError) body+=notice(humanError(m.importError.message||m.importError),'error');
  if(m.importResult) body+=notice(`Imported “${esc(m.importResult.source?.name||m.importResult.path||'map')}” — ${m.importResult.tiles_stored} tiles, z${m.importResult.zoom_min}–z${m.importResult.zoom_max}.`,'');
  if(advancedOn() && d.legacy_maps_available){
    body+=`<div class="toolbar"><button class="secondary" id="mapImportLegacy"${m.legacyImportBusy?' disabled':''}>
      ${m.legacyImportBusy?'IMPORTING…':'IMPORT LEGACY MAPS'}</button></div>`;
    body+=notice('Copies maps from the old library on this PC. Existing filenames are skipped.');
    if(m.legacyImportResult){
      const {copied,skipped,failed,metadata_failed}=m.legacyImportResult;
      body+=notice(`Imported ${copied} maps. Skipped ${skipped} existing or unsupported files. ${failed} maps and ${metadata_failed} metadata files could not be copied.`,failed||metadata_failed?'warn':'');
    }
    if(m.legacyImportError)body+=notice(humanError(m.legacyImportError),'error');
  }
  body+=`<h3>ADD A GRG TO AN EXISTING MAP</h3>`;
  body+=notice('Create a new map with a raster KMZ or KML overlay.');
  body+=`<div class="toolbar map-file-actions">`
    +`<input class="text-input" id="mapOverlayPath" placeholder="Path to a raster .kmz or .kml GRG" value="${esc(m.overlayPath||'')}"${m.overlayBusy?' disabled':''}>`
    +`<button class="secondary" id="mapOverlayBrowse"${m.overlayBusy?' disabled':''}>BROWSE…</button>`
    +`<button class="secondary" id="mapGrgInspect"${m.overlayBusy?' disabled':''}>CHECK GRG PLACEMENT</button></div>`;
  body+=`<div class="toolbar map-file-actions">`
    +`<label>Base map <select id="mapGrgBase">${pkgs.map(p=>`<option value="${esc(p.name)}"${m.grgBase===p.name?' selected':''}>${esc(p.name)}</option>`).join('')}</select></label>`
    +`<label>New map name <input id="mapGrgName" value="${esc(m.grgName||'')}" placeholder="Basemap_with_GRG"></label>`
    +`<button class="action" id="mapGrgFlatten"${!pkgs.length||m.overlayBusy||mapsBuildState()?.running?' disabled':''}>CREATE COMPOSITE MAP</button></div>`;
  if(advancedOn())body+=notice('Uses existing tiles and zoom levels. Vector or linked KML and overlays crossing the date line are unsupported.');
  if(m.grgPreview){
    const b=m.grgPreview.bounds;
    body+=kv('GRG bounds',`${b.south.toFixed(6)}, ${b.west.toFixed(6)} → ${b.north.toFixed(6)}, ${b.east.toFixed(6)}`,false);
    body+=m.grgPreview.images.map(i=>kv(i.name,`${i.width} × ${i.height} px · ${Math.round(i.opacity*100)}% opacity`,false)).join('');
  }
  if(m.overlayError)body+=notice(humanError(m.overlayError.message||m.overlayError),'error');
  if(ovs.length)body+=`<details><summary>PREVIOUSLY IMPORTED OVERLAY RECORDS</summary>`
    +notice('Old records are not maps. Select the source KMZ/KML above.')
    +ovs.map(o=>kv(o.name,'Import record only',false)).join('')+'</details>';
  if(advancedOn() && pkgs.length)body+=`<div class="toolbar"><button class="secondary" id="mapClearLocal"${m.deleteBusy?' disabled':''}>CLEAR LOCAL PACKAGES…</button></div>`;
  return panel('PACKAGE LIBRARY',body);
}

/* ===========================================================================
   Deploy (receiver-dependent -> degrades to RECEIVER_REQUIRED)
   =========================================================================== */
const DEPLOY_STAGE_BLURB={
  'validating':'Checking every tile is drawable, before anything leaves this PC.',
  'starting map server':'Bringing up the package server on this PC.',
  'serving':'Package server is up. The aircraft fetches from here.',
  'transferring':'The unit is downloading the package or verifying an existing copy.',
  'verifying':'The unit is checking the SHA-256 it received.',
  'activating':'Package accepted. Waiting for the renderer to pick it up.',
  'renderer active':'The unit reports it is drawing this map.'
};
function deployStageList(job){
  const stages=job?.stages||[];
  if(!stages.length) return '';
  const cur=stages.indexOf(job.stage);
  const failedAt=job?.error?stages.indexOf(job.error.stage):-1;
  return `<table><tbody>`+stages.map((st,i)=>{
    let mark='·', cls='muted';
    if(failedAt>=0&&i===failedAt){ mark='✕'; cls='bad'; }
    else if(failedAt>=0&&i<failedAt){ mark='✓'; cls='good'; }
    else if(failedAt<0&&job.deployed){ mark='✓'; cls='good'; }
    else if(failedAt<0&&i<cur){ mark='✓'; cls='good'; }
    else if(failedAt<0&&i===cur&&job.running){ mark='▸'; cls=''; }
    else if(failedAt<0&&i===cur){ mark='✓'; cls='good'; }
    return `<tr><td class="${cls} deploy-step-marker">${mark}</td><td class="row-name">${esc(st.toUpperCase())}</td>`
      +`<td class="muted">${esc(DEPLOY_STAGE_BLURB[st]||'')}</td></tr>`;
  }).join('')+`</tbody></table>`;
}
function deployResultPanel(r){
  let b=kv('Map',r.name)+kv('Projection',r.projection,false)
    +kv('Zoom',r.zoom_min!=null?`z${r.zoom_min}–z${r.zoom_max}`:'—',false)
    +kv('Tiles',r.tiles??'—',false)+kv('Package size',`${(r.bytes/1048576).toFixed(2)} MB`,false);
  if(r.slot) b+=kv('Slot',String(r.slot),false);
  b+=kv('SHA-256',r.sha256)+kv('Served from',r.served_from||'—')
    +kv('Renderer',r.renderer==='ACTIVE'?val('ACTIVE','good'):val(r.renderer||'—','bad'),false);
  return b;
}

function mapsDeployPanel(){
  const m=mapsState(), dp=deployState(), job=dp.job;
  const pkgs=m.doc?.packages||[];
  const busy=!!job?.running;
  const opts=pkgs.map(p=>`<option value="${esc(p.name)}"${p.name===dp.name?' selected':''}>${esc(p.name)} — ${(p.bytes/1048576).toFixed(1)} MB</option>`).join('');
  let body=`<div class="kv"><span>Package</span><span><select id="depPkg"${busy?' disabled':''}>`
    +`<option value="">— choose —</option>${opts}</select></span></div>`;
  const v=m.doc?.vrx;
  const rt=state.vrxRuntime;
  body+=notice('Deploy a built dataset to the configured receiver over its runtime bridge. Installing the Mapster engine software on a receiver is the Ascent Control host (Widget Manager); this sends map datasets to a receiver that already has it.','warn');
  body+=`<div class="toolbar">`
    +(receiverAction('deploy')?`<button class="action" id="depGo"${busy||!dp.name?' disabled':''}>${busy?'LOADING…':'LOAD MAP DATASET'}</button>`:'')
    +(receiverAction('clear-cache')?`<button class="secondary" id="depRemove"${busy?' disabled':''}>CLEAR VRX MAP CACHE</button>`:'')
    // (c) explicit VRX map-status read, and (b) clear dropped CoT points.
    +(receiverAction('status')?`<button class="secondary" id="depCheck"${busy?' disabled':''}>CHECK VRX</button>`:'')
    +(receiverAction('visibility')?`<button class="secondary" data-map-overlay="show"${busy||dp.overlayBusy?' disabled':''}>SHOW MAP NOW</button>
    <button class="secondary" data-map-overlay="hide"${busy||dp.overlayBusy?' disabled':''}>HIDE MAP</button>`:'')
    +(receiverAction('clear-cot')?`<button class="secondary" id="depClearCot"${busy?' disabled':''}>CLEAR DROPPED POINTS</button>`:'')
    +(receiverAction('manual-plan')?`<button class="secondary" id="depManual"${busy?' disabled':''}>MANUAL STEPS…</button>`:'')
    +`</div>`;
  if(dp.clearResult) body+=notice(dp.clearResult,'');
  if(dp.showOverlayResult) body+=notice(dp.showOverlayResult,'');
  if(dp.cotResult) body+=notice(dp.cotResult,dp.cotResultCls||'');
  body+=kv('Mapster on VRX', v?.widget_active?val('ON SCREEN','good')
      :(!v?.connected?val(rt?.connected?'NOT READ':'NOT CONNECTED','muted')
        :v?.map_file_missing?val('MAP FILE MISSING — PRESS LOAD MAP DATASET TO SEND IT AGAIN','bad')
        :v?.overlay_attached===true?val('OVERLAY ATTACHED','good')
        :v?.overlay?.live===false?val('OVERLAY STATUS UNAVAILABLE','warnc')
        :v?.engine_publishing?val('DISPLAY STATUS NOT CONFIRMED','warnc')
        :val(v.renderer||'IDLE','warnc')),false);
  if(v?.connected) body+=kv('Map loaded',v?.map?`${esc(v.map)}${v.zoom_min!=null?` · z${v.zoom_min}–z${v.zoom_max}`:''}`:'none',false);
  if(v && !v.connected && v.reason) body+=notice(v.reason);
  // (d) VRX runtime bridge link: connect / disconnect / probe. The same bridge the
  // deploy path uses, so a green probe here means the same thing it means there.
  body+=`<h3>RECEIVER RUNTIME LINK</h3>`;
  const linked=!!rt?.connected;
  body+=kv('Runtime bridge',linked?val(`CONNECTED · ${esc(rt.adapter||'vrx-bridge')}`,'good')
      :(rt?.probe?.reachable?val('REACHABLE (not adopted)','warnc')
        :val(rt?.reason?'NO RECEIVER':(rt?.probe?.error||'NOT CONNECTED'),'muted')),false);
  if(rt?.reason) body+=notice(rt.reason);
  else if(rt?.probe&&!rt.probe.reachable&&rt.probe.message) body+=notice(humanError(rt.probe.message),'warn');
  body+=`<div class="toolbar">`
    +(receiverAction('connect')?`<button class="secondary" id="rtConnect"${state.vrxRuntimeBusy?' disabled':''}>CONNECT RUNTIME</button>`:'')
    +(receiverAction('connect')?`<button class="secondary" id="rtDisconnect"${!linked||state.vrxRuntimeBusy?' disabled':''}>DISCONNECT</button>`:'')
    +`<button class="secondary" id="rtProbe"${state.vrxRuntimeBusy?' disabled':''}>PROBE</button>`
    +`</div>`;
  if(state.vrxRuntimeError) body+=notice(humanError(state.vrxRuntimeError),'error');
  if(job&&(job.running||job.error)){
    if(job.map_server_running) body+=kv('Serving from',`${job.map_server_root} · port ${job.map_server_port}`);
    body+=deployStageList(job);
  }
  if(job?.error){
    body+=notice(`FAILED AT ${String(job.error.stage||'?').toUpperCase()} — ${job.error.code}: ${job.error.message}`,'error');
  }else if(job?.deployed&&job.result){
    body+=notice('MAP LOADED on the receiver.','');
    if(advancedOn()) body+=deployResultPanel(job.result);
  }
  if(dp.error) body+=notice(humanError(dp.error),'error');
  if(dp.showManual){
    const pl=dp.manual;
    body+=notice('Manual fallback. These commands put a built package onto a receiver from a root shell.','warn');
    if(pl) body+=`<table><thead><tr><th>#</th><th>WHERE</th><th>COMMAND</th></tr></thead><tbody>`
      +pl.steps.map(st=>`<tr><td class="row-name">${st.n}</td><td>${esc(st.where)}</td><td><pre class="deploy-step-command">${esc(st.command)}</pre></td></tr>`).join('')
      +`</tbody></table>`;
  }
  return panel('DEPLOY TO VRX',body);
}

function bindDeploy(){
  const dp=deployState();
  bindStoredMapSelection();
  const sel=$('#depPkg');
  if(sel) sel.onchange=()=>{ dp.name=sel.value; dp.job=null; dp.manual=null; dp.clearResult=null; render(); };
  const go=$('#depGo');
  if(go) go.onclick=async()=>{
    if(!receiverAction('deploy'))return;
    if(!dp.name){ dp.error='Choose a package first.'; render(); return; }
    dp.error=null;
    try{ dp.job=await post('/api/maps/deploy',{name:dp.name}); render(); pollDeploy(); }
    catch(e){ dp.error=e; render(); }
  };
  $('#depRemove')?.addEventListener('click',async()=>{
    dp.error=null; dp.clearResult=null;
    try{ const r=await post('/api/maps/clear',{delete_files:true});
      dp.clearResult=`Removed from the receiver (${r.files_removed??0} file(s) deleted). Deploy again to put a map back.`;
      dp.job=null; }
    catch(e){ dp.error=e; }
    await reloadMaps(); render();
  });
  document.querySelectorAll('[data-map-overlay]').forEach(button=>button.addEventListener('click',async()=>{
    const action=button.dataset.mapOverlay;
    if(dp.overlayBusy||!receiverAction('visibility'))return;
    dp.overlayBusy=true; dp.error=null; dp.showOverlayResult=null; render();
    try{
      const result=await post(`/api/maps/${action}-overlay`,{});
      if(result?.ok!==true)throw Error(result?.message||'The receiver did not confirm the overlay.');
      dp.showOverlayResult=result.message||(action==='hide'?'Map visibility saved as hidden.':'The receiver confirmed the overlay is attached.');
    }catch(e){ dp.error=e; }
    finally{ dp.overlayBusy=false; await reloadMaps(); render(); }
  }));
  // (c) CHECK VRX -- explicit map-status read (connects on demand, then reports).
  $('#depCheck')?.addEventListener('click',async()=>{
    if(!receiverAction('status'))return;
    dp.error=null;
    try{ await post('/api/maps/vrx-status',{}); }catch(e){ dp.error=e; }
    await reloadMaps(); await reloadVrxRuntime(); render();
  });
  // (b) CLEAR DROPPED POINTS -- clear the receiver's CoT markers (not live contacts).
  $('#depClearCot')?.addEventListener('click',async()=>{
    if(!confirm('Clear dropped TAK points from this receiver?\n\n'
      +'Route points and markers are removed. Live contacts — people and\n'
      +'vehicles still transmitting — stay on the map.')) return;
    dp.error=null; dp.cotResult=null;
    try{
      const r=await post('/api/maps/clear-cot',{scope:'markers'});
      dp.cotResult=r&&r.ok
        ? 'Clear request sent. Confirm the points disappear on the receiver. Markers still broadcast by a TAK client can reappear; live contacts are excluded.'
        : humanError((r&&(r.message||r.error))||'The receiver refused.');
      dp.cotResultCls=r&&r.ok?'':'warn';
    }catch(e){ dp.error=e; }
    render();
  });
  // (d) Runtime bridge link: connect / disconnect / probe.
  const rtAct=async fn=>{
    if(state.vrxRuntimeBusy) return;
    state.vrxRuntimeBusy=true; state.vrxRuntimeError=null; render();
    try{ await fn(); }catch(e){ state.vrxRuntimeError=e; }
    finally{ state.vrxRuntimeBusy=false; await reloadMaps(); render(); }
  };
  $('#rtConnect')?.addEventListener('click',()=>rtAct(async()=>{
    await post('/api/vrx-runtime/connect',{}); await reloadVrxRuntime(); }));
  $('#rtDisconnect')?.addEventListener('click',()=>rtAct(async()=>{
    await post('/api/vrx-runtime/disconnect',{}); await reloadVrxRuntime(); }));
  $('#rtProbe')?.addEventListener('click',()=>rtAct(async()=>{
    state.vrxRuntime=await fetchJson('/api/vrx-runtime',true); }));
  const mb=$('#depManual');
  if(mb) mb.onclick=async()=>{
    dp.showManual=!dp.showManual; dp.error=null;
    if(dp.showManual&&dp.name&&!dp.manual){
      try{ dp.manual=await post('/api/maps/deploy-plan',{name:dp.name}); }
      catch(e){ dp.error=e; }
    }
    render();
  };
}
async function pollDeploy(){
  const dp=deployState();
  if(dp.polling) return;
  const observation={};dp.polling=observation;
  try{
    for(;;){
      await new Promise(r=>setTimeout(r,700));
      const job=await fetchJson('/api/maps/deploy',true,10000);
      if(!job||typeof job.running!=='boolean')break;
      dp.job=job;dp.error=null;
      if(state.view==='maps')render();
      if(!dp.job.running) break;
    }
  }catch(e){ dp.error=e;if(state.view==='maps')render(); }
  finally{ if(dp.polling===observation)dp.polling=false; }
}

async function reloadVrxRuntime(){
  state.vrxRuntime=await fetchJson('/api/vrx-runtime',true);
}

/* ===========================================================================
   Map storage + stored-map selection (receiver-dependent)
   =========================================================================== */
function mapStoragePanel(){
  const st=state.mapStorage;
  if(st===null&&!state.mapStorageLoading){ state.mapStorageLoading=true; refreshMapStorage(); }
  if(!st) return '';
  const gb=b=>b>=1073741824?(b/1073741824).toFixed(1)+' GB':(b/1048576).toFixed(0)+' MB';
  let b='';
  (st.stores||[]).forEach(x=>{ b+=kv(x.kind+(x.is_sd?'':' (built in)'),gb(x.free_bytes)+' free of '+gb(x.total_bytes),false); });
  // (a) Select a map already stored on the receiver.
  const dp=deployState(), selBusy=!!dp.job?.running;
  const catalog=st.catalog;
  if(catalog){
    b+=`<h3>STORED ON THE RECEIVER</h3>`;
    const rows=catalog.maps||[];
    if(rows.length){
      b+=`<table><thead><tr><th>MAP</th><th>PROJECTION</th><th></th></tr></thead><tbody>`
        +rows.map(row=>`<tr><td class="row-name">${esc(row.package_name||row.active_map_name||row.name||row.path||row.id)}</td>`
          +`<td><code>${esc(row.projection||'—')}</code></td>`
          +`<td><button class="secondary" data-stored-map="${esc(row.id)}"${selBusy||!row.selectable?' disabled':''}>USE THIS MAP</button></td></tr>`).join('')
        +`</tbody></table>`;
      if(catalog.naming_pending) b+=notice('Identifying stored map names…');
    } else {
      b+=kv('Stored maps','No deployed maps found in receiver storage',false);
    }
  } else if(st.catalog_error){
    b+=`<h3>STORED ON THE RECEIVER</h3>`+notice(humanError(st.catalog_error),'warn');
  }
  if(st.storage_sizes_reason&&!(st.stores||[]).length) b+=notice(st.storage_sizes_reason,'warn');
  if(!st.reachable&&!catalog) return panel('MAP STORAGE',notice(st.reason||'Receiver storage is not reachable.','warn'));
  return panel('MAP STORAGE',b||notice('No storage reported.','warn'));
}
function bindStoredMapSelection(){
  const dp=deployState(); const st=state.mapStorage;
  $$('[data-stored-map]').forEach(button=>button.addEventListener('click',async()=>{
    if(dp.job?.running)return;
    const row=st?.catalog?.maps?.find(item=>item.id===button.dataset.storedMap);
    if(!row?.selectable)return;
    dp.error=null;
    try{
      dp.job=await post('/api/maps/select-stored',{id:row.id,token:row.token,
        expected_target:st.catalog_expected_target});
      render(); pollDeploy();
    }catch(e){ dp.error=e; render(); }
  }));
}
async function refreshMapStorage(){
  try{
    const response=await fetch('/api/maps/storage',{cache:'no-store'});
    state.mapStorage=await response.json();
  }catch(error){ state.mapStorage={reachable:false,reason:'Storage could not be read.'}; }
  finally{
    state.mapStorageLoading=false;
    if(state.view==='maps'){ const el=$('#mapStorageReadout'); if(el){ el.innerHTML=mapStoragePanel(); bindStoredMapSelection(); } }
  }
}

/* ===========================================================================
   RC zoom (configure/observe; receiver-dependent for apply)
   =========================================================================== */
function rcZoomReadout(z){
  const source=z?.source_status||{}, binding=z?.binding||{}, bridge=z?.bridge_result;
  const engine=z?.engine_observation;
  const controls={off:'Off',configured_off:'Saved; control off',waiting_input:'Waiting for input',watching:'Watching selected source',
    runtime_unavailable:'Receiver status unavailable',unconfigured:'Not configured',unavailable_or_pending:'Awaiting engine configuration acceptance'};
  let body=kv('SOURCE',binding.source||'Not saved',false)+kv('CHANNEL',binding.channel?`CH${binding.channel}`:'Not saved',false)
    +kv('CONTROL STATUS',controls[z?.control_state]||z?.control_state||'Unknown',false)
    +kv('Control owner',z?.owner||'Unknown',false)
    +kv('Bridge send result',z?.owner==='vrx_map_engine'?'Receiver engine control':bridge?.state||'Not sent',false)
    +kv('Engine zoom observation',engine?.state==='observed'?'observed':'Not observed; file ACK is not engine acceptance',false);
  if(source.code) body+=notice(esc(source.code)+': '+esc(source.message||''),'warn');
  if(z?.last_error) body+=notice(humanError(z.last_error),'warn');
  return body;
}
function rcZoomPanel(){
  const z=state.rcZoom;
  if(!z) return panel('MAP ZOOM FROM AN RC CHANNEL',loadingValues());
  const b=state.rcZoomDraft||z.binding||{source:'aircraft_crsf'};
  const mode=(state.rcZoomDraft&&state.rcZoomMode)||(b.zoom_min!=null?'range':'switch');
  const aircraft=['aircraft_crsf','aircraft_mavlink'].includes(b.source);
  const enabled=b.enabled??z.enabled_saved??false;
  let body=`<div id="rcZoomReadout">${rcZoomReadout(z)}</div>`;
  if(state.rcZoomFeedback) body+=notice(state.rcZoomFeedback);
  if(state.rcZoomError) body+=notice(humanError(state.rcZoomError),'error');
  body+=`<div class="kv"><span>CHANNEL</span><span><select id="rcCh">`
    +Array.from({length:16},(_,i)=>`<option value="${i+1}"${(b.channel||7)===i+1?' selected':''}>${i+1}</option>`).join('')
    +`</select></span></div>`;
  body+=`<div class="kv"><span>SOURCE</span><span><select id="rcSrc">`
    +`<option value="aircraft_crsf"${b.source==='aircraft_crsf'?' selected':''}>Aircraft CRSF — VRX serial RX mirror</option>`
    +`<option value="aircraft_mavlink"${b.source==='aircraft_mavlink'?' selected':''}>Aircraft MAVLink — VRX serial RX mirror</option>`
    +`<option value="self"${b.source==='self'?' selected':''}>Host-generated CRSF channels (LIVE)</option>`
    +`<option value="observed"${b.source==='observed'?' selected':''}>Observed MSP_RC (OSD stream; optional)</option>`
    +`</select></span></div>`;
  body+=`<div class="kv"><span>Control type</span><span><select id="rcMode">`
    +`<option value="switch"${mode==='switch'?' selected':''}>Switch — a zoom per position</option>`
    +`<option value="range"${mode==='range'?' selected':''}>Dial or slider — zoom across its travel</option>`
    +`</select></span></div>`;
  if(mode==='range'){
    const lo=b.zoom_min??12, hi=b.zoom_max??18;
    body+=`<div class="kv"><span>Zoom at one end</span><span><input class="text-input" id="rcZmin" value="${esc(lo)}"></span></div>`
      +`<div class="kv"><span>Zoom at the other</span><span><input class="text-input" id="rcZmax" value="${esc(hi)}"></span></div>`;
  } else {
    const bands=(b.bands&&b.bands.length?b.bands:[{min:172,max:600,zoom:12},{min:601,max:1300,zoom:15},{min:1301,max:1811,zoom:18}]);
    body+=`<table><thead><tr><th>POSITION</th><th>CHANNEL RANGE (CRSF TICKS)</th><th>ZOOM</th></tr></thead><tbody>`
      +bands.map((x,i)=>`<tr><td>${['LOW','MIDDLE','HIGH'][i]||i+1}</td><td><code>${x.min}–${x.max}</code></td>`
        +`<td><input class="text-input" data-rcband="${i}" data-min="${esc(x.min)}" data-max="${esc(x.max)}" value="${esc(x.zoom)}"></td></tr>`).join('')
      +`</tbody></table>`;
  }
  if(aircraft) body+=`<label class="switch-row"><span>Enable RC zoom</span><input type="checkbox" role="switch" id="rcEnabled"${enabled?' checked':''}><i></i></label>`;
  body+=`<div class="toolbar">`
    +(aircraft?`<button class="action" id="rcApply"${z.target?'':' disabled'}>APPLY TO RECEIVER</button>`:
    `<button class="action" id="rcSave">SAVE HOST SESSION</button>`
    +`<button class="secondary" id="rcStart"${z.running||!z.binding?' disabled':''}>START HOST SESSION</button>`
    +`<button class="secondary" id="rcStop"${z.running||z.enabled_saved?'':' disabled'}>STOP HOST SESSION</button>`)+`<button class="secondary" id="rcRefresh">REFRESH RECEIVER SETTINGS</button></div>`;
  body+=notice('Apply saves aircraft RC zoom on the VRX; it requires a connected receiver, which the Ascent Control host provides. Host sources require the host RC stream.','warn');
  return panel('MAP ZOOM FROM AN RC CHANNEL',body);
}
async function reloadRcZoom(){
  try{ const next=await fetchJson('/api/rc-zoom',true); if(!next.error) state.rcZoom=next; }
  catch(e){ state.rcZoomError=e; }
}
function bindRcZoom(){
  const z=state.rcZoom; if(!z) return;
  const act=async fn=>{
    if(state.rcZoomBusy) return;
    state.rcZoomBusy=true; state.rcZoomError=null; state.rcZoomFeedback=null;
    try{ await fn(); }catch(e){ state.rcZoomError=e; }
    finally{ state.rcZoomBusy=false; render(); }
  };
  const collect=()=>{
    const mode=(($('#rcMode')||{}).value)||state.rcZoomMode||'switch';
    const source=$('#rcSrc').value;
    const saved=state.rcZoomDraft||z.binding||{};
    const base={channel:Number($('#rcCh').value),source,
      enabled:['aircraft_crsf','aircraft_mavlink'].includes(source)?($('#rcEnabled')?.checked??false):true,
      system_id:saved.system_id??1,component_id:saved.component_id??1,port:saved.port??0,
      hysteresis:saved.hysteresis,min_interval_s:saved.min_interval_s};
    if(mode==='range') return {...base,zoom_min:Number($('#rcZmin')?.value??12),zoom_max:Number($('#rcZmax')?.value??18)};
    const bands=$$('[data-rcband]').map(el=>({
      min:Number(el.dataset.min),max:Number(el.dataset.max),zoom:Number(el.value),
    }));
    return {...base,bands};
  };
  for(const id of ['rcEnabled','rcCh','rcSrc','rcMode','rcZmin','rcZmax'])
    $('#'+id)?.addEventListener('change',()=>{state.rcZoomDraft=collect();state.rcZoomDirty=true;state.rcZoomMode=$('#rcMode').value;render();});
  $$('[data-rcband]').forEach(el=>el.addEventListener('change',()=>{state.rcZoomDraft=collect();state.rcZoomDirty=true;}));
  $('#rcRefresh')?.addEventListener('click',()=>act(async()=>{
    const refreshed=await fetchJson('/api/rc-zoom');
    state.rcZoom=refreshed;
    state.rcZoomDraft=null;state.rcZoomDirty=false;
  }));
  $('#rcApply')?.addEventListener('click',()=>act(async()=>{
    const target=z.target;
    if(!target) throw Error('Read the selected receiver before applying RC zoom.');
    state.rcZoom=await post('/api/rc-zoom',{action:'apply',binding:collect(),expected_target:target});
    state.rcZoomDraft=null;state.rcZoomDirty=false;
  }));
  $('#rcSave')?.addEventListener('click',()=>act(async()=>{
    state.rcZoom=await post('/api/rc-zoom',{action:'set',binding:collect()});
    state.rcZoomDraft=null;state.rcZoomDirty=false;
    state.rcZoomFeedback='Configuration saved for this host session; control is off.';
  }));
  $('#rcStart')?.addEventListener('click',()=>act(async()=>{ state.rcZoom=await post('/api/rc-zoom',{action:'start'}); }));
  $('#rcStop')?.addEventListener('click',()=>act(async()=>{ state.rcZoom=await post('/api/rc-zoom',{action:'stop'}); }));
}

/* ===========================================================================
   Page assembly
   =========================================================================== */
// Ownship uses the bound Mapster view. Discard observations on every new document,
// including a disconnect and reconnect to the same receiver during one boot.
function ownshipView(){
  const doc=mapsState().receiverDocument;
  if(!doc?.runtime_capabilities || !receiverAction('ownship')) return null;
  if(state.ownship?.doc!==doc) state.ownship={doc,busy:false,report:null,warning:null};
  return state.ownship;
}
function ownshipPanel(){
  const view=ownshipView();
  if(!view) return '';
  const report=view.report, config=report?.configuration;
  const disabled=view.busy?' disabled':'';
  let html=notice('Ownship shares aircraft position over available receiver networks. An empty callsign uses the receiver serial number.');
  html+='<button class="secondary" id="ownshipRead"'+disabled+'>READ OWNSHIP</button>';
  if(view.warning) html+=notice(view.warning,'warn');
  if(report){
    html+=kv('Receiver service',!report.installed?'Absent':report.running?'Running':'Stopped',false);
    if(!report.installed) html+=notice('Use Widget Manager to load or upgrade Mapster with Ownship.');
    const status=report.observation;
    if(status){
      html+=kv('Last observation',status.state==='clock-unset'?'Clock unset. Broadcasting stopped.':status.state.replaceAll('-',' '),false);
      html+=kv('Networks reached',status.sent+' / '+status.eligible,false);
    }
  }
  if(config){
    html+=kvControl('Enabled','<input id="ownshipEnabled" type="checkbox"'+(config.enabled?' checked':'')+disabled+'>');
    html+=kvControl('Callsign','<input id="ownshipCallsign" maxlength="48" value="'+esc(config.callsign)+'"'+disabled+'>');
    html+=kvControl('Stale after (seconds)','<input id="ownshipStale" type="number" required min="1" max="86400" value="'+esc(config.stale_seconds)+'"'+disabled+'>');
    html+=notice('Before a fresh position arrives, Ownship may send a marked 0,0 placeholder. Broadcasting stops after the timeout.');
    html+='<button class="action" id="ownshipSave"'+disabled+'>SAVE OWNSHIP</button>';
  }
  return panel('OWNSHIP',html);
}
function bindOwnship(){
  const view=ownshipView();
  if(!view) return;
  async function update(save){
    if(view.busy || view!==ownshipView()) return;
    const session=view.doc.runtime_capabilities.receiver_session;
    const config=view.report?.configuration;
    if(save && !config) return;
    const request=save?{enabled:$('#ownshipEnabled').checked,callsign:$('#ownshipCallsign').value,
      stale_seconds:Number($('#ownshipStale').value),ring:config.ring,revision:config.revision,
      expected_boot_id:session.boot_id}:null;
    if(save && (!Number.isInteger(request.stale_seconds)||request.stale_seconds<1||request.stale_seconds>86400)){
      $('#ownshipStale').reportValidity();
      return;
    }
    view.busy=true; view.warning=null; view.report=null; render();
    try{
      if(save){
        await post('/api/maps/ownship',request);
        if(view!==ownshipView()) return;
      }
      const report=await fetchJson('/api/maps/ownship');
      if(view!==ownshipView()) return;
      if(report.ok!==true || report.receiver_session?.boot_id!==session.boot_id ||
         report.receiver_session.receiver_id!==session.receiver_id) throw Error('OWNERSHIP_CHANGED');
      if(save && ['callsign','enabled','stale_seconds','ring'].some(k=>report.configuration?.[k]!==request[k]))
        throw Error('UNVERIFIED');
      view.report=report;
    }catch{
      view.warning=save?'Save unconfirmed. Read Ownship again before making changes.':'Could not verify Ownship for this receiver.';
    }finally{
      view.busy=false;
      if(view===ownshipView()) render();
    }
  }
  $('#ownshipRead')?.addEventListener('click',()=>update(false));
  $('#ownshipSave')?.addEventListener('click',()=>update(true));
}

function renderMaps(){
  const m=mapsState();
  const hostOnly=m.view==='packages';
  queueMapBuildPoll();
  let out=pageHead('MAPSTER');
  if(!m.doc&&m.error){
    out+=notice(humanError(m.error),'error');
    out+=notice('The map source list is read from the bundled ATAK customMapSource XML and from your own save directory. Nothing here needs a device.');
    out+=`<div class="toolbar"><button class="secondary" id="mapRetry">RETRY</button></div>`;
    $('#content').innerHTML=out;
    const r=$('#mapRetry'); if(r) r.onclick=()=>{ mapsState().error=null; reloadMaps().then(render); };
    return;
  }
  if(!m.doc){ out+=notice('LOADING…'); $('#content').innerHTML=out; reloadMaps().then(render); return; }
  if(m.error) out+=notice(humanError(m.error),'error')
    +'<div class="toolbar"><button class="secondary" id="mapRetry">RETRY</button></div>';
  const modeBtn=(id,label)=>`<button class="${m.view===id?'active':''}" data-mapsview="${id}">${esc(label)}</button>`;
  out+=`<div class="toolbar"><div class="segmented">`
    +modeBtn('packages','MAP BUILDER')
    +(m.doc.receiver_bound?modeBtn('receiver','RECEIVER MAP'):'')
    +`</div></div>`;
  if(hostOnly)out+=kv('Map builder','Runs on this PC without a receiver. New tile downloads require internet.',false);
  out+=`<div class="split"><div>${mapsPickerPanel()}</div><div>${mapsFormPanel()}</div></div>`;
  out+=mapsEstimatePanel();
  out+=`<section id="mapBuildProgress" aria-live="polite">${mapsBuildPanel()}</section>`;
  if(!hostOnly){
    if(receiverAction('storage'))out+=`<section id="mapStorageReadout">${mapStoragePanel()}</section>`;
    out+=mapsDeployPanel();
    if(receiverAction('rc-zoom'))out+=rcZoomPanel();
    out+=ownshipPanel();
  }
  out+=mapsLibraryPanel();
  if(!hostOnly&&receiverAction('cot'))out+=cotPanel();
  $('#content').innerHTML=out;
  $('#mapRetry')?.addEventListener('click',()=>reloadMaps().then(render));
  bindMapsView();
  bindMaps();
  if(!hostOnly){ bindDeploy(); bindRcZoom(); bindOwnship(); }
  if(!hostOnly&&receiverAction('rc-zoom')&&!state.rcZoom && !state.rcZoomLoading){
    state.rcZoomLoading=true;
    reloadRcZoom().then(render).finally(()=>{state.rcZoomLoading=false;});
  }
  if(!hostOnly&&!state.vrxRuntime&&!state.vrxRuntimeLoading){
    state.vrxRuntimeLoading=true;
    reloadVrxRuntime().then(render).finally(()=>{state.vrxRuntimeLoading=false;});
  }
}

function bindMapsView(){
  $$('[data-mapsview]').forEach(b=>b.addEventListener('click',()=>{
    mapsState().view=b.dataset.mapsview; reloadMaps().then(render); render();
  }));
}

function bindMaps(){
  const m=mapsState(); const f=m.form;
  if(m.mapObj){ try{ m.mapObj.remove(); }catch{} m.mapObj=null; m.mapRedraw=null; m.mapSetCentre=null; }
  initMapPicker();
  if(m.view!=='packages'&&receiverAction('cot')){
    bindCot();
    if(!cotState().doc&&!cotState().error) reloadCot().then(()=>{ if(state.view==='maps') render(); });
  }
  const sync=()=>{
    f.lat=$('#mapLat')?.value??f.lat; f.lon=$('#mapLon')?.value??f.lon;
    f.width=$('#mapW')?.value??f.width; f.height=$('#mapH')?.value??f.height;
    if(m.mapRedraw) m.mapRedraw();
  };
  ['#mapW','#mapH','#mapLat','#mapLon'].forEach(id=>{ const el=$(id); if(el) el.addEventListener('input',sync); });
  $('#mapSrc')?.addEventListener('change',()=>{
    f.source=$('#mapSrc').value;
    if(m.mapLayer&&m.mapObj) m.mapLayer.setUrl(`/api/maps/tile?source=${encodeURIComponent(f.source)}&z={z}&x={x}&y={y}`);
  });
  $('#mapUseCentre')?.addEventListener('click',()=>{
    if(!m.mapObj||!m.mapSetCentre) return;
    const c=m.mapObj.getCenter(); m.mapSetCentre(c.lat,c.lng);
  });
  $('#mapUseAircraft')?.addEventListener('click',()=>{
    const air=m.doc?.aircraft; if(!air?.available||!m.mapSetCentre) return;
    m.mapSetCentre(air.lat,air.lon);
    if(m.mapObj) m.mapObj.setView([air.lat,air.lon],m.mapObj.getZoom());
  });
  $('#mapFeedToggle')?.addEventListener('click',async()=>{
    const running=m.doc?.engine_feed?.running;
    const route=running?'/api/maps/aircraft/feed-engine/stop':'/api/maps/aircraft/feed-engine/start';
    try{ await post(route,{}); }catch(e){ m.mapError=e; }
    await reloadMaps(); render();
  });
  const goTo=async()=>{
    const text=$('#mapGoText')?.value?.trim()||'';
    m.goText=text; m.goError=null;
    if(!text){ m.goError='Enter an MGRS grid reference or a "lat, lon" pair.'; render(); return; }
    try{ const r=await post('/api/maps/resolve-point',{text});
      if(m.mapSetCentre){ m.mapSetCentre(r.lat,r.lon); m.mapObj?.setView([r.lat,r.lon],13); } }
    catch(e){ m.goError=e; }
    render();
  };
  $('#mapGoTo')?.addEventListener('click',goTo);
  $('#mapGoText')?.addEventListener('keydown',e=>{ if(e.key==='Enter') goTo(); });
  const read=()=>{
    f.source=$('#mapSrc')?.value??f.source;
    f.lat=$('#mapLat')?.value??''; f.lon=$('#mapLon')?.value??'';
    f.mgrs=$('#mapMgrs')?.value??''; f.width=$('#mapW')?.value??f.width;
    f.height=$('#mapH')?.value??''; f.zmin=$('#mapZmin')?.value??f.zmin;
    f.zmax=$('#mapZmax')?.value??f.zmax; f.budget=$('#mapBudget')?.value??f.budget;
    f.name=$('#mapName')?.value??'';
    const body={source:f.source,width_km:Number(f.width),zmin:Number(f.zmin),zmax:Number(f.zmax),budget_mb:Number(f.budget)};
    if(f.height) body.height_km=Number(f.height);
    if(f.mgrs.trim()) body.mgrs=f.mgrs.trim();
    else { body.lat=Number(f.lat); body.lon=Number(f.lon); }
    if(f.name.trim()) body.name=f.name.trim();
    return body;
  };
  $('#estDetails')?.addEventListener('click',()=>{ m.estOpen=!m.estOpen; render(); });
  $('#mapEstimate')?.addEventListener('click',async()=>{
    m.error=null; m.estOpen=false;
    try{ m.est=await post('/api/maps/estimate',read()); }catch(e){ m.error=e; m.est=null; } render();
  });
  $('#mapBuild')?.addEventListener('click',async()=>{
    m.error=null;
    try{ m.buildObservation=await post('/api/maps/build',{...read(),apply:true});
      m.buildPollError=null;queueMapBuildPoll();render(); await reloadMaps(); }
    catch(e){ m.error=e; } render();
  });
  if($('#mapCancel'))$('#mapCancel').onclick=cancelMapBuild;
  const deleteLocalMaps=async names=>{
    if(m.deleteBusy)return;
    m.deleteBusy=true; m.deleteSelection=null; m.deleteError=null; render();
    try{
      const result=await post('/api/maps/delete',{confirm:true,names});
      if(!result.removed?.length)m.deleteError=Error('The selected maps were already missing.');
    }catch(e){ m.deleteError=e; }
    await reloadMaps();
    m.deleteBusy=false; render();
  };
  $$('[data-map-delete]').forEach(button=>button.addEventListener('click',()=>{
    m.deleteSelection=[button.dataset.mapDelete]; render();
    $('#mapDeleteConfirm')?.focus();
  }));
  $('#mapClearLocal')?.addEventListener('click',()=>{
    const names=(m.doc?.packages||[]).map(pkg=>pkg.name);
    if(names.length){ m.deleteSelection=names; render(); $('#mapDeleteConfirm')?.focus(); }
  });
  $('#mapDeleteConfirm')?.addEventListener('click',()=>deleteLocalMaps(m.deleteSelection));
  $('#mapDeleteCancel')?.addEventListener('click',()=>{ m.deleteSelection=null; render(); });
  $('#mapImportPath')?.addEventListener('input',e=>{ m.importPath=e.target.value; });
  $('#mapImportBrowse')?.addEventListener('click',async()=>{
    m.importError=null;
    try{ const r=await post('/api/maps/import/browse',{}); if(r&&r.ok&&r.path) m.importPath=r.path; }
    catch(e){ m.importError=e; }
    render(); $('#mapImportPath')?.focus();
  });
  $('#mapImport')?.addEventListener('click',async()=>{
    const path=($('#mapImportPath')?.value||'').trim();
    if(!path){ m.importError=Error('Choose a .sqlite file to import.'); render(); return; }
    m.importBusy=true; m.importError=null; m.importResult=null; render();
    try{ const r=await post('/api/maps/import',{path}); m.importResult=r.imported; m.importPath=''; await reloadMaps(); }
    catch(e){ m.importError=e; }
    m.importBusy=false; render();
  });
  $('#mapImportLegacy')?.addEventListener('click',async()=>{
    if(m.legacyImportBusy)return;
    m.legacyImportBusy=true; m.legacyImportResult=null; m.legacyImportError=null; render();
    try{
      m.legacyImportResult=await post('/api/maps/import-legacy',{});
      await reloadMaps();
    }catch(e){ m.legacyImportError=e; }
    finally{ m.legacyImportBusy=false; render(); }
  });
  $('#mapOverlayPath')?.addEventListener('input',e=>{m.overlayPath=e.target.value;m.grgPreview=null;});
  $('#mapGrgBase')?.addEventListener('change',e=>{m.grgBase=e.target.value;});
  $('#mapGrgName')?.addEventListener('input',e=>{m.grgName=e.target.value;});
  $('#mapOverlayBrowse')?.addEventListener('click',async()=>{
    m.overlayError=null;
    try{const r=await post('/api/maps/import-overlay/browse',{}); if(r?.path){m.overlayPath=r.path;m.grgPreview=null;}}
    catch(e){m.overlayError=e;}render();
  });
  $('#mapGrgInspect')?.addEventListener('click',async()=>{
    m.overlayBusy=true;m.overlayError=null;render();
    try{m.grgPreview=await post('/api/maps/grg/preview',{path:m.overlayPath||''});}
    catch(e){m.overlayError=e;}m.overlayBusy=false;render();
  });
  $('#mapGrgFlatten')?.addEventListener('click',async()=>{
    const base=$('#mapGrgBase')?.value,name=$('#mapGrgName')?.value;
    m.grgBase=base;m.grgName=name;m.overlayError=null;m.overlayBusy=true;render();
    try{const r=await post('/api/maps/grg/flatten',{path:m.overlayPath||'',base,name,apply:true});
      m.buildObservation=r.build;queueMapBuildPoll();}
    catch(e){m.overlayError=e;}m.overlayBusy=false;render();
  });
}

/* ---- status line + boot -------------------------------------------------- */
async function pollStatus(){
  const line=$('#status');
  try{
    const r=await fetch('/status',{signal:AbortSignal.timeout(3000)});
    if(!r.ok) throw new Error('status');
    const info=await r.json();
    if(line) line.textContent=`Mapster ${info.version} · ${info.map_server?'serving':'idle'}${info.cot?' · CoT listening':''}`;
    if(line) delete line.dataset.state;
  }catch{ if(line){ line.textContent='Monitor unavailable.'; line.dataset.state='error'; } }
  finally{ setTimeout(pollStatus,4000); }
}

function boot(){
  const origin=document.referrer?.match(/^http:\/\/127[.]0[.]0[.]1:[0-9]{1,5}(?=\/|$)/)?.[0];
  if(origin && window.parent!==window){
    document.documentElement.dataset.embedded='true';
    window.addEventListener('message',event=>{
      if(event.source!==window.parent || event.origin!==origin)return;
      const context=event.data;
      if(context?.type!=='ascent:widget:presentation'||!['day','night'].includes(context.theme)||
          typeof context.advanced!=='boolean')return;
      const mode=context.theme==='day'?'light':'dark';
      document.documentElement.dataset.theme=mode;
      $('#view-theme').value=mode;
      const advanced=$('#advanced');
      if(advanced.checked!==context.advanced){
        advanced.checked=context.advanced;
        render();
      }
    });
  }
  const theme=$('#view-theme');
  if(theme) theme.addEventListener('change',()=>{ document.documentElement.dataset.theme=theme.value; });
  $('#advanced')?.addEventListener('change',()=>render());
  render();
  pollStatus();
}

if(document.readyState==='loading') document.addEventListener('DOMContentLoaded',boot);
else boot();
