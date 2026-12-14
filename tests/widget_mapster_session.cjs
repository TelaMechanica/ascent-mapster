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

async function testOwnship() {
  const handlers = {};
  const fields = {'#ownshipEnabled': {checked: true}, '#ownshipCallsign': {value: 'Fixture'},
                  '#ownshipStale': {value: '45'}};
  const doc = {readyState:'loading', addEventListener() {},
    querySelector: name => fields[name] || {addEventListener: (_, fn) => {handlers[name]=fn;}}};
  const ctx = vm.createContext({document:doc, location:{search:'?view=receiver'}, URLSearchParams});
  const evaluate = code => vm.runInContext(code,ctx);
  evaluate(source);
  evaluate('render=()=>{};fetchJson=()=>read();post=(_,data)=>save(data)');
  const current = () => report('selected','boot',{'mapster.ownship':{available:true}});
  const bind = value => {
    ctx.next = value;
    evaluate('mapsState().receiverDocument=next;bindOwnship()');
  };
  const panel = () => evaluate('ownshipPanel()');
  bind(null);
  assert.equal(panel(),'');
  bind({embedded_receiver_actions:['ownship']});
  assert.equal(panel(),'');
  bind(current());
  assert.match(panel(), /READ OWNSHIP/);
  let finish;
  ctx.read = () => new Promise(resolve=>{finish=resolve;});
  const outstanding=handlers['#ownshipRead']();
  bind(current());
  const reply = {ok:true,installed:true,running:true,receiver_session:current().runtime_capabilities.receiver_session,
    configuration:{ring:'rx',revision:'original',callsign:'Fixture',enabled:false,stale_seconds:30}};
  finish(reply);
  await outstanding;
  assert.doesNotMatch(panel(), /SAVE OWNSHIP/);
  ctx.read = async()=>({...reply,receiver_session:{receiver_id:'selected',boot_id:'previous'}});
  await handlers['#ownshipRead']();
  assert.doesNotMatch(panel(), /SAVE OWNSHIP/);
  ctx.read = async()=>reply;
  await handlers['#ownshipRead']();
  assert.match(panel(), /SAVE OWNSHIP/);
  let writes=0;
  ctx.save = async data => {
    writes++;
    assert.equal(data.expected_boot_id,'boot');
    assert.equal(data.revision,'original');
    assert.equal(data.ring,'rx');
    assert.equal(data.stale_seconds,45);
  };
  await handlers['#ownshipSave']();
  assert.equal(writes,1);
  assert.match(panel(), /Save unconfirmed/);
  assert.doesNotMatch(panel(), /SAVE OWNSHIP/);
  await handlers['#ownshipRead']();
  ctx.read = async()=>({...reply,configuration:{...reply.configuration,enabled:true,stale_seconds:45}});
  await handlers['#ownshipSave']();
  assert.equal(writes,2);
  assert.doesNotMatch(panel(), /unconfirmed/);
  assert.match(panel(), /value="45"/);
  console.log('Ownship requires a current receiver session and verified settings readback');
}
testOwnship().catch(error=>{console.error(error);process.exitCode=1;});
