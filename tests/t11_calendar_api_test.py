"""T11 regression: real SQLite/C++ API; no LLM or personal database."""
import hashlib
import sys
import tempfile
from datetime import datetime, timedelta, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ui.server import AppRuntime


def run(binary, data):
    def reopen():
        rt = AppRuntime(binary, None, data, data / ".env")
        rt.backend_mode = "offline"
        return rt

    app = reopen()
    def op(name, **kwargs):
        result = app.call_cpp_api({"op": name, **kwargs})
        assert result.get("ok"), result
        return result

    def rejected(name, code=None, **kwargs):
        result = app.call_cpp_api({"op": name, **kwargs})
        assert not result.get("ok"), result
        if code:
            assert result.get("error_code") == code, result
        return result

    vn = timezone(timedelta(hours=7))
    base = datetime.now(vn).replace(hour=0, minute=0, second=0, microsecond=0) + timedelta(days=1)
    def at(day, hour, minute=0):
        return int((base + timedelta(days=day, hours=hour, minutes=minute)).timestamp())

    for tid in ("A", "B"):
        op("task_create", task={"id": tid, "title": tid, "estimated_minutes": 60,
                               "deadline_utc_seconds": at(4, 23, 59)})
    fixed = {"id": "F", "title": "Fixed", "start_utc_seconds": at(1, 10),
             "end_utc_seconds": at(1, 11)}
    op("fixed_event_create", fixed_event=fixed)
    def session(sid, tid, day, hour):
        return {"id": sid, "task_id": tid, "start_utc_seconds": at(day, hour),
                "end_utc_seconds": at(day, hour+1), "status": "Planned", "is_locked": False}
    initial = session("S-A", "A", 0, 9)
    second = session("S-B", "B", 1, 11)
    win = {"start_minutes": 480, "end_minutes": 1320, "utc_offset_minutes": 420,
           "max_daily_study_minutes": 180}
    op("schedule_commit", user_confirmed=True, study_window=win,
       proposed_schedule={"fixed_events": [fixed], "study_sessions": [initial, second]})
    def read():
        return next(x for x in reopen().full_state()["schedule"]["study_sessions"] if x["id"] == "S-A")

    def move(start, end, code=None):
        kwargs = dict(session_id="S-A", start_utc_seconds=start, end_utc_seconds=end)
        return op("session_move", **kwargs) if code is None else rejected("session_move", code, **kwargs)

    move(at(1, 9), at(1, 10))
    saved = read()
    assert saved["start_utc_seconds"] == at(1, 9) and saved["end_utc_seconds"] - saved["start_utc_seconds"] == 3600
    for start, end, code in [(at(1, 10), at(1, 11), "VALIDATION_FAILED"),
                             (at(1, 11), at(1, 12), "VALIDATION_FAILED"),
                             (at(1, 7), at(1, 8), "VALIDATION_FAILED"),
                             (at(5, 9), at(5, 10), "VALIDATION_FAILED"),
                             (at(1, 8), at(1, 10), "DURATION_CHANGED")]:
        move(start, end, code)
        assert read() == saved
    print("PASS move cross-day, preserve duration, reject overlap/window/deadline/resize, durable SQLite")
    op("session_update_status", session_id="S-A", status="Planned", is_locked=True)
    assert read()["is_locked"]
    move(at(2, 9), at(2, 10), "LOCKED")
    op("session_update_status", session_id="S-A", status="Planned", is_locked=False)
    move(at(2, 9), at(2, 10))
    assert read()["start_utc_seconds"] == at(2, 9) and not read()["is_locked"]
    print("PASS lock/unlock and move, persisted")
    for status in ("Completed", "Planned"):
        op("session_update_status", session_id="S-A", status=status)
        assert read()["status"] == status
        if status != "Planned":
            move(at(3, 9), at(3, 10), "SESSION_NOT_PLANNED")
    rejected("session_update_status", "SESSION_NOT_ENDED", session_id="S-A", status="Missed")
    print("PASS status changes, future Missed rejected and non-Planned move rejection")
    before = hashlib.sha256(app.db_path_for().read_bytes()).hexdigest()
    for start, end in [(1200, 480), (480, 480)]:
        invalid = dict(win, start_minutes=start, end_minutes=end)
        for operation in ("schedule_preview", "what_if_preview", "settings_update", "schedule_commit"):
            kwargs = {"study_window": invalid}
            if operation == "schedule_commit":
                kwargs.update(user_confirmed=True, proposed_schedule={"fixed_events": [], "study_sessions": []})
            res = rejected(operation, **kwargs)
            assert res["error"] == "Giờ kết thúc phải lớn hơn giờ bắt đầu.", res
        assert hashlib.sha256(app.db_path_for().read_bytes()).hexdigest() == before
    print("PASS reversed/equal window rejected by preview, What-if, settings and commit without DB writes")
    for ds, limit in [("demo_scheduling", 180), ("demo_recovery", 240), ("primary", 180)]:
        state = app.switch_dataset(ds, reseed=ds != "primary")
        assert state["ok"] and state["study_window"]["max_daily_study_minutes"] == limit
        assert hashlib.sha256(app.db_path_for("primary").read_bytes()).hexdigest() == before
    print("PASS dataset separation and persisted limits")

    # BUG-04: actual first-load/reseed flow and fixed-clock boundary coverage.
    def check_seed(state):
        sessions = {x["id"]: x for x in state["schedule"]["study_sessions"]}
        missed, future = sessions["S_CODE_MISSED"], sessions["S_UML_LOCKED"]
        assert missed["status"] == "Missed" and missed["end_utc_seconds"] < state["now_utc_seconds"], state
        assert missed["end_utc_seconds"] - missed["start_utc_seconds"] == 90 * 60
        assert future["status"] == "Planned" and future["is_locked"]
        assert future["start_utc_seconds"] > state["now_utc_seconds"]
        assert not any(x["status"] == "Missed" and x["end_utc_seconds"] >= state["now_utc_seconds"] for x in sessions.values())
        return sessions

    # First creation of demo_recovery occurred in the dataset loop above.
    check_seed(app.switch_dataset("demo_recovery"))
    check_seed(app.switch_dataset("demo_recovery", reseed=True))
    for hour, minute in [(0, 0), (12, 48), (19, 0), (20, 29), (20, 30), (20, 31), (23, 59)]:
        clock = datetime(2026, 12, 30, hour, minute, tzinfo=vn)
        now = int(clock.timestamp())
        op("seed_demo", scenario="recovery", now_utc_seconds=now)
        sessions = check_seed(op("get_state", now_utc_seconds=now))
        expected_day = clock.date() if (hour, minute) > (20, 30) else (clock - timedelta(days=1)).date()
        actual_start = datetime.fromtimestamp(sessions["S_CODE_MISSED"]["start_utc_seconds"], vn)
        assert actual_start.date() == expected_day and (actual_start.hour, actual_start.minute) == (19, 0)
    print("PASS BUG-04 seed/reseed: 7 fixed-clock cases (00:00, 12:48, 19:00, 20:29, 20:30, 20:31, 23:59)")

    # Updated BUG-04 contract: elapsed Planned auto-transitions, future
    # or in-progress sessions stay Planned; explicit future Missed is rejected.
    now = int(datetime(2026, 12, 31, 0, 1, tzinfo=vn).timestamp())
    op("seed_demo", scenario="recovery", now_utc_seconds=now)
    original = check_seed(op("get_state", now_utc_seconds=now))
    rejected("session_update_status", "SESSION_NOT_ENDED", session_id="S_UML_LOCKED", status="Missed", now_utc_seconds=now)
    reopened = reopen()
    reopened.dataset = "demo_recovery"
    end = original["S_UML_LOCKED"]["end_utc_seconds"]
    in_progress = reopened.call_cpp_api({"op": "get_state", "now_utc_seconds": end-1})
    assert next(x for x in in_progress["schedule"]["study_sessions"] if x["id"]=="S_UML_LOCKED")["status"]=="Planned"
    later = reopened.call_cpp_api({"op": "get_state", "now_utc_seconds": end})
    persisted = {x["id"]: x for x in later["schedule"]["study_sessions"]}
    assert persisted["S_CODE_MISSED"]["status"] == "Missed"
    assert persisted["S_UML_LOCKED"]["status"] == "Missed" and persisted["S_UML_LOCKED"]["is_locked"]
    assert all(persisted[sid]["start_utc_seconds"] == x["start_utc_seconds"] for sid, x in original.items())
    print("PASS BUG-04 updated: future/in-progress Planned; elapsed auto-Missed exactly at end; history intact")

    # Explicit restore resets the demo, then use real Adaptive Recovery preview/commit.
    check_seed(app.switch_dataset("demo_recovery", reseed=True))
    state = app.full_state()
    clock = state["now_utc_seconds"]
    before_schedule = state["schedule"]
    preview = op("recovery_preview", missed_session_id="S_CODE_MISSED", study_window=state["study_window"],
                 now_utc_seconds=clock, planning_days=14)
    assert preview["validation"]["valid"], preview
    assert preview["proposal"]["status"] == "Scheduled", preview
    assert preview["missed_minutes"] == preview["recovered_minutes"] == 90, preview
    assert all(x["start_utc_seconds"] >= clock and x["task_id"] == "T_CODE" for x in preview["added_sessions"]), preview
    assert app.full_state()["schedule"] == before_schedule, "preview wrote confirmed schedule"
    op("schedule_commit", user_confirmed=True, study_window=state["study_window"],
       proposed_schedule=preview["proposal"]["proposed_schedule"], recovery_links=preview["recovery_links"],
       now_utc_seconds=clock)
    reopened = reopen()
    saved = reopened.switch_dataset("demo_recovery")["schedule"]
    added = [x for x in saved["study_sessions"] if x.get("recovered_from_session_id") == "S_CODE_MISSED"]
    assert sum(x["end_utc_seconds"] - x["start_utc_seconds"] for x in added) == 90 * 60
    for old in before_schedule["study_sessions"]:
        assert old in saved["study_sessions"], old
    assert hashlib.sha256(app.db_path_for("primary").read_bytes()).hexdigest() == before
    print("PASS BUG-04 Adaptive Recovery 90 minutes, preview read-only, commit/reopen, locked and missed retained, primary unchanged")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        run(Path(sys.argv[1]).resolve(), Path(directory))
