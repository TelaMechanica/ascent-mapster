const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const source = fs.readFileSync(path.join(__dirname, '../widget/mapster.js'), 'utf8');
const start = source.indexOf('function mapsState()');
const end = source.indexOf('async function reloadCot()', start);
const pending = [];
const context = vm.createContext({pending, location: {search: '?view=receiver'}});
vm.runInContext(source.slice(start, end), context);
const run = script => vm.runInContext(script, context);
run('const state = {}; const queueMapBuildPoll = () => {}; const fetchJson = () => new Promise(resolve => pending.push(resolve));');

const report = (receiver_id, boot_id, operations) => ({
  receiver_bound: true,
  runtime_capabilities: {
    schema: 'ascent.widget.runtime-capabilities.v1',
    receiver_session: {receiver_id, boot_id},
    operations,
  },
});
const offered = {'mapster.aircraft': {available: true}};

async function main() {
  const old = run('reloadMaps()');
  const current = run('reloadMaps()');
  pending[1](report('receiver-b', 'boot-b', {}));
  await current;
  pending[0](report('receiver-a', 'boot-a', offered));
  await old;
  assert.equal(run('mapsState().doc.runtime_capabilities.receiver_session.receiver_id'), 'receiver-b');
  assert.equal(run("receiverAction('aircraft')"), false);

  const unverified = run('reloadMaps()');
  pending[2](report('receiver-b', null, offered));
  await unverified;
  assert.equal(run("receiverAction('aircraft')"), false);

  const verified = run('reloadMaps()');
  pending[3](report('receiver-b', 'boot-c', offered));
  await verified;
  assert.equal(run("receiverAction('aircraft')"), true);
  const failed = run('reloadMaps()');
  assert.equal(run("receiverAction('aircraft')"), false);
  pending[4]({ok: false});
  await failed;
  assert.equal(run("receiverAction('aircraft')"), false);
  assert.equal(run('mapsState().doc.runtime_capabilities.receiver_session.boot_id'), 'boot-c');
  const unbound = run('reloadMaps()');
  pending[5]({...report('receiver-b', 'boot-c', offered), receiver_bound: false});
  await Promise.resolve();
  assert.equal(run('mapsState().view'), 'packages');
  pending[6]({receiver_bound: false});
  await unbound;
  assert.equal(run("receiverAction('aircraft')"), false);
  run("mapsState().view='receiver';const reads=[];const post=(url)=>new Promise(resolve=>reads.push({url,resolve}));");
  const status={'mapster.status':{available:true}};
  const open=run('reloadMaps()');
  pending[7](report('receiver-b','boot-c',status));
  await new Promise(resolve=>setImmediate(resolve));
  assert.equal(run('reads[0].url'),'/api/maps/vrx-status');
  const reboot=run('reloadMaps()');
  pending[8](report('receiver-b','boot-d',status));
  await new Promise(resolve=>setImmediate(resolve));
  run('reads[1].resolve({vrx:{connected:true,map_file_missing:true}})');
  await reboot;
  run('reads[0].resolve({vrx:{connected:true,widget_active:true}})');
  await open;
  assert.equal(run('mapsState().doc.vrx.map_file_missing'),true);
  const refresh=run('reloadMaps()');
  pending[9](report('receiver-b','boot-d',status));
  await refresh;
  assert.equal(run('reads.length'),2);
  console.log('Mapster discarded stale capabilities and required a bound boot and operation');
}

let finished = false;
process.once('beforeExit', () => {
  if (!finished && !process.exitCode) {
    console.error('Mapster fixture left a status request unresolved');
    process.exitCode = 1;
  }
});
main().then(() => { finished = true; }).catch(error => {
  console.error(error);
  process.exitCode = 1;
});

const ownshipNotice = vm.runInNewContext(
  source.slice(source.indexOf('function ownshipSettingsNotice()'),source.indexOf('function renderMaps()')) +
  'ownshipSettingsNotice()', {notice: text=>text});
assert.match(ownshipNotice,/Application Settings → Ownship/);
assert.match(ownshipNotice,/blank to use the VRX serial/);
assert.doesNotMatch(source,/ownshipSave|ownshipCallsign|api\/maps\/ownship/);
