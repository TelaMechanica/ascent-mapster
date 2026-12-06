// Exercises the actual PC panel and listener action without network or hardware.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const source = fs.readFileSync('widget/mapster.js', 'utf8');
const handlers = {};
const content = {innerHTML:''};
const port = {value:'17001',reportValidity:()=>true};
const toggle = {};
const context = {
  document: {readyState:'loading', addEventListener(){},
    querySelector(selector){return ({'#content':content,'#cotPort':port,'#cotToggle':toggle})[selector]||null;},
    querySelectorAll(){return [];}, documentElement:{dataset:{}}},
  location:{search:''}, window:{}, parent:{}, setTimeout(){}, clearTimeout(){},
  setInterval(){return 1;}, clearInterval(){}, AbortSignal,
  fetch: async (url, options) => { handlers[url]=JSON.parse(options.body); return {ok:true,json:async()=>({ok:true})}; },
  console,
};
vm.createContext(context);
vm.runInContext(source + `
mapsState().view='packages';
mapsState().doc={receiver_bound:true,embedded_receiver_actions:['cot_forward']};
cotState().doc={running:false,config:{joined:[]},players:[]};
cotState().ifaces=[];
mapsPickerPanel=()=>'<div>MAP PREVIEW</div>';
mapsFormPanel=()=>''; mapsEstimatePanel=()=>''; mapsBuildPanel=()=>'';
mapsLibraryPanel=()=>''; queueMapBuildPoll=()=>{};
bindMapsView=()=>{}; bindMaps=()=>{};
renderMaps();
`, context);
assert.match(content.innerHTML,/CURSOR ON TARGET/);
assert.match(content.innerHTML,/PC UDP port/);
assert.match(content.innerHTML,/MAP PREVIEW[\s\S]*CURSOR ON TARGET/);
assert.doesNotMatch(content.innerHTML,/WIDGET LAYOUT/);
vm.runInContext(`
cotState().doc={running:true,config:{joined:['fixture'],port:17001},players:[{},{}],counters:{}};
`,context);
const panel = vm.runInContext('cotPanel()',context);
assert.match(panel,/2 player\(s\)/);
assert.match(panel,/17001/);
vm.runInContext(`
cotState().doc={running:false,config:{joined:[]},players:[]};
cotState().port='17001';
reloadCot=async()=>{}; render=()=>{};
bindCot();
`,context);
Promise.resolve(toggle.onchange()).then(()=>{
  assert.equal(handlers['/api/cot/start'].port,'17001');
}).catch(error=>{ console.error(error); process.exitCode=1; });
