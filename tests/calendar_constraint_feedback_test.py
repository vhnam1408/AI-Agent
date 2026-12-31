"""Calendar feedback regression against real C++/SQLite and controlled VN dates."""
import hashlib
import sys
import tempfile
from datetime import datetime, timedelta, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ui.server import AppRuntime


def run(binary, data):
    vn = timezone(timedelta(hours=7))
    base = datetime.now(vn).replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=2)

    def at(day, h, m=0):
        return int((base + timedelta(days=day, hours=h, minutes=m)).timestamp())

    def reopen():
        instance = AppRuntime(binary, None, data, data / ".env")
        instance.backend_mode = "offline"
        return instance

    app = reopen()
    clock = at(0, 8)
    db = app.db_path_for("primary")

    def op(name, **kw):
        result = app.call_cpp_api(dict(op=name, now_utc_seconds=clock, **kw))
        assert result["ok"], result
        return result

    def rejected(name, code, parts, **kw):
        before = hashlib.sha256(db.read_bytes()).hexdigest()
        result = app.call_cpp_api(dict(op=name, now_utc_seconds=clock, **kw))
        assert not result["ok"] and result["error_code"] == code, result
        assert hashlib.sha256(db.read_bytes()).hexdigest() == before, ("DB mutated after reject", result)
        message = result.get("user_message", result.get("error", ""))
        assert all(p in message for p in parts), (parts, result)
        print("PASS reject", name, code, "|", message)
        return result

    def state():
        return op("get_state")

    def task(tid):
        return next(t for t in state()["tasks"] if t["id"] == tid)

    def session(sid):
        return next(s for s in state()["schedule"]["study_sessions"] if s["id"] == sid)

    def create(tid, title, mins, deadline, deps=()):
        return op("task_create", task=dict(id=tid, title=title, estimated_minutes=mins,
            remaining_minutes=mins, deadline_utc_seconds=deadline, dependencies=list(deps)))

    def study(sid, tid, start, end):
        return dict(id=sid, task_id=tid, start_utc_seconds=start, end_utc_seconds=end)

    def add(sid, tid, start, end):
        return op("session_create", study_session=study(sid, tid, start, end))

    def move(sid, start, end):
        return dict(session_id=sid, start_utc_seconds=start, end_utc_seconds=end)

    def fixed(id, title, start, end):
        return dict(id=id, title=title, start_utc_seconds=start, end_utc_seconds=end)

    def settings(quota):
        op("settings_update", study_window=dict(start_minutes=480, end_minutes=1320,
            utc_offset_minutes=420, max_daily_study_minutes=quota))

    settings(240)
    create("OOP", "Đồ án OOP", 180, at(3,20))
    create("DSA", "Bài tập DSA", 120, at(5,20))
    create("DM", "Toán rời rạc", 120, at(5,20), ["DSA"])
    create("B", "Ôn tập SQL", 180, at(4,20))
    add("S1", "OOP", at(0,15), at(0,17))
    add("S2", "OOP", at(0,17), at(0,18))
    add("DS", "DSA", at(1,12), at(1,14))
    add("DM-S", "DM", at(1,14), at(1,16))
    # Reproduce the user's real scenario: quota lowered after save;
    # tomorrow has 240/180, today's OOP has 180/180.
    settings(180)
    op("session_move", **move("S1", at(0,18),at(0,20)))
    assert session("S1")["start_utc_seconds"] == at(0,18)
    op("session_move", **move("S2",at(0,20),at(0,21)))
    assert session("S2")["end_utc_seconds"] - session("S2")["start_utc_seconds"] == 3600
    assert session("DS")["start_utc_seconds"] == at(1,12)
    print("PASS BUG-02 exact scenario: today 180/180, unrelated tomorrow 240/180, later move succeeds")
    create("NEW", "Buổi học ngày khác", 30, at(4,20))
    created = add("NEW-S", "NEW", at(4,9), at(4,9,30))
    assert not created.get("retained_conflicts") and not created.get("user_message"), created
    print("PASS valid manual creation on another day has no unrelated warning")
    # A strict Scheduler commit remains denied if there is an existing violation.
    rejected("schedule_commit", "VALIDATION_FAILED", ["240/180", "60 phút"], user_confirmed=True,
        proposed_schedule=state()["schedule"])
    rejected("session_move","VALIDATION_FAILED",["300/180", "120 phút"],
        **move("S2",at(1,18),at(1,19)))
    op("session_move",**move("S2",at(2,9),at(2,10)))
    op("fixed_event_create", fixed_event=fixed("F","Lý thuyết OOP",at(2,10),at(2,11)))
    add("B1","B",at(2,12),at(2,13))
    rejected("session_move","VALIDATION_FAILED",["Lý thuyết OOP","10:00","11:00","chọn giờ khác"],
        **move("S2",at(2,10),at(2,11)))
    rejected("session_move","VALIDATION_FAILED",["Ôn tập SQL","12:00","13:00","chọn giờ khác"],
        **move("S2",at(2,12),at(2,13)))
    op("session_move",**move("S2",at(2,11),at(2,12)))
    assert session("S2")["end_utc_seconds"] == session("B1")["start_utc_seconds"]
    print("PASS cross-day move and adjacent FixedEvent/StudySession without overlap")
    add("B2","B",at(2,15),at(2,16))
    rejected("session_resize","VALIDATION_FAILED",["195/180","15 phút"],
        **move("B2",at(2,15),at(2,16,15)))
    op("session_resize",**move("B2",at(2,15),at(2,15,45)))
    op("session_resize",**move("B2",at(2,15),at(2,16)))
    rejected("session_resize","VALIDATION_FAILED",["Ôn tập SQL","12:00","13:00"],
        **move("S2",at(2,11),at(2,12,15)))
    rejected("session_create","VALIDATION_FAILED",["195/180","15 phút"],
        study_session=study("extra","B",at(2,17),at(2,17,15)))
    rejected("fixed_event_create","FIXED_CONFLICT",["Đồ án OOP","11:00","12:00"],
        fixed_event=fixed("bad","Trùng lịch cố định",at(2,11),at(2,12)))
    rejected("fixed_event_update","FIXED_CONFLICT",["Đồ án OOP","11:00","12:00"],
        event_id="F",fixed_event=fixed("F","Lý thuyết OOP",at(2,11),at(2,12)))
    rejected("session_move","VALIDATION_FAILED",["08:00","22:00","07:00"],
        **move("S2",at(2,7),at(2,8)))
    rejected("session_move","VALIDATION_FAILED",["Đồ án OOP","20:00","21:00"],
        **move("S2",at(3,20),at(3,21)))
    # Dependency ordering rejection must name both real tasks.
    settings(240)
    rejected("session_move","VALIDATION_FAILED",["Bài tập DSA","Toán rời rạc","tiên quyết"],
        **move("DS",at(1,16),at(1,18)))
    op("session_update_status",session_id="S2",status="Planned",is_locked=True)
    rejected("session_move","LOCKED",["đã khóa","mở khóa"],**move("S2",at(2,9),at(2,10)))
    op("session_update_status",session_id="S2",status="Planned",is_locked=False)
    # Deadline updates must not mutate sessions, call Scheduler or change other task fields.
    before = state()
    old = task("OOP")
    op("deadline_move",task_id="OOP",deadline_utc_seconds=at(2,20))
    after = state()
    assert before["schedule"] == after["schedule"]
    assert task("OOP") == dict(old,deadline_utc_seconds=at(2,20))
    rejected("deadline_move","DEADLINE_CONFLICT",["Đồ án OOP","11:30","12:00","điều chỉnh buổi học"],
        task_id="OOP",deadline_utc_seconds=at(2,11,30))
    rejected("task_update","DEADLINE_CONFLICT",["Đồ án OOP","11:30","12:00"],
        task=dict(task("OOP"),deadline_utc_seconds=at(2,11,30)))
    op("deadline_move",task_id="DSA",deadline_utc_seconds=at(1,14))
    rejected("deadline_move","DEADLINE_CONFLICT",["Bài tập DSA","13:45","14:00"],
        task_id="DSA",deadline_utc_seconds=at(1,13,45))
    create("M","Mốc nộp bài",0,at(3,18))
    op("deadline_move",task_id="M",deadline_utc_seconds=at(4,19,15))
    create("N","Chưa có hạn",30,None)
    op("deadline_move",task_id="N",deadline_utc_seconds=at(4,20))
    assert task("M")["deadline_only"] and not task("N")["deadline_only"]
    persisted = state()
    app = reopen()
    assert persisted["schedule"] == state()["schedule"] and persisted["tasks"] == state()["tasks"]
    print("PASS deadline valid/invalid, no unrelated schedule mutation, prerequisite deadline, milestone and new deadline, reopen SQLite")


def scheduler_cases(binary, data):
    """Partial global proposal and scoped task proposal using real free slots."""
    vn = timezone(timedelta(hours=7))
    base = datetime.now(vn).replace(hour=0, minute=0, second=0, microsecond=0)+timedelta(days=2)
    at=lambda d,h,m=0:int((base+timedelta(days=d,hours=h,minutes=m)).timestamp())
    now=at(0,8)
    runtime=AppRuntime(binary,None,data,data/'.env')
    runtime.backend_mode='offline'
    def op(name, **kw):
        r=runtime.call_cpp_api(dict(op=name,now_utc_seconds=now,**kw))
        assert r["ok"],r
        return r
    def create(id,title,mins,deadline,deps=(),priority="Mid"):
        op("task_create",task=dict(id=id,title=title,estimated_minutes=mins,remaining_minutes=mins,deadline_utc_seconds=deadline,dependencies=list(deps),priority=priority))
    def session(id,task,start,end):op("session_create",study_session=dict(id=id,task_id=task,start_utc_seconds=start,end_utc_seconds=end))
    def settings(maximum):op("settings_update",study_window=dict(start_minutes=480,end_minutes=1320,utc_offset_minutes=420,max_daily_study_minutes=maximum))
    def state():return op("get_state")
    def fixed(id,start,end):op("fixed_event_create",fixed_event=dict(id=id,title=id,start_utc_seconds=start,end_utc_seconds=end))
    def preview(**kwargs):
        before=state()["schedule"]
        r=op("schedule_preview",**kwargs)
        assert before==state()["schedule"],"preview altered schedule"
        return r
    def confirm(r,**extra):
        return op("schedule_commit",user_confirmed=True,study_window=r["study_window"],proposed_schedule=r["proposal"]["proposed_schedule"],**extra)
    settings(240)
    create("OLD1","Lịch cũ một",120,at(2,20))
    create("OLD2","Lịch cũ hai",120,at(2,20))
    session("old1","OLD1",at(1,9),at(1,11))
    session("old2","OLD2",at(1,11),at(1,13))
    settings(120)
    create("URGENT","Hạn gần",60,at(0,9,15),priority="Low")
    create("LATER","Hạn sau",45,at(0,10),priority="High")
    fixed("Class1",at(0,8,15),at(0,8,45))
    fixed("Class2",at(0,9,15),at(0,9,45))
    before=state()["schedule"]
    partial = preview(task_id="URGENT")
    assert partial["validation"]["valid"] and partial["proposal"]["status"] == "PartiallyScheduled", partial
    assert sum(s["minutes"] for s in partial["added_sessions"]) == 45, partial
    assert not partial["retained_conflicts"] and not partial["blocking_feedback"], partial
    print("PASS scoped partial preview hides unrelated over-quota day without suppressing partial result")
    r=preview()
    assert r["proposal"]["status"]=="PartiallyScheduled",r
    assert r["validation"]["valid"] and r["retained_conflicts"],r
    assert len(r["retained_conflicts"]) == 1 and "240/120" in r["retained_conflicts"][0],r
    assert not r["blocking_feedback"],r
    print("PASS global preview still reports existing daily quota exactly once")
    added=r["added_sessions"]
    assert sum(s["minutes"] for s in added if s["task_id"]=="URGENT")==45,r
    assert sum(s["minutes"] for s in added if s["task_id"]=="LATER")==15,r
    assert {t["task_id"]:t["missing_minutes"] for t in r["proposal"]["unscheduled_tasks"]}=={"URGENT":15,"LATER":30},r
    confirm(r)
    after=state()["schedule"]
    assert all(s in after["study_sessions"] for s in before["study_sessions"])
    print("PASS BUG-03 partial 45+15 min, short gaps, earlier deadline prioritised, existing unrelated conflicts preserved, explicit confirm")
    op("deadline_move",task_id="URGENT",deadline_utc_seconds=at(0,11))
    create("FREE","Nhiệm vụ khác",30,at(2,22))
    scoped=preview(task_id="URGENT")
    assert scoped["validation"]["valid"],scoped
    assert not scoped["retained_conflicts"] and not scoped["blocking_feedback"],scoped
    assert sum(s["minutes"] for s in scoped["added_sessions"])==15 and all(s["task_id"]=="URGENT" for s in scoped["added_sessions"]),scoped
    confirm(scoped,task_id="URGENT")
    repeat=preview(task_id="URGENT")
    assert not repeat["added_sessions"], repeat
    assert not repeat["retained_conflicts"] and not repeat["blocking_feedback"], repeat
    assert all(s["task_id"]!="FREE" for s in state()["schedule"]["study_sessions"])
    create("NEEDS","Phụ thuộc",30,at(2,22),["FREE"])
    blocked=preview(task_id="NEEDS")
    assert not blocked["added_sessions"] and not blocked["validation"]["valid"],blocked
    assert any("Nhiệm vụ khác" in x for x in blocked["task_feedback"]),blocked
    assert not blocked["retained_conflicts"] and not blocked["blocking_feedback"], blocked
    ready=preview(task_id="FREE")
    assert ready["validation"]["valid"] and ready["added_sessions"],ready
    confirm(ready,task_id="FREE")
    dependent=preview(task_id="NEEDS")
    assert dependent["validation"]["valid"] and dependent["added_sessions"],dependent
    first=min(s["start_utc_seconds"] for s in dependent["added_sessions"])
    last=max(s["end_utc_seconds"] for s in state()["schedule"]["study_sessions"] if s["task_id"]=="FREE")
    assert first>=last
    confirm(dependent,task_id="NEEDS")
    print("PASS scoped preview/confirm, no duplicate, other tasks untouched, prerequisite name/ordering")
    persisted=state()["schedule"]
    runtime=AppRuntime(binary,None,data,data/'.env')
    runtime.backend_mode='offline'
    assert persisted==state()["schedule"]
    print("PASS partial/scoped proposals persisted in reopened SQLite")


def recovery_and_completion_sync_cases(binary, data):
    """Issue 1 (recovery_preview scoping/dedup) and Issue 2 (Task <-> StudySession completion sync)."""
    vn = timezone(timedelta(hours=7))
    base = datetime.now(vn).replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=2)
    at = lambda d, h, m=0: int((base + timedelta(days=d, hours=h, minutes=m)).timestamp())
    clock = at(0, 8)
    runtime = AppRuntime(binary, None, data, data / ".env")
    runtime.backend_mode = "offline"
    db = runtime.db_path_for("primary")

    def reopen():
        nonlocal runtime
        runtime = AppRuntime(binary, None, data, data / ".env")
        runtime.backend_mode = "offline"

    def op(name, **kw):
        r = runtime.call_cpp_api(dict(op=name, now_utc_seconds=clock, **kw))
        assert r["ok"], r
        return r

    def rejected(name, code, **kw):
        before = hashlib.sha256(db.read_bytes()).hexdigest()
        r = runtime.call_cpp_api(dict(op=name, now_utc_seconds=clock, **kw))
        assert not r["ok"] and r["error_code"] == code, r
        assert hashlib.sha256(db.read_bytes()).hexdigest() == before, ("DB mutated after reject", r)
        return r

    def state():
        return op("get_state")

    def task(tid):
        return next(t for t in state()["tasks"] if t["id"] == tid)

    def session(sid):
        return next(s for s in state()["schedule"]["study_sessions"] if s["id"] == sid)

    def create(tid, title, mins, deadline, deps=()):
        op("task_create", task=dict(id=tid, title=title, estimated_minutes=mins,
            remaining_minutes=mins, deadline_utc_seconds=deadline, dependencies=list(deps)))

    def add(sid, tid, start, end):
        op("session_create", study_session=dict(id=sid, task_id=tid,
            start_utc_seconds=start, end_utc_seconds=end))

    def settings(quota):
        op("settings_update", study_window=dict(start_minutes=480, end_minutes=1320,
            utc_offset_minutes=420, max_daily_study_minutes=quota))

    # Issue 1: recovery_preview ignores unrelated over-quota violation on day 0 and
    # still succeeds onto day 1 with empty retained_conflicts/blocking_feedback.
    settings(240)
    create("OVER1", "Over quota A", 120, at(3, 20))
    create("OVER2", "Over quota B", 120, at(3, 20))
    add("S-O1", "OVER1", at(0, 9), at(0, 11))
    add("S-O2", "OVER2", at(0, 11), at(0, 13))
    settings(120)

    create("REC", "Task recovery", 60, at(3, 20))
    add("S-REC-SRC", "REC", at(1, 9), at(1, 9, 30))
    # Advance clock past S-REC-SRC so it becomes Missed.
    clock = at(1, 10)
    assert session("S-REC-SRC")["status"] == "Missed"
    # Note: day 0 is now in the past too; create a new unrelated over-quota on day 2
    # while day 1 has plenty of room for recovery.
    settings(240)
    create("FUT-O1", "Future over A", 120, at(4, 20))
    create("FUT-O2", "Future over B", 120, at(4, 20))
    add("S-FO1", "FUT-O1", at(2, 9), at(2, 11))
    add("S-FO2", "FUT-O2", at(2, 11), at(2, 13))
    settings(120)

    rec_prev = op("recovery_preview", missed_session_id="S-REC-SRC")
    assert rec_prev["validation"]["valid"], rec_prev
    assert rec_prev["recovered_minutes"] > 0, rec_prev
    assert not rec_prev.get("retained_conflicts") and not rec_prev.get("blocking_feedback"), rec_prev
    op("schedule_commit", user_confirmed=True,
       proposed_schedule=rec_prev["proposal"]["proposed_schedule"],
       recovery_links=rec_prev["recovery_links"])
    assert session("S-FO1")["start_utc_seconds"] == at(2, 9)
    assert session("S-FO2")["start_utc_seconds"] == at(2, 11)
    print("PASS Issue 1 recovery_preview ignores unrelated over-quota day and commits cleanly")

    # Issue 1: calendarFailure deduplicates violations by user_message.
    settings(60)
    rej = rejected("session_move", "VALIDATION_FAILED",
                   session_id="S-FO2", start_utc_seconds=at(2, 9), end_utc_seconds=at(2, 11))
    msgs = [v["user_message"] for v in rej["violations"]]
    assert len(msgs) == len(set(msgs)), msgs
    print("PASS Issue 1 calendarFailure deduplicates user_message")


def completion_sync_cases(binary, data):
    """Issue 2: Task <-> StudySession completion sync in an isolated SQLite DB."""
    vn = timezone(timedelta(hours=7))
    base = datetime.now(vn).replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=2)
    at = lambda d, h, m=0: int((base + timedelta(days=d, hours=h, minutes=m)).timestamp())
    clock = at(1, 10)
    runtime = AppRuntime(binary, None, data, data / ".env")
    runtime.backend_mode = "offline"
    db = runtime.db_path_for("primary")

    def reopen():
        nonlocal runtime
        runtime = AppRuntime(binary, None, data, data / ".env")
        runtime.backend_mode = "offline"

    def op(name, **kw):
        r = runtime.call_cpp_api(dict(op=name, now_utc_seconds=clock, **kw))
        assert r["ok"], r
        return r

    def rejected(name, code, **kw):
        before = hashlib.sha256(db.read_bytes()).hexdigest()
        r = runtime.call_cpp_api(dict(op=name, now_utc_seconds=clock, **kw))
        assert not r["ok"] and r["error_code"] == code, r
        assert hashlib.sha256(db.read_bytes()).hexdigest() == before, ("DB mutated after reject", r)
        return r

    def state():
        return op("get_state")

    def task(tid):
        return next(t for t in state()["tasks"] if t["id"] == tid)

    def session(sid):
        return next(s for s in state()["schedule"]["study_sessions"] if s["id"] == sid)

    def create(tid, title, mins, deadline, deps=()):
        op("task_create", task=dict(id=tid, title=title, estimated_minutes=mins,
            remaining_minutes=mins, deadline_utc_seconds=deadline, dependencies=list(deps)))

    def add(sid, tid, start, end):
        op("session_create", study_session=dict(id=sid, task_id=tid,
            start_utc_seconds=start, end_utc_seconds=end))

    def settings(quota):
        op("settings_update", study_window=dict(start_minutes=480, end_minutes=1320,
            utc_offset_minutes=420, max_daily_study_minutes=quota))

    # Issue 2: Task <-> StudySession completion sync (manual, future, locked, past missed,
    # cancelled, missed-with-recovery, elapsed-while-done, repeated cycles, dependencies).
    settings(600)
    create("PRE", "Prerequisite task", 15, at(5, 20))
    add("S-PRE", "PRE", at(1, 10), at(1, 10, 15))
    op("task_update", task=dict(task("PRE"), status="Done"))
    assert session("S-PRE")["status"] == "Completed"
    assert task("PRE")["remaining_minutes"] == 0

    create("SYNC", "Sync task", 180, at(6, 20), ["PRE"])
    add("S-MAN", "SYNC", at(1, 12), at(1, 12, 30))      # manually completed before Done
    add("S-FUT", "SYNC", at(2, 13), at(2, 13, 30))      # future Planned
    add("S-LOCK", "SYNC", at(2, 14), at(2, 14, 30))     # future locked Planned
    add("S-PAST", "SYNC", at(1, 10, 15), at(1, 10, 45)) # will be past Missed (no recovery)
    add("S-CAN", "SYNC", at(2, 15), at(2, 15, 30))      # Cancelled
    add("S-MREC", "SYNC", at(1, 10, 45), at(1, 11))     # will be Missed with recovery link
    add("S-INPROG", "SYNC", at(1, 11), at(1, 11, 30))    # will be in progress at 11:15
    op("session_update_status", session_id="S-MAN", status="Completed")
    op("session_update_status", session_id="S-LOCK", status="Planned", is_locked=True)
    op("session_update_status", session_id="S-CAN", status="Cancelled")
    assert task("SYNC")["remaining_minutes"] == 150

    # Advance past S-PAST and S-MREC so both expire to Missed while S-INPROG is in progress.
    clock = at(1, 11, 15)
    assert session("S-PAST")["status"] == "Missed"
    assert session("S-MREC")["status"] == "Missed"
    assert session("S-INPROG")["status"] == "Planned"
    # Create an active recovery session for S-MREC via recovery_preview + commit.
    mp = op("recovery_preview", missed_session_id="S-MREC")
    assert mp["validation"]["valid"] and mp["added_sessions"], mp
    rec_ids = [s["id"] for s in mp["added_sessions"]]
    op("schedule_commit", user_confirmed=True,
       proposed_schedule=mp["proposal"]["proposed_schedule"],
       recovery_links=mp["recovery_links"])

    # Mark SYNC Done while on a lowered-quota day too.
    settings(30)
    res_done = op("task_update", task=dict(task("SYNC"), status="Done"))
    assert res_done["task"]["status"] == "Done" and res_done["task"]["remaining_minutes"] == 0
    assert session("S-MAN")["status"] == "Completed"
    assert session("S-FUT")["status"] == "Completed"
    assert session("S-LOCK")["status"] == "Completed" and session("S-LOCK")["is_locked"] is True
    assert session("S-PAST")["status"] == "Completed"
    assert session("S-INPROG")["status"] == "Completed"
    assert session("S-CAN")["status"] == "Cancelled"
    assert session("S-MREC")["status"] == "Missed"
    for rid in rec_ids:
        assert session(rid)["status"] == "Completed", rid

    # Reopen SQLite and verify persistence.
    reopen()
    assert task("SYNC")["status"] == "Done" and task("SYNC")["remaining_minutes"] == 0
    assert session("S-FUT")["status"] == "Completed"
    assert session("S-LOCK")["status"] == "Completed" and session("S-LOCK")["is_locked"] is True
    assert session("S-PAST")["status"] == "Completed"
    assert session("S-MREC")["status"] == "Missed"

    # Reopen PRE must be rejected because dependent SYNC is Done.
    rejected("task_update", "DEPENDENCY_INCOMPLETE", task=dict(task("PRE"), status="Todo"))
    assert session("S-PRE")["status"] == "Completed"

    # Uncheck SYNC (Done -> Todo): preserves manual history, restores auto-completed,
    # restores Missed for S-PAST, keeps lock on S-LOCK, keeps exact remaining_minutes.
    expected_rem = 150
    res_open = op("task_update", task=dict(task("SYNC"), status="Todo"))
    assert res_open["task"]["status"] == "Todo"
    assert res_open["task"]["remaining_minutes"] == expected_rem, res_open["task"]
    assert session("S-MAN")["status"] == "Completed"
    assert session("S-FUT")["status"] == "Planned"
    assert session("S-LOCK")["status"] == "Planned" and session("S-LOCK")["is_locked"] is True
    assert session("S-PAST")["status"] == "Missed"
    assert session("S-INPROG")["status"] == "Planned"
    assert session("S-CAN")["status"] == "Cancelled"
    assert session("S-MREC")["status"] == "Missed"
    for rid in rec_ids:
        assert session(rid)["status"] == "Planned", rid

    # Repeated tick/untick (5 cycles): zero drift, no double-counting.
    for i in range(5):
        op("task_update", task=dict(task("SYNC"), status="Done"))
        assert task("SYNC")["remaining_minutes"] == 0
        assert session("S-FUT")["status"] == "Completed"
        op("task_update", task=dict(task("SYNC"), status="Todo"))
        assert task("SYNC")["remaining_minutes"] == expected_rem, (i, task("SYNC"))
        assert session("S-MAN")["status"] == "Completed"
        assert session("S-FUT")["status"] == "Planned"
        assert session("S-PAST")["status"] == "Missed"
    print("PASS Issue 2 sync Done/Todo, manual preserved, locked/cancelled/missed-with-recovery, 5 cycles no drift")

    # Elapsed session while Task is Done: advance clock past S-FUT.end, then untick.
    op("task_update", task=dict(task("SYNC"), status="Done"))
    clock = at(2, 13, 45)
    op("task_update", task=dict(task("SYNC"), status="Todo"))
    assert session("S-FUT")["status"] == "Missed", session("S-FUT")
    assert session("S-LOCK")["status"] == "Planned"
    assert session("S-MAN")["status"] == "Completed"
    assert task("SYNC")["remaining_minutes"] == expected_rem
    print("PASS Issue 2 elapsed-while-Done restores to Missed")

    # Dependency completion enforcement: reopen PRE, try marking SYNC Done -> rejected.
    settings(600)
    create("D-PRE", "Dep Pre", 30, at(6, 20))
    create("D-DEP", "Dep Child", 30, at(6, 20), ["D-PRE"])
    add("S-DPRE", "D-PRE", at(3, 9), at(3, 9, 30))
    add("S-DDEP", "D-DEP", at(3, 10), at(3, 10, 30))
    rejected("task_update", "DEPENDENCY_INCOMPLETE", task=dict(task("D-DEP"), status="Done"))
    assert session("S-DDEP")["status"] == "Planned"
    op("task_update", task=dict(task("D-PRE"), status="Done"))
    op("task_update", task=dict(task("D-DEP"), status="Done"))
    assert session("S-DPRE")["status"] == "Completed" and session("S-DDEP")["status"] == "Completed"
    rejected("task_update", "DEPENDENCY_INCOMPLETE", task=dict(task("D-PRE"), status="Todo"))
    op("task_update", task=dict(task("D-DEP"), status="Todo"))
    assert session("S-DDEP")["status"] == "Planned"
    op("task_update", task=dict(task("D-PRE"), status="Todo"))
    assert session("S-DPRE")["status"] == "Planned"
    assert task("D-PRE")["remaining_minutes"] == 30 and task("D-DEP")["remaining_minutes"] == 30
    print("PASS Issue 2 dependency completion and reopen enforcement")


if __name__ == "__main__":
    # CTest pipes stdout on Windows, where the default code page may not
    # support the Vietnamese feedback under test.
    sys.stdout.reconfigure(encoding="utf-8")
    with tempfile.TemporaryDirectory() as directory:
        run(Path(sys.argv[1]).resolve(), Path(directory))
    with tempfile.TemporaryDirectory() as directory:
        scheduler_cases(Path(sys.argv[1]).resolve(), Path(directory))
    with tempfile.TemporaryDirectory() as directory:
        recovery_and_completion_sync_cases(Path(sys.argv[1]).resolve(), Path(directory))
    with tempfile.TemporaryDirectory() as directory:
        completion_sync_cases(Path(sys.argv[1]).resolve(), Path(directory))
