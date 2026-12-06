// Exercise the real clear controls and confirmation behavior without a receiver.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const callbacks = {};
const buttons = Object.fromEntries(['depClearCot', 'depClearAllCot'].map(id => [
  '#'+id, {addEventListener(event, callback) { callbacks[id] = callback; }}
]));
const requests = [], prompts = [];
let accept = true;
const context = {
  document: {readyState:'loading', addEventListener(){}, documentElement:{dataset:{}},
    querySelector: selector => buttons[selector] || null, querySelectorAll: () => []},
  location:{search:''}, window:{}, parent:{}, console,
  setTimeout(){}, clearTimeout(){}, setInterval(){}, clearInterval(){}, AbortSignal,
  confirm: message => { prompts.push(message); return accept; },
  fetch: async (_url, options) => { requests.push(JSON.parse(options.body)); return {ok:true,json:async()=>({ok:true})}; }
};
vm.createContext(context);
vm.runInContext(fs.readFileSync('widget/mapster.js', 'utf8') + `
bindStoredMapSelection=()=>{}; render=()=>{};
bindDeploy();
`, context);
(async()=>{
  await callbacks.depClearCot();
  await callbacks.depClearAllCot();
  assert.deepEqual(requests, [{scope:'markers'}, {scope:'all'}]);
  assert.match(prompts[0], /Contact-type objects remain/);
  assert.match(prompts[1], /Markers and contacts will be removed/);
  accept=false;
  await callbacks.depClearAllCot();
  assert.equal(requests.length, 2);
})().catch(error=>{console.error(error);process.exitCode=1;});
