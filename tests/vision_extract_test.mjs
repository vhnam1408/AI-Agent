// Run with node tests/vision_extract_test.mjs. No network, user data or browser required.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import { webcrypto } from 'node:crypto';

const elements = new Map();
function field(id) {
  if (!elements.has(id)) elements.set(id, {
    addEventListener() {}, classList: {add(){}, remove(){}}, value: '',
  });
  return elements.get(id);
}
const document = {getElementById:field, querySelectorAll:()=>[], addEventListener(){}};
const js = readFileSync(new URL('../ui/static/app.js', import.meta.url), 'utf8');
const env = {document, crypto:webcrypto, window:{addEventListener(){}}, localStorage:{getItem:()=>null}};
vm.runInNewContext(js.replace("  document.addEventListener('DOMContentLoaded'",
  '  globalThis.testUI = {state, bindEvents, visionDetails, mock(fn){apiPost=fn;toast=()=>{};loadState=async()=>{};}};\n  document.addEventListener(\'DOMContentLoaded\''), env);
const {state,bindEvents,visionDetails,mock} = env.testUI;
bindEvents();

const items = [
  {kind:'class', title:'LT OOP', evidence:'Thứ 3 LT OOP', location:'E203'},
  {kind:'class', title:'TH OOP', weekday:4, evidence:'TH OOP 13:00 - 15:00', location:'PM_D202'},
];
const posts = [];
mock(async (path,req) => {
  if (path === '/api/upload') return {ok:true,items};
  posts.push(req);
  return {ok:posts.length!==2, error:'Simulated save failure'};
});
env.FileReader = class {
  readAsDataURL() { this.result='data:image/png;base64,YQ=='; this.onload(); }
};
await field('extract-file-input').onchange({
  target:{files:[{name:'timetable.png',type:'image/png'}]}
});
assert.equal(state.extractRows.length,2);
const [lt,th] = state.extractRows;
assert.equal(lt.weekday,'3');
assert.equal(lt.end_or_mins,'');
assert.equal(th.weekday,'4');
assert.equal(th.start_time,'13:00');
assert.equal(th.end_or_mins,'15:00');
field('review-week').value='2027-01-04';
field('apply-week').onclick();
assert.equal(lt.date,'2027-01-05');
assert.equal(th.date,'2027-01-06');
async function save() {
  field('chk-confirm-extract').checked=true;
  await field('btn-commit-extract').onclick();
}
lt.start_time='09:00';
lt.end_or_mins='08:00';
await save();
assert.equal(posts.length,0);
lt.end_or_mins='10:30';
lt.date='2027-01-04';
await save();
assert.equal(posts.length,0);
lt.date='2027-01-05';
await save();
assert.equal(posts.length,2);
assert.ok(posts.every(p=>p.op==='fixed_event_create'));
assert.equal(posts[0].fixed_event.end_utc_seconds-posts[0].fixed_event.start_utc_seconds,5400);
assert.equal(state.extractRows.length,1);
assert.equal(state.extractRows[0],th);
await save();
assert.equal(state.extractRows.length,0);
assert.equal(visionDetails({evidence:'Chủ nhật'}).weekday,'8');
console.log('PASS Vision upload, weekdays, dates, hours, partial save and retry');
