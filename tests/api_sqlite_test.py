"""Exercise the Web UI adapter and real --api backend on isolated databases."""
import hashlib
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ui.server import AppRuntime


def check_response(response):
    if not response.get("ok"):
        raise RuntimeError(f"{response.get('error_code')}: {response.get('error')}")
    return response


def run(binary, data):
    def open_app():
        app = AppRuntime(binary, None, data, data / ".env")
        app.backend_mode = "offline"
        return app

    app = open_app()
    primary = app.db_path_for()
    task = {"id": "T03-PRIMARY", "title": "Ôn tập SQLite", "estimated_minutes": 30}
    check_response(app.call_cpp_api({"op": "task_create", "task": task}))
    app = open_app()
    tasks = check_response(app.full_state())["tasks"]
    assert len(tasks) == 1 and tasks[0]["id"] == task["id"] and tasks[0]["title"] == task["title"]
    print("PASS primary.db: task_create and reopen", tasks[0]["id"])
    before = hashlib.sha256(primary.read_bytes()).hexdigest()
    print("primary.db SHA-256 before", before)

    goal = "Nộp bài tập lớn OOP môn CSC10003 vào thứ Sáu tuần sau, khoảng 120 phút."
    workspace_files = sorted(path for path in data.rglob("*.ics"))
    response = check_response(app.call_cpp_api({"op": "agent_chat", "goal": goal}))
    assert response["needs_confirmation"] is True
    assert response["stop_reason"] == "deadline_confirmation_required"
    assert "YYYY-MM-DD" in response["answer"] and response["tool_calls"] == 0
    assert hashlib.sha256(primary.read_bytes()).hexdigest() == before
    assert sorted(path for path in data.rglob("*.ics")) == workspace_files
    assert check_response(app.full_state())["tasks"] == tasks
    print("PASS BUG-DEMO-01: asked for a date before any tool calls or writes")

    explicit = app.call_cpp_api({"op": "agent_chat", "goal": goal.replace("thứ Sáu tuần sau", "2026-12-24")})
    assert explicit["error_code"] == "OFFLINE_MODE", "Explicit date must reach the regular chat flow"

    for dataset, limit, sessions in [("demo_scheduling", 180, 0), ("demo_recovery", 240, 2)]:
        state = check_response(app.switch_dataset(dataset, reseed=True))
        assert app.db_path_for() == data / (dataset + ".db")
        assert len(state["tasks"]) == 3 and all(t["id"] != task["id"] for t in state["tasks"])
        assert len(state["schedule"]["fixed_events"]) == 2
        assert len(state["schedule"]["study_sessions"]) == sessions
        assert state["study_window"]["max_daily_study_minutes"] == limit
        check_response(app.call_cpp_api({"op": "schedule_preview"}))
        after = hashlib.sha256(primary.read_bytes()).hexdigest()
        assert before == after, f"{dataset} modified primary.db"
        print(f"PASS {dataset}.db: seed_demo, get_state, schedule_preview. primary.db SHA-256 after {after}")

    assert check_response(app.switch_dataset("primary"))["tasks"] == tasks


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        run(Path(sys.argv[1]).resolve(), Path(temp).resolve() / "Dữ liệu T03")
