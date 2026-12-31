"""Offline integration tests for the real EduSchedule API and SQLite."""
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from ui.server import AppRuntime

BINARY = ROOT / "build/release/ai_agent.exe"
HOUR = 3600
DAY = 24 * HOUR
VN = timezone(timedelta(hours=7))
NOW = int(datetime(2030, 1, 1, 9, tzinfo=VN).timestamp())
START = NOW + DAY
TASK = dict(id="A", title="Ôn tập đồ thị", estimated_minutes=60)
EVENT = dict(id="F", title="Lớp học", start_utc_seconds=START, end_utc_seconds=START + HOUR)


class ApiCase(unittest.TestCase):
    def setUp(self):
        folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.app = AppRuntime(BINARY, None, folder, folder / ".env")
        self.app.backend_mode = "offline"

    def call(self, op, **params):
        return self.app.call_cpp_api(dict(op=op, now_utc_seconds=NOW, **params))

    def ok(self, op, **params):
        result = self.call(op, **params)
        self.assertTrue(result.get("ok"), result)
        return result

    def snapshot(self):
        state = self.ok("get_state")
        return state["tasks"], state["schedule"], state["study_window"]

    def reject(self, code, op, **params):
        before = self.snapshot()
        result = self.call(op, **params)
        self.assertIs(result.get("ok"), False, result)
        self.assertEqual(result.get("error_code"), code, result)
        self.assertEqual(self.snapshot(), before, "Rejected request changed saved data")


class Tasks(ApiCase):
    def test_unicode_and_quotes(self):
        title = 'Ôn chương "Cây" và đồ thị'
        self.ok("task_create", task=dict(TASK, title=title))
        self.assertEqual(self.ok("get_state")["tasks"][0]["title"], title)

    def test_duplicate_cannot_overwrite(self):
        self.ok("task_create", task=TASK)
        self.reject("DUPLICATE", "task_create", task=dict(TASK, title="Other"))

    def test_zero_estimate(self):
        self.reject("INVALID_TASK", "task_create", task=dict(TASK, estimated_minutes=0))

    def test_blank_title_on_update(self):
        self.ok("task_create", task=TASK)
        self.reject("INVALID_TASK", "task_update", task=dict(TASK, title=""))

    def test_update_preserves_dependencies(self):
        self.create_chain()
        self.ok("task_update", task=dict(TASK, title="Bài mới", id="B", dependencies=["A"]))
        saved = {t["id"]: t for t in self.ok("get_state")["tasks"]}
        self.assertEqual(saved["B"]["dependencies"], ["A"])
        self.assertEqual(saved["B"]["title"], "Bài mới")

    def create_chain(self):
        self.ok("task_create", task=TASK)
        self.ok("task_create", task=dict(TASK, id="B", dependencies=["A"]))

    def test_cycle_on_update(self):
        self.create_chain()
        self.reject("CYCLE", "task_update", task=dict(TASK, dependencies=["B"]))

    def test_cannot_delete_prerequisite(self):
        self.create_chain()
        self.reject("TASK_IN_USE", "task_delete", task_id="A")

    def test_delete_leaf_keeps_parent(self):
        self.create_chain()
        self.ok("task_delete", task_id="B")
        self.assertEqual([t["id"] for t in self.ok("get_state")["tasks"]], ["A"])

    def test_move_deadline(self):
        self.ok("task_create", task=TASK)
        self.ok("deadline_move", task_id="A", deadline_utc_seconds=START)
        self.assertEqual(self.ok("get_state")["tasks"][0]["deadline_utc_seconds"], START)


class ChatDrafts(ApiCase):
    def test_preview_and_confirmation_are_separate(self):
        before = self.snapshot()
        draft = dict(TASK, estimated_minutes=180, deadline_utc_seconds=START + 5 * DAY)
        window = dict(before[2], max_daily_study_minutes=60)
        args = dict(task_id=draft["id"], draft_task=draft, study_window=window)
        preview = self.ok("schedule_preview", **args)
        self.assertEqual(self.snapshot(), before)
        self.assertTrue(preview["validation"]["valid"])
        sessions = preview["added_sessions"]
        self.assertEqual([s["minutes"] for s in sessions], [60, 60, 60])
        self.assertEqual(len({datetime.fromtimestamp(s["start_utc_seconds"], VN).date()
                              for s in sessions}), 3)
        args["proposed_schedule"] = preview["proposal"]["proposed_schedule"]
        self.reject("CONFIRMATION_REQUIRED", "schedule_commit", user_confirmed=False, **args)
        self.ok("schedule_commit", user_confirmed=True, **args)
        tasks, schedule, saved_window = self.snapshot()
        self.assertEqual(tasks[0]["deadline_utc_seconds"], draft["deadline_utc_seconds"])
        self.assertEqual(len(schedule["study_sessions"]), 3)
        self.assertEqual(saved_window, before[2])
        self.reject("INVALID_TASK", "schedule_commit", user_confirmed=True, **args)


class Events(ApiCase):
    def series(self, days=2, rule="daily"):
        return dict(EVENT, repeat_rule=rule, repeat_until_utc_seconds=START + days * DAY)

    def events(self):
        return sorted(self.ok("get_state")["schedule"]["fixed_events"],
                      key=lambda event: event["start_utc_seconds"])

    def test_daily_includes_last_start(self):
        self.ok("fixed_event_create", fixed_event=self.series())
        self.assertEqual([e["start_utc_seconds"] for e in self.events()],
                         [START, START + DAY, START + 2 * DAY])

    def test_weekly_stops_before_next_week(self):
        self.ok("fixed_event_create", fixed_event=self.series(13, "weekly"))
        self.assertEqual([e["end_utc_seconds"] for e in self.events()],
                         [START + HOUR, START + 7 * DAY + HOUR])

    def test_end_before_first_occurrence(self):
        self.reject("INVALID_RECURRENCE", "fixed_event_create", fixed_event=self.series(-1))

    def test_recurrence_over_730_days(self):
        self.reject("INVALID_RECURRENCE", "fixed_event_create", fixed_event=self.series(731))

    def test_unsupported_rule(self):
        self.reject("INVALID_RECURRENCE", "fixed_event_create", fixed_event=self.series(10, "bad"))

    def test_zero_duration(self):
        self.reject("INVALID", "fixed_event_create", fixed_event=dict(EVENT, end_utc_seconds=START))

    def test_delete_middle_only(self):
        self.ok("fixed_event_create", fixed_event=self.series())
        first, middle, last = self.events()
        self.ok("fixed_event_delete", event_id=middle["id"], scope="single")
        self.assertEqual(self.events(), [first, last])

    def test_delete_series_from_last_occurrence(self):
        self.ok("fixed_event_create", fixed_event=self.series())
        self.ok("fixed_event_delete", event_id=self.events()[-1]["id"], scope="series")
        self.assertEqual(self.events(), [])


class Sessions(ApiCase):
    def setUp(self):
        super().setUp()
        self.ok("task_create", task=dict(TASK, deadline_utc_seconds=START + 4 * HOUR))
        self.window = dict(start_minutes=480, end_minutes=1200, utc_offset_minutes=420,
                           max_daily_study_minutes=120)
        session = dict(id="S", task_id="A", status="Planned", is_locked=False,
                       start_utc_seconds=START, end_utc_seconds=START + HOUR)
        self.schedule = dict(fixed_events=[], study_sessions=[session])

    def commit(self):
        self.ok("schedule_commit", user_confirmed=True, study_window=self.window,
                proposed_schedule=self.schedule)

    def slot(self, offset, duration=HOUR):
        return dict(session_id="S", start_utc_seconds=START + offset,
                    end_utc_seconds=START + offset + duration)

    def test_commit_requires_confirmation(self):
        self.reject("CONFIRMATION_REQUIRED", "schedule_commit", user_confirmed=False,
                    proposed_schedule=self.schedule, study_window=self.window)

    def test_move_to_window_start(self):
        self.commit()
        self.ok("session_move", **self.slot(-HOUR))
        saved, = self.ok("get_state")["schedule"]["study_sessions"]
        self.assertEqual(saved["start_utc_seconds"], START - HOUR)
        self.assertEqual(saved["end_utc_seconds"], START)

    def test_one_minute_before_window(self):
        self.commit()
        self.reject("VALIDATION_FAILED", "session_move", **self.slot(-HOUR - 60))

    def test_one_minute_past_deadline(self):
        self.commit()
        self.reject("VALIDATION_FAILED", "session_move", **self.slot(3 * HOUR + 60))

    def test_move_cannot_shorten(self):
        self.commit()
        self.reject("DURATION_CHANGED", "session_move", **self.slot(0, HOUR - 60))

    def test_resize_cannot_shift_start(self):
        self.commit()
        self.reject("INVALID", "session_resize", **self.slot(60, HOUR - 60))

    def test_locked_resize(self):
        self.commit()
        self.ok("session_update_status", session_id="S", status="Planned", is_locked=True)
        self.reject("LOCKED", "session_resize", **self.slot(0, HOUR // 2))

    def test_future_session_cannot_be_missed(self):
        self.commit()
        self.reject("SESSION_NOT_ENDED", "session_update_status", session_id="S", status="Missed")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
