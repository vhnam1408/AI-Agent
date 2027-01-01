"""Calendar manual interaction, persisted progress, recurrence and expiry with real C++/SQLite."""
import sys, tempfile
from datetime import datetime,timedelta,timezone
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from ui.server import AppRuntime

def run(binary,data):
    vn=timezone(timedelta(hours=7))
    base=datetime.now(vn).replace(hour=0,minute=0,second=0,microsecond=0)+timedelta(days=1)
    def at(day,h,m=0): return int((base+timedelta(days=day,hours=h,minutes=m)).timestamp())
    clock=at(0,8)
    def reopen():
        a=AppRuntime(binary,None,data,data/'.env');a.backend_mode='offline';return a
    app=reopen()
    def op(name,**kw):
        r=app.call_cpp_api(dict(op=name,now_utc_seconds=clock,**kw));assert r.get('ok'),r;return r
    def reject(name,code=None,**kw):
        r=app.call_cpp_api(dict(op=name,now_utc_seconds=clock,**kw));assert not r.get('ok'),r
        if code: assert r.get('error_code')==code,r
        return r
    def state(): return op('get_state')
    def task(tid): return next(t for t in state()['tasks'] if t['id']==tid)
    def session(sid): return next(s for s in state()['schedule']['study_sessions'] if s['id']==sid)
    def task_data(id,mins=120,deadline=None,deps=()):
        return dict(id=id,title=id,estimated_minutes=mins,remaining_minutes=mins,deadline_utc_seconds=deadline,dependencies=list(deps))
    def create(id,tid,start,end,**kw):
        return op('session_create',study_session=dict(id=id,task_id=tid,start_utc_seconds=start,end_utc_seconds=end),**kw)
    def fixed(id,start,end,**kw): return dict(id=id,title=id,start_utc_seconds=start,end_utc_seconds=end,**kw)
    op('settings_update',study_window=dict(start_minutes=480,end_minutes=1320,utc_offset_minutes=420,max_daily_study_minutes=120))
    op('task_create',task=task_data('A',90,at(5,18)))
    op('task_create',task=task_data('B',60,at(5,18),['A']))
    create('S1','A',at(1,9),at(1,10))
    reject('session_create','INVALID_TASK',study_session=dict(id='bad',task_id='missing',start_utc_seconds=at(1,11),end_utc_seconds=at(1,12)))
    reject('session_create','VALIDATION_FAILED',study_session=dict(id='bad',task_id='new',start_utc_seconds=at(1,9),end_utc_seconds=at(1,10)),new_task=task_data('new',60))
    assert not any(t['id']=='new' for t in state()['tasks'])
    create('SNEW','new',at(2,8),at(2,9),new_task=task_data('new',60))
    assert task('new')['remaining_minutes']==60
    reject('session_create','VALIDATION_FAILED',study_session=dict(id='dep',task_id='B',start_utc_seconds=at(1,8),end_utc_seconds=at(1,9)))
    op('session_move',session_id='S1',start_utc_seconds=at(1,10),end_utc_seconds=at(1,11))
    op('session_move',session_id='S1',start_utc_seconds=at(2,9),end_utc_seconds=at(2,10))
    reject('session_resize','VALIDATION_FAILED',session_id='S1',start_utc_seconds=at(2,9),end_utc_seconds=at(2,10,15))
    op('session_resize',session_id='S1',start_utc_seconds=at(2,9),end_utc_seconds=at(2,9,30))
    op('session_resize',session_id='S1',start_utc_seconds=at(2,9),end_utc_seconds=at(2,10))
    reject('session_move','DURATION_CHANGED',session_id='S1',start_utc_seconds=at(1,9),end_utc_seconds=at(1,10,30))
    reject('session_move','VALIDATION_FAILED',session_id='S1',start_utc_seconds=at(6,9),end_utc_seconds=at(6,10))
    reject('fixed_event_create','FIXED_CONFLICT',fixed_event=fixed('F',at(2,9),at(2,10)))
    op('fixed_event_create',fixed_event=fixed('F',at(1,9),at(1,10)))
    reject('fixed_event_update','FIXED_CONFLICT',event_id='F',fixed_event=fixed('F',at(2,9),at(2,10)))
    op('fixed_event_update',event_id='F',fixed_event=dict(fixed('F',at(1,10),at(1,11)),title='Edited'))
    op('fixed_event_delete',event_id='F')
    print('PASS manual linked/new Task, atomic refusal, move/resize, daily cap, dependency, deadline, fixed conflict/edit/delete')
    # Saturation and out-of-order undo: 60+60 planned on 90 minute task.
    create('S2','A',at(3,9),at(3,10))
    for sid in ['S1','S2','S2']: op('session_update_status',session_id=sid,status='Completed')
    assert task('A')['remaining_minutes']==0 and task('A')['status']=='Todo'
    op('session_update_status',session_id='S1',status='Planned')
    assert task('A')['remaining_minutes']==30
    op('session_update_status',session_id='S2',status='Planned')
    assert task('A')['remaining_minutes']==90
    for _ in range(3):
        op('session_update_status',session_id='S1',status='Completed')
        assert task('A')['remaining_minutes']==30
        op('session_update_status',session_id='S1',status='Planned')
        assert task('A')['remaining_minutes']==90
    reject('task_update','DEPENDENCY_INCOMPLETE',task=dict(task('B'),status='Done'))
    op('task_update',task=dict(task('A'),status='Done'))
    op('task_update',task=dict(task('B'),status='Done'))
    reject('task_update','DEPENDENCY_INCOMPLETE',task=dict(task('A'),status='Todo'))
    op('task_update',task=dict(task('B'),status='Todo'))
    op('task_update',task=dict(task('A'),status='Todo'))
    assert task('A')['remaining_minutes']==90
    print('PASS complete/undo saturation, duplicate idempotency, TaskStatus separate, dependency completion/reopen')
    # Recurrences: metadata survives schedule_commit (Scheduler sees real occurrences).
    op('fixed_event_create',fixed_event=fixed('R',at(1,14),at(1,15),repeat_rule='daily',repeat_until_utc_seconds=at(3,23,59)))
    op('fixed_event_create',fixed_event=fixed('W',at(1,16),at(1,17),repeat_rule='weekly',repeat_until_utc_seconds=at(15,23,59)))
    def series(id): return [e for e in state()['schedule']['fixed_events'] if e.get('series_id')==id]
    assert len(series('R'))==len(series('W'))==3
    op('fixed_event_update',event_id='R-1',scope='single',fixed_event=dict(fixed('R',at(2,15),at(2,16)),title='Single'))
    assert next(e for e in series('R') if e['id']=='R-1')['title']=='Single'
    op('fixed_event_update',event_id='W',scope='series',fixed_event=fixed('W',at(1,17),at(1,18)))
    assert all((e['start_utc_seconds']-at(1,17))%86400==0 for e in series('W'))
    st=state()
    op('schedule_commit',user_confirmed=True,proposed_schedule=st['schedule'])
    assert len(series('R'))==3
    op('fixed_event_delete',event_id='R-1',scope='single')
    assert len(series('R'))==2
    op('fixed_event_delete',event_id='W',scope='series')
    assert not series('W')
    app=reopen(); assert len(series('R'))==2
    print('PASS daily/weekly repeat, edit single/series, delete single/series, schedule commit/reopen persistence')
    op('task_create',task=task_data('MILESTONE',0,at(5,20)))
    assert task('MILESTONE')['deadline_only']
    prop=op('schedule_preview')['proposal']
    assert not any(t['task_id']=='MILESTONE' for t in prop['unscheduled_tasks'])
    assert not any(s['task_id']=='MILESTONE' for s in prop['proposed_schedule']['study_sessions'])
    assert task('MILESTONE')['status']=='Todo'
    reject('session_update_status','SESSION_NOT_ENDED',session_id='S1',status='Missed')
    clock=at(2,9,30);assert session('S1')['status']=='Planned' and session('SNEW')['status']=='Missed'
    clock=at(2,10);assert session('S1')['status']=='Missed' and session('S2')['status']=='Planned'
    op('session_update_status',session_id='S1',status='Completed')
    assert task('A')['remaining_minutes']==30
    op('session_update_status',session_id='S1',status='Planned')
    assert session('S1')['status']=='Missed' and task('A')['remaining_minutes']==90
    preview=op('recovery_preview',missed_session_id='S1')
    assert preview['validation']['valid'] and preview['recovered_minutes']>0,preview
    before=state()['schedule']
    op('schedule_commit',user_confirmed=True,proposed_schedule=preview['proposal']['proposed_schedule'],recovery_links=preview['recovery_links'])
    reject('recovery_preview','RECOVERY_EXISTS',missed_session_id='S1')
    reject('schedule_commit',user_confirmed=True,proposed_schedule=preview['proposal']['proposed_schedule'],recovery_links=preview['recovery_links'])
    app=reopen(); assert session('S1')['status']=='Missed'
    assert any(s.get('recovered_from_session_id')=='S1' for s in state()['schedule']['study_sessions'])
    assert task('MILESTONE')['deadline_only']
    print('PASS deadline-only, exact elapsed boundary, in-progress/future unchanged, recovery confirm/no duplicate/reopen')

if __name__=='__main__':
    with tempfile.TemporaryDirectory() as d: run(Path(sys.argv[1]).resolve(),Path(d))
