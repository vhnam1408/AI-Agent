/* T11 real Chromium + HTTP + C++/SQLite regression. No user browser profile.
   Requires Node 22+, Edge/Chrome, Python and a built ai_agent.
   Usage: node tests/t11_calendar_browser_test.mjs [chrome.exe]
*/
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { mkdir, mkdtemp, writeFile } from 'node:fs/promises';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const chromePath = process.argv[2] || process.env.CHROME_PATH ||
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const dataRoot = resolve(root, 'ui/runtime_data');
await mkdir(dataRoot, { recursive: true });
const work = await mkdtemp(resolve(dataRoot, 't11-browser-'));
const url = 'http://127.0.0.1:18767';
const debug = 'http://127.0.0.1:18768';
const errorText = 'Giờ kết thúc phải lớn hơn giờ bắt đầu.';
const sleep = ms => new Promise(r => setTimeout(r, ms));
async function wait(fn, label, timeout = 15000) {
  const until = Date.now() + timeout;
  while (Date.now() < until) {
    try { const value = await fn(); if (value) return value; } catch {}
    await sleep(100);
  }
  throw new Error('Timeout: ' + label);
}
const server = spawn('python', ['ui/server.py', '--port', '18767',
  '--binary', 'build/release/ai_agent.exe', '--data-dir', resolve(work, 'db'),
  '--env-file', resolve(work, '.env'), '--pid-file', resolve(work, 'server.pid.json')],
  { cwd: root, env: { ...process.env, EDUSCHEDULE_UI_BACKEND: 'offline', EDUSCHEDULE_BACKEND: 'offline' },
    windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
let serverLog = '', chromeLog = '';
server.stdout.on('data', v => serverLog += v);
server.stderr.on('data', v => serverLog += v);
let browser, ws;
const errors = [], pending = new Map();
let id = 0;
async function request(path, body) {
  const res = await fetch(url + path, body ? { method:'POST', headers:{'Content-Type':'application/json'},
    body:JSON.stringify(body),signal:AbortSignal.timeout(5000) } : {signal:AbortSignal.timeout(5000)});
  return res.json();
}
async function op(name, args = {}) {
  const r = await request('/api/op', {op:name, ...args});
  assert.equal(r.ok, true, JSON.stringify(r));
  return r;
}
function dateStr(utc) { return new Date(utc * 1000 + 7*3600*1000).toISOString().slice(0,10); }
try {
  await wait(async () => (await request('/api/health')).service === 'EduSchedule-Agent Web UI','HTTP health');
  // Next Monday, in the calendar's displayed timezone; full future week.
  const vnNow = new Date(Date.now()+7*3600000);
  const monday = Date.UTC(vnNow.getUTCFullYear(), vnNow.getUTCMonth(), vnNow.getUTCDate())/1000
    + (8 - (vnNow.getUTCDay() || 7))*86400 - 7*3600;
  const at = (day,h,m=0) => monday + day*86400 + h*3600+m*60;
  const day0 = dateStr(monday), day1 = dateStr(monday+86400);
  await op('task_create', {task:{id:'A',title:'T11 Move',estimated_minutes:60,deadline_utc_seconds:at(4,23,59)}});
  const win = {start_minutes:480,end_minutes:1320,utc_offset_minutes:420,max_daily_study_minutes:90};
  const fixed = {id:'F',title:'T11 Fixed',start_utc_seconds:at(1,10,30),end_utc_seconds:at(1,11,30)};
  await op('fixed_event_create',{fixed_event:fixed});
  await op('schedule_commit',{user_confirmed:true,study_window:win,proposed_schedule:{
    fixed_events:[fixed],study_sessions:[{id:'S-A',task_id:'A',start_utc_seconds:at(0,9),
      end_utc_seconds:at(0,10),is_locked:false,status:'Planned'}]}});
  for (const [id,h,m] of [['EARLY',5,0],['EDGE',22,0],['LATE',23,59]]) {
    await op('task_create',{task:{id,title:'T11 '+id,estimated_minutes:30,deadline_utc_seconds:at(0,h,m)}});
  }
  const current = async () => (await request('/api/state')).schedule.study_sessions.find(x=>x.id==='S-A');
  browser = spawn(chromePath, ['--headless=new','--disable-gpu','--no-first-run',
    '--no-default-browser-check','--disable-background-networking','--disable-crash-reporter','--disable-breakpad','--remote-debugging-port=18768',
    '--user-data-dir='+resolve(work,'chrome'),'--window-size=1600,1400','about:blank'],
    {windowsHide:true,stdio:['ignore','pipe','pipe']});
  browser.on('error', e => chromeLog += String(e));
  browser.stderr.on('data', v => chromeLog += v);
  const page = await wait(async () => (await (await fetch(debug+'/json/list',{signal:AbortSignal.timeout(3000)})).json()).find(x=>x.type==='page'),'Chrome CDP');
  ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((res,rej)=>{
    const timer=setTimeout(()=>rej(new Error('CDP WebSocket open timeout')),5000);
    ws.onopen=()=>{clearTimeout(timer);res();}; ws.onerror=e=>{clearTimeout(timer);rej(e);};
  });
  ws.onmessage = e => {
    const m=JSON.parse(e.data);
    if (m.id) {const p=pending.get(m.id); if(p){pending.delete(m.id);m.error?p.reject(m.error):p.resolve(m.result);}}
    if(m.method==='Runtime.exceptionThrown') errors.push(m.params.exceptionDetails.text);
    if(m.method==='Runtime.consoleAPICalled' && m.params.type==='error') errors.push(JSON.stringify(m.params.args));
  };
  function cdp(method, params={}) {
    return new Promise((resolve,reject)=>{
      const n=++id;
      const timer=setTimeout(()=>{pending.delete(n);reject(new Error('CDP timeout: '+method));},10000);
      pending.set(n,{resolve:v=>{clearTimeout(timer);resolve(v);},reject:e=>{clearTimeout(timer);reject(e);}});
      ws.send(JSON.stringify({id:n,method,params}));
    });
  }
  await cdp('Runtime.enable');
  await cdp('Page.enable');
  async function ev(expr) {
    const v=await cdp('Runtime.evaluate',{expression:expr,returnByValue:true,awaitPromise:true});
    if(v.exceptionDetails) throw new Error(JSON.stringify(v.exceptionDetails));
    return v.result.value;
  }
  const click=sel=>ev(`(document.querySelector(${JSON.stringify(sel)}).click(), true)`);
  const value=(sel,v)=>ev(`(document.querySelector(${JSON.stringify(sel)}).value=${JSON.stringify(v)}, true)`);
  const has=sel=>ev(`!!document.querySelector(${JSON.stringify(sel)})`);
  const readValue=sel=>ev(`document.querySelector(${JSON.stringify(sel)})?.value`);
  const toast=()=>ev("document.getElementById('toast-container').textContent");
  const selector='[data-ev-id="S-A"]';
  async function openWeek() {
    await wait(()=>has('[data-tab="calendar"]'),'DOM');
    await wait(async()=>(await readValue('#inp-max-daily'))==='90','dataset loaded');
    await click('[data-tab="calendar"]');
    await click('#cal-next');
    await wait(()=>has(selector),'future session visible');
  }
  await cdp('Page.navigate',{url});
  await openWeek();
  const bounds=await ev(`Array.from(document.querySelectorAll('[data-day-col="${day0}"] .ev-deadline')).map(e=>{
    const r=e.getBoundingClientRect(), p=e.parentElement.getBoundingClientRect();
    return {id:e.dataset.evId,top:r.top-p.top,bottom:r.bottom-p.top,grid:p.height,text:e.textContent.trim()};
  })`);
  assert.equal(bounds.filter(x=>['DL-EARLY','DL-EDGE','DL-LATE'].includes(x.id)).length,3);
  for(const b of bounds) assert(b.top>=-1&&b.bottom<=b.grid+1,JSON.stringify(b));
  const edge=bounds.find(x=>x.id==='DL-EDGE'), late=bounds.find(x=>x.id==='DL-LATE');
  assert(edge.bottom<=late.top+1,JSON.stringify(bounds));
  await click('[data-ev-id="DL-LATE"]');
  assert((await ev("document.getElementById('modal-body').textContent")).includes('23:59'));
  await click('#modal-close');
  console.log('PASS real browser deadline bounds (05:00, 22:00, 23:59), distinct markers, original detail');
  if (process.env.T11_EVIDENCE_DIR) {
    await mkdir(process.env.T11_EVIDENCE_DIR, {recursive:true});
    const shot = await cdp('Page.captureScreenshot', {format:'png', captureBeyondViewport:true});
    await writeFile(resolve(process.env.T11_EVIDENCE_DIR,'browser-deadline.png'),Buffer.from(shot.data,'base64'));
  }
  // Real browser DragEvents delivered to production handlers; API, DB and DOM are not mocked.
  async function drag(date,h,m=0) {
    await ev(`(()=>{
      const e=document.querySelector(${JSON.stringify(selector)}), col=document.querySelector('[data-day-col="${date}"]');
      const dt=new DataTransfer(), r=e.getBoundingClientRect(), c=col.getBoundingClientRect();
      e.dispatchEvent(new DragEvent('dragstart',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:r.top+7}));
      col.dispatchEvent(new DragEvent('dragover',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:c.top+7+(${h}-6+${m}/60)*52}));
      col.dispatchEvent(new DragEvent('drop',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:c.top+7+(${h}-6+${m}/60)*52}));
      e.dispatchEvent(new DragEvent('dragend',{bubbles:true,dataTransfer:dt}));
      return true;
    })()`);
  }
  await drag(day1,9,30);
  await wait(async()=>(await current()).start_utc_seconds===at(1,9,30),'move API persistence');
  await wait(()=>has('[data-day-col="'+day1+'"] '+selector),'move rendered in new column');
  assert.equal((await current()).end_utc_seconds,at(1,10,30));
  await drag(day1,10,30);
  await wait(async()=> (await toast()).includes('trùng'),'reject fixed overlap');
  assert.equal((await current()).start_utc_seconds,at(1,9,30));
  console.log('PASS browser drag event sequence: new day/time, duration, overlap rejection');
  await click(selector); await click('#btn-ss-lock');
  await wait(async()=>(await current()).is_locked,'locked API');
  await wait(async()=> (await ev(`document.querySelector(${JSON.stringify(selector)})?.draggable`))===false,'locked DOM');
  await drag(day1,12);
  await sleep(200);
  assert.equal((await current()).start_utc_seconds,at(1,9,30));
  await click(selector); await click('#btn-ss-lock');
  await wait(async()=>!(await current()).is_locked,'unlocked API');
  await wait(async()=> (await ev(`document.querySelector(${JSON.stringify(selector)})?.draggable`))===true,'unlocked DOM');
  await drag(day1,12);
  await wait(async()=>(await current()).start_utc_seconds===at(1,12),'unlocked move');
  await wait(()=>has(selector),'unlocked rendered');
  for(const [status,cls] of [['Completed','ev-completed'],['Missed','ev-missed'],['Planned','ev-study']]){
    await click(selector); await click('[data-ss-set="'+status+'"]');
    await wait(async()=>(await current()).status===status,status+' API');
    await wait(()=>has(selector+'.'+cls),status+' DOM');
  }
  console.log('PASS browser lock/unlock, move again, Completed/Missed/Planned');
  // Reload checks saved schedule and correct limit.
  await cdp('Page.reload');
  await sleep(500);
  await openWeek();
  assert.equal((await current()).start_utc_seconds,at(1,12));
  assert(await has('[data-day-col="'+day1+'"] '+selector+'.ev-study'));
  console.log('PASS reload preserves session');
  await click('[data-tab="overview"]');
  for(const [ds,limit] of [['demo_scheduling','180'],['demo_recovery','240'],['primary','90']]){
    await click('[data-dataset="'+ds+'"]');
    await wait(async()=>await readValue('#inp-max-daily')===limit && await readValue('#wi-max-daily')===limit,'dataset '+ds);
  }
  assert.equal((await current()).start_utc_seconds,at(1,12));
  console.log('PASS browser dataset switching: 90 -> 180 -> 240 -> 90');
  await click('[data-tab="calendar"]');
  for (const [start,end] of [['20:00','08:00'],['08:00','08:00']]){
    await value('#inp-win-start',start);await value('#inp-win-end',end);
    await ev("document.getElementById('toast-container').replaceChildren()");
    await click('#btn-generate-proposal');
    await wait(async()=>(await toast()).includes(errorText),'schedule error');
  }
  await click('[data-tab="recovery"]');
  for (const [start,end] of [['20:00','08:00'],['08:00','08:00']]){
    await value('#wi-win-start',start);await value('#wi-win-end',end);
    await ev("document.getElementById('whatif-result').replaceChildren()");
    await click('#btn-run-whatif');
    assert((await ev("document.getElementById('whatif-result').textContent")).includes(errorText));
  }
  assert.equal((await current()).start_utc_seconds,at(1,12));
  assert.equal((await request('/api/state')).pending_proposal,null);
  console.log('PASS browser reversed/equal window in schedule and What-if, no saved change');
  // BUG-04: verify real recovery dataset, all three views, manual persistence,
  // explicit reseed and Adaptive Recovery preview + commit.
  const recoveryState = () => request('/api/state');
  const sessionOf = (st,id) => st.schedule.study_sessions.find(x=>x.id===id);
  const missedId='S_CODE_MISSED', futureId='S_UML_LOCKED';
  async function verifyRecoverySeed() {
    const st=await recoveryState();
    const missed=sessionOf(st,missedId), future=sessionOf(st,futureId);
    assert.equal(st.dataset,'demo_recovery');
    assert.equal(missed.status,'Missed');
    assert(missed.end_utc_seconds < st.now_utc_seconds);
    assert.equal(missed.end_utc_seconds-missed.start_utc_seconds,90*60);
    assert.equal(future.status,'Planned');
    assert(future.is_locked && future.start_utc_seconds > st.now_utc_seconds);
    assert(!st.schedule.study_sessions.some(x=>x.status==='Missed' && x.end_utc_seconds>=st.now_utc_seconds));
    return st;
  }
  await click('[data-tab="overview"]');
  await click('[data-dataset="demo_recovery"]');
  await wait(async()=> (await recoveryState()).dataset==='demo_recovery' && await has('[data-session-id="'+missedId+'"]'),'recovery dataset rendered');
  await verifyRecoverySeed();
  const overviewBadge=(id,cls)=>'[data-session-id="'+id+'"] .pill.'+cls;
  assert(await has(overviewBadge(missedId,'pill-offline')));
  assert(await has(overviewBadge(futureId,'pill-neutral')));
  const capture=async name=>{
    if(process.env.T11_EVIDENCE_DIR){
      const shot=await cdp('Page.captureScreenshot',{format:'png',captureBeyondViewport:true});
      await writeFile(resolve(process.env.T11_EVIDENCE_DIR,name),Buffer.from(shot.data,'base64'));
    }
  };
  await capture('browser-bug04-overview.png');
  async function showSession(id) {
    const st=await recoveryState();
    const ss=sessionOf(st,id);
    const distance=Math.round((Date.parse(dateStr(ss.start_utc_seconds))-Date.parse(dateStr(st.now_utc_seconds)))/86400000);
    await click('[data-tab="calendar"]');
    await click('[data-cal-view="day"]');
    await click('#cal-today');
    for(let i=0;i<Math.abs(distance);i++) await click(distance<0?'#cal-prev':'#cal-next');
    const sel='[data-ev-id="'+id+'"]';
    await wait(()=>has(sel),'session shown on correct date '+id);
    return sel;
  }
  async function checkViews(id,css,pill,text) {
    const sel=await showSession(id);
    assert(await has(sel+'.'+css),css);
    assert(await has(overviewBadge(id,pill)),pill);
    await click(sel);
    assert(await has('#modal-body .pill.'+pill));
    assert((await ev("document.querySelector('#modal-body .pill').textContent")).includes(text));
    await click('#modal-close');
  }
  await checkViews(missedId,'ev-missed','pill-offline','Đã bỏ lỡ');
  await capture('browser-bug04-past.png');
  await checkViews(futureId,'ev-locked','pill-neutral','Đang chờ');
  await capture('browser-bug04-future.png');
  console.log('PASS BUG-04 past Missed/future Planned and matching badge/class in Overview, Calendar and detail');
  async function setSessionStatus(id,status) {
    const sel=await showSession(id);
    await click(sel);
    await click('[data-ss-set="'+status+'"]');
    await wait(async()=> (await recoveryState()).schedule.study_sessions.find(s=>s.id===id).status===status,'manual '+status);
  }
  await setSessionStatus(missedId,'Completed');
  await wait(()=>has(overviewBadge(missedId,'pill-online')),'Completed overview refresh');
  await checkViews(missedId,'ev-completed','pill-online','Hoàn thành');
  await setSessionStatus(missedId,'Planned');
  await wait(()=>has(overviewBadge(missedId,'pill-primary')),'Planned overview refresh');
  await setSessionStatus(futureId,'Missed'); // explicit user override remains allowed
  await wait(()=>has(overviewBadge(futureId,'pill-offline')),'future manual Missed overview refresh');
  await cdp('Page.reload');
  await wait(()=>has(overviewBadge(missedId,'pill-primary')),'past manual Planned after F5');
  await wait(()=>has(overviewBadge(futureId,'pill-offline')),'future manual Missed after F5');
  await checkViews(missedId,'ev-study','pill-primary','Đang chờ');
  await checkViews(futureId,'ev-missed','pill-offline','Đã bỏ lỡ');
  console.log('PASS BUG-04 manual Completed/Planned/Missed persisted across F5; no automatic status overwrite');
  await click('[data-tab="overview"]');
  await click('#btn-reseed-demo');
  await wait(async()=>{const st=await recoveryState(); return sessionOf(st,missedId)?.status==='Missed' && sessionOf(st,futureId)?.status==='Planned' && await has(overviewBadge(missedId,'pill-offline'));},'explicit demo restore');
  const restored=await verifyRecoverySeed();
  await click('[data-tab="recovery"]');
  await value('#sel-missed-session',missedId);
  await click('#btn-recovery-preview');
  const proposal=await wait(async()=> (await recoveryState()).pending_proposal,'Adaptive Recovery preview');
  assert.equal(proposal.proposal.status,'Scheduled');
  assert.equal(proposal.validation.valid,true);
  assert.equal(proposal.missed_minutes,90);
  assert.equal(proposal.recovered_minutes,90);
  assert.deepEqual((await recoveryState()).schedule,restored.schedule,'Preview modified confirmed schedule');
  await wait(async()=>await ev("!document.getElementById('btn-commit-recovery').disabled"),'recovery commit enabled');
  await capture('browser-bug04-recovery-preview.png');
  await click('#btn-commit-recovery');
  await wait(async()=> (await recoveryState()).schedule.study_sessions.some(x=>x.recovered_from_session_id===missedId),'recovery committed');
  await cdp('Page.reload');
  await wait(()=>has(overviewBadge(missedId,'pill-offline')),'recovery reloaded');
  const saved=await recoveryState();
  const recovered=saved.schedule.study_sessions.filter(x=>x.recovered_from_session_id===missedId);
  assert.equal(recovered.reduce((m,x)=>m+x.end_utc_seconds-x.start_utc_seconds,0),90*60);
  for(const old of restored.schedule.study_sessions) assert.deepEqual(sessionOf(saved,old.id),old);
  assert.equal(saved.pending_proposal,null);
  console.log('PASS BUG-04 explicit restore and Adaptive Recovery preview/commit/F5, 90 minutes recovered, original sessions preserved');
  assert.deepEqual(errors,[]);
  console.log('PASS browser console: no runtime exception or console.error');
} catch(e) {
  console.error(e);
  console.error('Server:',serverLog.slice(-3500));
  console.error('Chromium:',chromeLog.slice(-1500));
  process.exitCode=1;
} finally {
  ws?.close();
  browser?.kill();
  server.kill();
}
