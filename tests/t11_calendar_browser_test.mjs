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
    ...(process.env.EDUSCHEDULE_TEST_HEADLESS_RESTRICTED==='1'?['--no-sandbox','--disable-features=RendererAppContainer']:[]),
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
      const timer=setTimeout(()=>{pending.delete(n);reject(new Error('CDP timeout: '+method));},30000);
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
  async function drag(date,h,m=0,eventSelector=selector) {
    await ev(`(()=>{
      const e=document.querySelector(${JSON.stringify(eventSelector)}), col=document.querySelector('[data-day-col="${date}"]');
      const dt=new DataTransfer(), r=e.getBoundingClientRect(), c=col.getBoundingClientRect();
      e.dispatchEvent(new DragEvent('dragstart',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:r.top+7}));
      col.dispatchEvent(new DragEvent('dragover',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:c.top+7+(${h}-6+${m}/60)*52}));
      col.dispatchEvent(new DragEvent('drop',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:c.top+7+(${h}-6+${m}/60)*52}));
      e.dispatchEvent(new DragEvent('dragend',{bubbles:true,dataTransfer:dt}));
      return true;
    })()`);
  }
  async function screenshot(name) {
    if (!process.env.T11_EVIDENCE_DIR) return;
    const shot=await cdp('Page.captureScreenshot',{format:'png',captureBeyondViewport:true});
    await writeFile(resolve(process.env.T11_EVIDENCE_DIR,name),Buffer.from(shot.data,'base64'));
  }
  async function clearToast(){await ev("document.getElementById('toast-container').replaceChildren()");}
  async function assertToast(parts,label,shot) {
    await wait(async()=>{const t=await toast();return parts.every(x=>t.includes(x));},label);
    assert(!(await toast()).includes('Đã xảy ra sự cố'));
    assert.equal(await ev("document.querySelectorAll('#toast-container .toast.error').length"),1,'one red blocking toast');
    assert.equal(await ev("document.querySelectorAll('#toast-container .toast.warning').length"),0,'no advisory toast on rejection');
    if(shot)await screenshot(shot);
  }
  await drag(day1,9,30);
  await wait(async()=>(await current()).start_utc_seconds===at(1,9,30),'move API persistence');
  await wait(()=>has('[data-day-col="'+day1+'"] '+selector),'move rendered in new column');
  assert.equal((await current()).end_utc_seconds,at(1,10,30));
  await drag(day1,10,30);
  await assertToast(['trùng lịch cố định','T11 Fixed','10:30','11:30','chọn giờ khác'],'reject fixed overlap','feedback-fixed-overlap.png');
  assert.equal((await current()).start_utc_seconds,at(1,9,30));
  console.log('PASS browser drag event sequence: new day/time, duration, overlap rejection');
  await click(selector); await click('#btn-ss-lock');
  await wait(async()=>(await current()).is_locked,'locked API');
  await wait(async()=> (await ev(`document.querySelector(${JSON.stringify(selector)})?.draggable`))===false,'locked DOM');
  await clearToast();await drag(day1,12);
  await assertToast(['đã khóa','mở khóa'],'locked feedback','feedback-locked.png');
  await sleep(200);
  assert.equal((await current()).start_utc_seconds,at(1,9,30));
  await click(selector); await click('#btn-ss-lock');
  await wait(async()=>!(await current()).is_locked,'unlocked API');
  await wait(async()=> (await ev(`document.querySelector(${JSON.stringify(selector)})?.draggable`))===true,'unlocked DOM');
  await drag(day1,12);
  await wait(async()=>(await current()).start_utc_seconds===at(1,12),'unlocked move');
  await wait(()=>has(selector),'unlocked rendered');
  for(const [status,cls] of [['Completed','ev-completed'],['Planned','ev-study']]){
    await click(selector); await click('[data-ss-set="'+status+'"]');
    await wait(async()=>(await current()).status===status,status+' API');
    await wait(()=>has(selector+'.'+cls),status+' DOM');
  }
  await click(selector); assert(await ev("document.querySelector('[data-ss-set=Missed]').disabled")); await click('#modal-close');
  console.log('PASS browser lock/unlock, move again, Completed/Planned; future Missed disabled');
  // Reload checks saved schedule and correct limit.
  await cdp('Page.reload');
  await sleep(500);
  await openWeek();
  assert.equal((await current()).start_utc_seconds,at(1,12));
  assert(await has('[data-day-col="'+day1+'"] '+selector+'.ev-study'));
  console.log('PASS reload preserves session');
  // Real pointer resize via CDP (not a JavaScript mock). Restore 60 minutes for W02.
  async function resizeBy(deltaY) {
    const r=await ev(`(()=>{const e=document.querySelector('${selector} [data-resize]');e.scrollIntoView({block:'center'});const r=e.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
    await cdp('Input.dispatchMouseEvent',{type:'mousePressed',x:r.x,y:r.y,button:'left',buttons:1,clickCount:1});
    await cdp('Input.dispatchMouseEvent',{type:'mouseMoved',x:r.x,y:r.y+deltaY,button:'left',buttons:1});
    await cdp('Input.dispatchMouseEvent',{type:'mouseReleased',x:r.x,y:r.y+deltaY,button:'left',buttons:0,clickCount:1});
  }
  await resizeBy(13);
  await wait(async()=>(await current()).end_utc_seconds===at(1,13,15),'resize increase');
  await wait(async()=>await ev(`document.querySelector('${selector}').getBoundingClientRect().height>60`),'resize DOM');
  await resizeBy(-13);
  await wait(async()=>(await current()).end_utc_seconds===at(1,13),'resize decrease');
  console.log('PASS CDP real-pointer resize increase/decrease, duration persisted');
  const empty=await ev(`(()=>{const col=document.querySelector('[data-day-col="${day0}"]');col.scrollIntoView({block:'center'});const r=col.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+(16-6)*52}})()`);
  await cdp('Input.dispatchMouseEvent',{type:'mousePressed',x:empty.x,y:empty.y,button:'left',buttons:1,clickCount:1});
  await cdp('Input.dispatchMouseEvent',{type:'mouseMoved',x:empty.x,y:empty.y+39,button:'left',buttons:1});
  await cdp('Input.dispatchMouseEvent',{type:'mouseReleased',x:empty.x,y:empty.y+39,button:'left',buttons:0,clickCount:1});
  await wait(()=>has('#create-calendar-form'),'drag select modal');
  assert.equal(await readValue('#create-calendar-form [name=date]'),day0);
  assert.equal(await readValue('#create-calendar-form [name=start]'),'16:00');
  assert.equal(await readValue('#create-calendar-form [name=end]'),'16:45');
  await click('#modal-close');
  console.log('PASS browser drag-select blank calendar slot, 15-minute grid');
  // FixedEvent body move and edge resize, both persisted.
  await ev(`(()=>{const e=document.querySelector('[data-ev-id="F"]'),col=document.querySelector('[data-day-col="${day1}"]');const dt=new DataTransfer(),r=e.getBoundingClientRect(),c=col.getBoundingClientRect();e.dispatchEvent(new DragEvent('dragstart',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:r.top+7}));col.dispatchEvent(new DragEvent('drop',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:c.top+7+(14-6)*52}));e.dispatchEvent(new DragEvent('dragend',{bubbles:true,dataTransfer:dt}));return true})()`);
  const fixedNow=async()=> (await request('/api/state')).schedule.fixed_events.find(x=>x.id==='F');
  await wait(async()=>(await fixedNow()).start_utc_seconds===at(1,14),'fixed body move');
  await wait(async()=>await ev("document.querySelector('[data-ev-id=F]')?.title.includes('14:00')"),'fixed moved DOM');
  const fr=await ev("(()=>{const e=document.querySelector('[data-ev-id=F] [data-resize]');e.scrollIntoView({block:'center'});const r=e.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()");
  await cdp('Input.dispatchMouseEvent',{type:'mousePressed',x:fr.x,y:fr.y,button:'left',buttons:1,clickCount:1});
  await cdp('Input.dispatchMouseEvent',{type:'mouseMoved',x:fr.x,y:fr.y+13,button:'left',buttons:1});
  await cdp('Input.dispatchMouseEvent',{type:'mouseReleased',x:fr.x,y:fr.y+13,button:'left',buttons:0,clickCount:1});
  await wait(async()=>(await fixedNow()).end_utc_seconds===at(1,15,15),'fixed resize');
  console.log('PASS fixed event drag move and resize persisted');

  // UX feedback from real API payloads, target positions remain unchanged.
  await op('task_create',{task:{id:'B',title:'Ôn tập SQL',estimated_minutes:30,deadline_utc_seconds:at(4,20)}});
  await op('session_create',{study_session:{id:'S-B',task_id:'B',start_utc_seconds:at(1,16),end_utc_seconds:at(1,16,30)}});
  await op('task_create',{task:{id:'P',title:'Bài tập DSA',estimated_minutes:30,deadline_utc_seconds:at(4,20)}});
  await op('task_create',{task:{id:'D',title:'Toán rời rạc',estimated_minutes:30,deadline_utc_seconds:at(4,20),dependencies:['P']}});
  await op('session_create',{study_session:{id:'S-P',task_id:'P',start_utc_seconds:at(3,9),end_utc_seconds:at(3,9,30)}});
  await op('session_create',{study_session:{id:'S-D',task_id:'D',start_utc_seconds:at(3,9,30),end_utc_seconds:at(3,10)}});
  await cdp('Page.reload');await openWeek();
  await clearToast();await drag(day1,16);
  await assertToast(['Ôn tập SQL','16:00','16:30','chọn giờ khác'],'study overlap','feedback-study-overlap.png');
  assert.equal((await current()).start_utc_seconds,at(1,12));
  await clearToast();await resizeBy(13);
  await assertToast(['105/90','15 phút','giảm thời lượng'],'quota resize','feedback-quota.png');
  assert.equal((await current()).end_utc_seconds,at(1,13));
  await clearToast();await drag(day1,7);
  await assertToast(['07:00','08:00–22:00','chọn giờ'],'window feedback','feedback-window.png');
  assert.equal((await current()).start_utc_seconds,at(1,12));
  await clearToast();await drag(dateStr(at(3,0)),10,0,'[data-ev-id="S-P"]');
  await assertToast(['Bài tập DSA','Toán rời rạc','tiên quyết'],'dependency feedback','feedback-dependency.png');
  assert.equal((await request('/api/state')).schedule.study_sessions.find(s=>s.id==='S-P').start_utc_seconds,at(3,9));
  console.log('PASS browser named overlap, exact daily quota, time window, dependency, resize rollback');
  const dlSelector='[data-ev-id="DL-A"]';
  const taskA=async()=>(await request('/api/state')).tasks.find(t=>t.id==='A');
  const oldDeadline=(await taskA()).deadline_utc_seconds;
  assert(await ev(`document.querySelector('${dlSelector}').draggable && !document.querySelector('${dlSelector} [data-resize]')`));
  await clearToast();await drag(day1,12,45,dlSelector);
  await assertToast(['Hạn chót mới','12:45','13:00','T11 Move','điều chỉnh buổi học'],'deadline conflict','feedback-deadline-conflict.png');
  assert.equal((await taskA()).deadline_utc_seconds,oldDeadline);
  assert(await has('[data-day-col="'+dateStr(at(4,0))+'"] '+dlSelector));
  const day2=dateStr(at(2,0));
  await drag(day2,17,0,dlSelector);
  await wait(async()=>(await taskA()).deadline_utc_seconds===at(2,17),'deadline changed day and time');
  await wait(()=>has('[data-day-col="'+day2+'"] '+dlSelector),'deadline moved DOM');
  await drag(day2,18,0,dlSelector);
  await wait(async()=>(await taskA()).deadline_utc_seconds===at(2,18),'deadline changed same day');
  await clearToast();await drag(dateStr(at(3,0)),12);
  await assertToast(['T11 Move','sau hạn nộp','18:00'],'session after deadline','feedback-after-deadline.png');
  assert.equal((await current()).start_utc_seconds,at(1,12));
  await cdp('Page.reload');await openWeek();
  assert.equal((await taskA()).deadline_utc_seconds,at(2,18));
  assert(await has('[data-day-col="'+day2+'"] '+dlSelector));
  console.log('PASS deadline native drag events, no resize, valid same/cross-day, rejected conflict and F5');
  await click('[data-cal-view="month"]');
  await wait(()=>has('.month-ev-chip'+dlSelector),'month deadline');
  async function dragMonth(date){
    await ev(`(()=>{const e=document.querySelector('.month-ev-chip${dlSelector}'),col=document.querySelector('[data-day-cell="${date}"]'),dt=new DataTransfer(),r=e.getBoundingClientRect();
      e.dispatchEvent(new DragEvent('dragstart',{bubbles:true,cancelable:true,dataTransfer:dt,clientY:r.top+3}));
      col.dispatchEvent(new DragEvent('dragover',{bubbles:true,cancelable:true,dataTransfer:dt}));
      col.dispatchEvent(new DragEvent('drop',{bubbles:true,cancelable:true,dataTransfer:dt}));
      e.dispatchEvent(new DragEvent('dragend',{bubbles:true,dataTransfer:dt}));return true})()`);
  }
  await dragMonth(dateStr(at(3,0)));await wait(async()=>(await taskA()).deadline_utc_seconds===at(3,18),'month date move preserves time');
  await wait(()=>has('[data-day-cell="'+dateStr(at(3,0))+'"] '+dlSelector),'month marker moved');
  await dragMonth(day2);await wait(async()=>(await taskA()).deadline_utc_seconds===at(2,18),'month move back');
  await wait(()=>has('[data-day-cell="'+day2+'"] '+dlSelector),'month marker restored');
  await click('[data-cal-view="week"]');
  await wait(()=>has(selector),'week view restored');
  console.log('PASS month deadline drag changes only date');

  // Existing unrelated over-quota day must not block an otherwise valid move.
  await op('settings_update',{study_window:{...win,max_daily_study_minutes:120}});
  await op('task_create',{task:{id:'OLD',title:'Lịch cũ vượt quota',estimated_minutes:60,deadline_utc_seconds:at(4,20)}});
  await op('session_create',{study_session:{id:'S-OLD',task_id:'OLD',start_utc_seconds:at(3,11),end_utc_seconds:at(3,12)}});
  await op('settings_update',{study_window:win});
  await cdp('Page.reload');await openWeek();
  await drag(day1,11);
  await wait(async()=>(await current()).start_utc_seconds===at(1,11),'BUG-02 unaffected date move');
  await wait(async()=>await ev(`document.querySelector('${selector}').title.includes('11:00')`),'BUG-02 render');
  await drag(day1,12);
  await wait(async()=>(await current()).start_utc_seconds===at(1,12),'original start restored');
  console.log('PASS BUG-02 browser move at exact quota despite unrelated invalid day');
  // Task-specific proposal: preview/cancel, confirm, no duplicate. All other
  // tasks and saved sessions stay unchanged even with older quota violations.
  await op('task_create',{task:{id:'PLAN',title:'Đề xuất riêng OOP',estimated_minutes:45,deadline_utc_seconds:at(4,20)}});
  await op('task_create',{task:{id:'UX-PRE',title:'Tiên quyết UX',estimated_minutes:30,deadline_utc_seconds:at(4,20)}});
  await op('task_create',{task:{id:'UX-DEP',title:'Phụ thuộc UX',estimated_minutes:30,deadline_utc_seconds:at(4,20),dependencies:['UX-PRE']}});
  await cdp('Page.reload');await wait(()=>has('[data-tab="tasks"]'),'task tab');
  await wait(async()=>await readValue('#inp-max-daily')==='90','primary loaded');
  await click('[data-tab="tasks"]');
  await wait(()=>has('[data-task-plan="PLAN"]'),'plan button');
  const beforePlan=(await request('/api/state')).schedule;
  await click('[data-task-plan="UX-DEP"]');
  await wait(()=>has('#modal-root:not(.hidden) #task-plan-confirm'),'blocked scoped preview');
  assert(await ev("document.querySelector('#task-plan-confirm').disabled"));
  assert(await ev("document.querySelector('#modal-body .constraint-feedback.error').textContent.includes('Tiên quyết UX')"));
  assert.equal(await ev("document.querySelectorAll('#modal-body .constraint-feedback').length"),1);
  await screenshot('scoped-dependency-blocked.png');
  await click('#task-plan-cancel');
  await click('[data-task-plan="PLAN"]');
  await wait(()=>has('#modal-root:not(.hidden) #task-plan-confirm'),'task preview modal');
  assert(!(await ev("document.querySelector('#task-plan-confirm').disabled")));
  assert.equal(await ev("document.querySelectorAll('#modal-body .constraint-feedback').length"),0,'no other day quota warning in successful scope');
  assert.equal(await ev("document.querySelectorAll('#toast-container .toast.error,#toast-container .toast.warning').length"),0);
  assert.deepEqual((await request('/api/state')).schedule,beforePlan);
  await screenshot('task-proposal-preview.png');
  await click('#task-plan-cancel');await wait(async()=>!(await request('/api/state')).pending_proposal,'task proposal cancel');
  assert.deepEqual((await request('/api/state')).schedule,beforePlan);
  await click('[data-task-plan="PLAN"]');await wait(()=>has('#modal-root:not(.hidden) #task-plan-confirm'),'new task preview');
  await wait(async()=>!(await ev("document.querySelector('#task-plan-confirm').disabled")),'confirm enabled');
  await click('#task-plan-confirm');
  await wait(async()=>(await request('/api/state')).schedule.study_sessions.some(s=>s.task_id==='PLAN'),'task confirm');
  await wait(async()=>await ev("document.getElementById('modal-root').classList.contains('hidden')"),'confirmed modal closed');
  const afterPlan=(await request('/api/state')).schedule;
  assert.equal(afterPlan.study_sessions.filter(s=>s.task_id==='PLAN').reduce((m,s)=>m+(s.end_utc_seconds-s.start_utc_seconds)/60,0),45);
  assert.deepEqual(afterPlan.study_sessions.filter(s=>s.task_id!=='PLAN'),beforePlan.study_sessions);
  await click('[data-task-plan="PLAN"]');await wait(()=>has('#modal-root:not(.hidden) #task-plan-confirm'),'repeat task preview');
  assert(await ev("document.querySelector('#task-plan-confirm').disabled"));
  await click('#task-plan-cancel');
  assert.deepEqual((await request('/api/state')).schedule,afterPlan);
  console.log('PASS Task tab scoped preview/cancel/confirm/no duplicate, original schedule intact');
  await openWeek();
  const beforeGlobal=(await request('/api/state')).schedule;
  await clearToast();await click('#btn-generate-proposal');
  await wait(async()=>{const q=(await request('/api/state')).pending_proposal;return q?.proposal?.status==='PartiallyScheduled'&&q.validation.valid;},'global partial preview');
  const globalProposal=(await request('/api/state')).pending_proposal;
  assert.deepEqual(globalProposal.retained_conflicts.filter(x=>x.includes('120/90')).length,1,JSON.stringify(globalProposal.retained_conflicts));
  await wait(async()=>await ev("!document.querySelector('#btn-confirm-proposal').disabled && !document.getElementById('proposal-banner').classList.contains('hidden') && document.querySelector('#proposal-summary-text').textContent.includes('Không phát sinh xung đột mới') && document.querySelector('#proposal-reasons').textContent.includes('120/90')"),'partial banner with quota warning');
  const quotaWarnings=await ev("[...document.querySelectorAll('#proposal-reasons .constraint-feedback.warning')].filter(e=>e.textContent.includes('120/90')).map(e=>({text:e.textContent,color:getComputedStyle(e).backgroundColor}))");
  assert.equal(quotaWarnings.length,1,'global over-quota warning appears exactly once');
  assert.equal(quotaWarnings[0].color,'rgb(255, 245, 214)','yellow advisory');
  assert.equal(await ev("document.querySelectorAll('#proposal-reasons .constraint-feedback.error,#toast-container .toast.error,#toast-container .toast.warning').length"),0,'no redundant or red global warning');
  assert.deepEqual((await request('/api/state')).schedule,beforeGlobal);
  await screenshot('global-partial-preview.png');
  await click('#btn-reject-proposal');await wait(async()=>!(await request('/api/state')).pending_proposal,'reject partial');
  assert.deepEqual((await request('/api/state')).schedule,beforeGlobal);
  console.log('PASS global PartiallyScheduled banner, retained conflict warning, preview read-only/cancel');

  // Create deadline-only and manual study via production modal.
  await click('#btn-add-fixed-event');await click('[data-create-kind="deadline"]');
  await value('#create-calendar-form [name="title"]','UI deadline only');
  await value('#create-calendar-form [name="date"]',day0);await value('#create-calendar-form [name="start"]','20:00');
  await click('#create-calendar-form [type="submit"]');
  const milestone=await wait(async()=> (await request('/api/state')).tasks.find(t=>t.title==='UI deadline only'),'deadline created');
  assert.equal(milestone.deadline_only,true);assert.equal(milestone.estimated_minutes,0);
  await wait(()=>has('[data-ev-id="DL-'+milestone.id+'"]'),'deadline rendered');
  await click('[data-ev-id="DL-'+milestone.id+'"]');await wait(()=>has('#deadline-complete'),'deadline detail');await click('#modal-close');
  await click('#btn-add-fixed-event');await click('[data-create-kind="study"]');
  await value('#create-calendar-form [name="title"]','UI manual study');
  await value('#create-calendar-form [name="date"]',day0);
  await value('#create-calendar-form [name="start"]','14:00');await value('#create-calendar-form [name="end"]','14:30');
  await clearToast();
  await click('#create-calendar-form [type="submit"]');
  const createdTask=await wait(async()=>(await request('/api/state')).tasks.find(t=>t.title==='UI manual study'),'new linked task');
  const manual=await wait(async()=>(await request('/api/state')).schedule.study_sessions.find(x=>x.task_id===createdTask.id),'manual session');
  assert.equal(manual.end_utc_seconds-manual.start_utc_seconds,1800);
  await wait(()=>has('#toast-container .toast.success'),'manual creation success toast');
  assert.equal(await ev("document.querySelectorAll('#toast-container .toast').length"),1);
  assert(!(await toast()).includes('vượt giới hạn'));
  await screenshot('manual-create-unrelated-day.png');
  // Fixed repeat modal, edit occurrence, confirm deletion of whole chain.
  await click('#btn-add-fixed-event');
  await value('#create-calendar-form [name="title"]','UI series');
  await value('#create-calendar-form [name="date"]',day0);
  await value('#create-calendar-form [name="start"]','15:00');await value('#create-calendar-form [name="end"]','16:00');
  await ev("(()=>{const e=document.querySelector('#create-calendar-form [name=repeat]');e.value='daily';e.dispatchEvent(new Event('change'));return true})()");
  await value('#create-calendar-form [name="until"]',day1);
  await click('#create-calendar-form [type="submit"]');
  const f=await wait(async()=>(await request('/api/state')).schedule.fixed_events.find(x=>x.title==='UI series'&&x.start_utc_seconds===at(0,15)),'series created');
  await wait(()=>has('[data-ev-id="'+f.id+'"]'),'fixed visible');
  await click('[data-ev-id="'+f.id+'"]');
  await value('#fixed-edit-form [name="title"]','UI exception');
  await click('#fixed-edit-form [type="submit"]');
  await wait(async()=>(await request('/api/state')).schedule.fixed_events.some(x=>x.id===f.id&&x.title==='UI exception'),'single edit saved');
  await click('[data-ev-id="'+f.id+'"]');await value('#fixed-edit-form [name="scope"]','series');
  await click('#btn-del-fe');await click('#fixed-delete-yes');
  await wait(async()=>!(await request('/api/state')).schedule.fixed_events.some(x=>x.series_id===f.series_id),'series removed');
  console.log('PASS browser create milestone/manual linked task, fixed repeat/single edit/series delete');
  // Today-only checklist: seed today's session using an earlier test clock.
  const today=Date.UTC(vnNow.getUTCFullYear(),vnNow.getUTCMonth(),vnNow.getUTCDate())/1000-7*3600;
  await op('task_create',{task:{id:'TODAY',title:'UI today study',estimated_minutes:30,deadline_utc_seconds:today+23*3600+59*60}});
  await op('session_create',{now_utc_seconds:today+7*3600,study_session:{id:'S-TODAY',task_id:'TODAY',start_utc_seconds:today+8*3600,end_utc_seconds:today+8.5*3600}});
  await cdp('Page.reload');await wait(()=>has('#checklist-today [data-check-session="S-TODAY"]'),'today session row');
  assert(await has('#checklist-today [data-check-task="TODAY"]'));
  assert(!(await has('#checklist-upcoming [data-check-session]')));
  assert(!(await has('#checklist-upcoming [data-open-event="DL-TODAY"]')));
  await click('#checklist-today [data-check-session="S-TODAY"]');
  await wait(async()=>(await request('/api/state')).tasks.find(x=>x.id==='TODAY').remaining_minutes===0,'checkbox progress');
  assert.equal((await request('/api/state')).tasks.find(x=>x.id==='TODAY').status,'Todo');
  await wait(async()=>await ev("document.querySelector('#checklist-today [data-check-session=S-TODAY]').checked"),'completed rendered');
  await click('#checklist-today [data-check-session="S-TODAY"]');
  await wait(async()=>(await request('/api/state')).tasks.find(x=>x.id==='TODAY').remaining_minutes===30,'checkbox undo');
  await click('#checklist-today [data-check-task="TODAY"]');
  await wait(async()=>(await request('/api/state')).tasks.find(x=>x.id==='TODAY').status==='Done','deadline task completed separately');
  await wait(async()=>await ev("document.querySelector('#checklist-today [data-check-task=TODAY]').checked"),'task done rendered');
  await wait(async()=>(await request('/api/state')).schedule.study_sessions.find(x=>x.id==='S-TODAY').status==='Completed','linked session auto-completed');
  await sleep(500);
  console.log('PASS browser today checkbox/undo, synced Task/Session completion, upcoming deadlines only');

  // Issue 2: Verify Task <-> StudySession completion sync across Deadline popup,
  // Overview checklist, and Tasks tab, including manual history preservation and elapsed session restoration.
  await op('settings_update',{study_window:{...win,max_daily_study_minutes:240}});
  await op('task_create',{task:{id:'SYNC',title:'UI Task Sync',estimated_minutes:90,remaining_minutes:90,deadline_utc_seconds:today+23*3600+59*60}});
  await op('session_create',{now_utc_seconds:today+7*3600,study_session:{id:'S-SYNC-MAN',task_id:'SYNC',start_utc_seconds:today+19*3600,end_utc_seconds:today+19*3600+30*60}});
  await op('session_create',{now_utc_seconds:today+7*3600,study_session:{id:'S-SYNC-FUT',task_id:'SYNC',start_utc_seconds:today+19*3600+30*60,end_utc_seconds:today+20*3600}});
  await op('session_create',{now_utc_seconds:today-86400,study_session:{id:'S-SYNC-PAST',task_id:'SYNC',start_utc_seconds:today-10*3600,end_utc_seconds:today-9*3600-30*60}});
  await op('session_update_status',{session_id:'S-SYNC-MAN',status:'Completed'});
  await request('/api/state'); // ensure S-SYNC-PAST expires to Missed
  const syncTask=async()=>(await request('/api/state')).tasks.find(x=>x.id==='SYNC');
  const syncSes=async id=>(await request('/api/state')).schedule.study_sessions.find(x=>x.id===id);
  assert.equal((await syncTask()).remaining_minutes,60);
  assert.equal((await syncSes('S-SYNC-MAN')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Planned');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Missed');

  // 1. Mark SYNC Done from Deadline popup on Calendar.
  await cdp('Page.reload');
  await wait(()=>has('[data-tab="calendar"]'),'dom ready for sync');
  await click('[data-tab="calendar"]');
  await click('[data-cal-view="day"]');
  await click('#cal-today');
  await wait(()=>has('[data-ev-id="DL-SYNC"]'),'sync deadline visible');
  await click('[data-ev-id="DL-SYNC"]');
  await wait(()=>has('#deadline-complete'),'deadline checkbox ready');
  await click('#deadline-complete');
  await wait(async()=>(await syncTask()).status==='Done' && (await syncTask()).remaining_minutes===0,'sync Done via deadline');
  await click('#modal-close');
  assert.equal((await syncSes('S-SYNC-MAN')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Completed');
  // Verify green ev-completed class on Calendar today.
  await wait(()=>has('[data-ev-id="S-SYNC-FUT"].ev-completed') && has('[data-ev-id="S-SYNC-MAN"].ev-completed'),'both green completed');
  await screenshot('task-sync-completed.png');

  // F5 persistence check while Done.
  await cdp('Page.reload');
  await wait(()=>has('[data-tab="overview"]'),'reloaded while Done');
  assert.equal((await syncTask()).status,'Done');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Completed');

  // 2. Uncheck SYNC from Overview checklist.
  await click('[data-tab="overview"]');
  await wait(()=>has('#checklist-today [data-check-task="SYNC"]'),'overview sync task row');
  await click('#checklist-today [data-check-task="SYNC"]');
  await wait(async()=>(await syncTask()).status==='Todo' && (await syncTask()).remaining_minutes===60,'sync reopened via overview');
  assert.equal((await syncSes('S-SYNC-MAN')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Planned');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Missed');
  await click('[data-tab="calendar"]');
  await click('[data-cal-view="day"]');
  await click('#cal-today');
  await wait(()=>has('[data-ev-id="S-SYNC-MAN"].ev-completed') && has('[data-ev-id="S-SYNC-FUT"].ev-study'),'manual green and future restored');
  await screenshot('task-sync-reopened.png');

  // 3. Toggle Done -> Reopen from Tasks tab.
  await click('[data-tab="tasks"]');
  await wait(()=>has('[data-task-done="SYNC"]'),'tasks tab done button');
  await click('[data-task-done="SYNC"]');
  await wait(async()=>(await syncTask()).status==='Done' && (await syncTask()).remaining_minutes===0,'sync Done via tasks tab');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Completed');
  await wait(async()=>(await ev("document.querySelector('[data-task-done=SYNC]')?.textContent"))==='Mở lại','button updated to reopen');
  await click('[data-task-done="SYNC"]');
  await wait(async()=>(await syncTask()).status==='Todo' && (await syncTask()).remaining_minutes===60,'sync reopened via tasks tab');
  assert.equal((await syncSes('S-SYNC-MAN')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Planned');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Missed');
  await cdp('Page.reload');
  await wait(async()=>await has('[data-tab="overview"]'),'reloaded after tasks tab sync');
  assert.equal((await syncTask()).remaining_minutes,60);
  assert.equal((await syncSes('S-SYNC-MAN')).status,'Completed');
  assert.equal((await syncSes('S-SYNC-FUT')).status,'Planned');
  assert.equal((await syncSes('S-SYNC-PAST')).status,'Missed');
  await op('settings_update',{study_window:win});
  await click('[data-tab="overview"]');
  console.log('PASS browser Task <-> StudySession sync across Deadline, Overview, Tasks tab + F5');
  if(process.env.T11_EVIDENCE_DIR){
    await mkdir(process.env.T11_EVIDENCE_DIR,{recursive:true});
    const shot=await cdp('Page.captureScreenshot',{format:'png'});
    await writeFile(resolve(process.env.T11_EVIDENCE_DIR,'overview-new.png'),Buffer.from(shot.data,'base64'));
    await click('[data-tab="calendar"]');await click('#cal-next');
    const cal=await cdp('Page.captureScreenshot',{format:'png'});
    await writeFile(resolve(process.env.T11_EVIDENCE_DIR,'calendar-new.png'),Buffer.from(cal.data,'base64'));
    await click('#btn-add-fixed-event');await click('[data-create-kind="study"]');
    const dialog=await cdp('Page.captureScreenshot',{format:'png'});
    await writeFile(resolve(process.env.T11_EVIDENCE_DIR,'create-modal-new.png'),Buffer.from(dialog.data,'base64'));
    await click('#modal-close');
  }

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
  const overviewBadge=(id,cls)=>'#overview-checklist [data-session-id="'+id+'"] .pill.'+cls;
  assert(await has(overviewBadge(missedId,'pill-offline')));
  assert(!(await has(overviewBadge(futureId,'pill-neutral'))) || dateStr(sessionOf(await recoveryState(),futureId).start_utc_seconds)===dateStr((await recoveryState()).now_utc_seconds));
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
    if(id===missedId && css==='ev-missed') assert(await has(overviewBadge(id,pill)),pill);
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
  await checkViews(missedId,'ev-completed','pill-online','Hoàn thành');
  // Undo elapsed completion becomes Missed (not a future Planned session).
  const pastSel=await showSession(missedId); await click(pastSel);await click('[data-ss-set="Planned"]');
  await wait(async()=>sessionOf(await recoveryState(),missedId).status==='Missed','elapsed undo');
  const futureSel=await showSession(futureId);await click(futureSel);
  assert(await ev("document.querySelector('[data-ss-set=Missed]').disabled"));await click('#modal-close');
  await cdp('Page.reload');
  await wait(()=>has(overviewBadge(missedId,'pill-offline')),'past Missed after F5');
  await checkViews(missedId,'ev-missed','pill-offline','Đã bỏ lỡ');
  await checkViews(futureId,'ev-locked','pill-neutral','Đang chờ');
  console.log('PASS BUG-04 updated: elapsed undo restores Missed, future Missed disabled, F5 preserved');
  await click('[data-tab="overview"]');
  await click('#btn-reseed-demo');
  await wait(async()=>{const st=await recoveryState(); return sessionOf(st,missedId)?.status==='Missed' && sessionOf(st,futureId)?.status==='Planned' && await has(overviewBadge(missedId,'pill-offline'));},'explicit demo restore');
  const restored=await verifyRecoverySeed();
  await click('[data-recover-session="'+missedId+'"]');
  await wait(()=>has('#overview-recovery-confirm'),'inline recovery proposal modal');
  assert(await ev("!document.querySelector('#overview-recovery-confirm').disabled"));
  if(process.env.T11_EVIDENCE_DIR){const shot=await cdp('Page.captureScreenshot',{format:'png'});await writeFile(resolve(process.env.T11_EVIDENCE_DIR,'recovery-modal-new.png'),Buffer.from(shot.data,'base64'));}
  await click('#overview-recovery-reject');
  await wait(async()=>!(await recoveryState()).pending_proposal,'inline preview rejected');
  assert.deepEqual((await recoveryState()).schedule,restored.schedule);
  console.log('PASS overview recovery preview, cancel leaves schedule untouched');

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
  // Laptop and narrow screen: UI remains within viewport, calendar owns horizontal overflow.
  await click('[data-tab="overview"]');
  for (const [w,h] of [[1280,800],[768,900]]) {
    await cdp('Emulation.setDeviceMetricsOverride',{width:w,height:h,deviceScaleFactor:1,mobile:false});
    await sleep(350);
    assert(await ev("document.documentElement.scrollWidth<=innerWidth+2"),'overview overflow '+w);
    if(process.env.T11_EVIDENCE_DIR){const shot=await cdp('Page.captureScreenshot',{format:'png'});await writeFile(resolve(process.env.T11_EVIDENCE_DIR,'overview-'+w+'.png'),Buffer.from(shot.data,'base64'));}
    await click('[data-tab="calendar"]');await sleep(250);
    assert(await ev("document.documentElement.scrollWidth<=innerWidth+2"),'calendar page overflow '+w);
    await click('[data-tab="overview"]');
  }
  await cdp('Emulation.clearDeviceMetricsOverride');
  console.log('PASS responsive overview/calendar at 1280px and 768px');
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
