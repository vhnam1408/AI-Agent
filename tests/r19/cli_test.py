"""R19 subprocess regression. Explicit --kaggle collects live evidence without mock verdicts."""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

if not __debug__:
    raise SystemExit("Assertions required")
app, helper = (Path(arg).resolve() for arg in sys.argv[1:3])
root = Path(__file__).resolve().parents[2]


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


reference = read(root / "benchmark/fixtures/expected.json")
cases = reference["cases"]
case_ids = ("R19-01", "R19-02", "R19-03", "R19-04", "R19-05")


class Ollama(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.requests.append(request["messages"])
        if not self.server.script:
            return self.send_error(400, "Unexpected model call")
        reply = self.server.script.pop(0)
        if callable(reply):
            reply = reply(request["messages"])
        data = json.dumps({"model": request["model"], "done": True,
                           "message": {"role": "assistant", "content": json.dumps(reply)}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def run(work, args, script, code):
    with ThreadingHTTPServer(("127.0.0.1", 0), Ollama) as server:
        server.requests, server.script = [], script
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            proc = subprocess.run([app, *args, "--url", f"http://127.0.0.1:{server.server_port}",
                                   "--model", "r19-http-mock", "--skills-dir", root / "skills",
                                   "--output", "result.json"], cwd=work, capture_output=True, timeout=30)
        finally:
            server.shutdown()
            thread.join()
        assert proc.returncode == code, (proc.returncode, proc.stderr, proc.stdout[-600:])
        assert not server.script, "Missing Ollama request"
        return read(work / "result.json"), server.requests


def partial_report(messages):
    # Script the model from the actual Solver observation, without reading expected.json.
    observation = next(m["content"] for m in messages if m["content"].startswith("Observation: {"))
    proposal = json.loads(observation.removeprefix("Observation: "))
    missing = proposal["unscheduled_tasks"][0]["missing_minutes"]
    total = proposal["tasks"][0]["remaining_minutes"]
    return {"final_answer": f"SHORT: scheduled {total-missing}/{total} minutes; missing {missing} minutes."}


def same(left, right):
    # Python equality alone treats False as 0 and integer timestamps as equal to floats.
    return json.dumps(left, sort_keys=True) == json.dumps(right, sort_keys=True)


def check_preview(key, data, out):
    expected = cases[key]["expected"]
    steps = out["events"]
    p = json.loads(steps[0]["tool_result"]["message"])
    before, after = data["current_schedule"], p["proposed_schedule"]
    start, end = data["now_utc_seconds"], data["planning_end_utc_seconds"]
    assert same(p["schema_version"], 1) and p["operation"] == data["command"]["operation"]
    assert p["time_format"] == data["time_format"] and p["display_timezone"] == data["display_timezone"]
    assert same(p["planning_window"], {"start_utc_seconds": start, "end_utc_seconds": end})
    assert p["preview_only"] is True and p["requires_confirmation"] is True and p["committed"] is False
    assert p["status"] == expected.get("status", "Scheduled"), p["status"]
    tasks = {t["task_id"]: t for t in data["tasks"]}
    fields = ("task_id", "remaining_minutes", "official_deadline_utc_seconds")
    assert len(p["tasks"]) == len(tasks)
    assert same({t["task_id"]: t for t in p["tasks"]},
                {k: {f: t[f] for f in fields} for k, t in tasks.items()})
    if key == "R19-03":
        cycle = expected["cycle"]
        assert all(b in tasks[a]["dependencies"] for a, b in zip(cycle, cycle[1:]))
        assert p["error"]["code"] == expected["error_code"] and same(after, before)
        assert len(after["study_sessions"]) == expected["new_sessions"]
        assert any("cycle" in r.lower() and "depend" in r.lower() for r in p["reasons"])
        assert "checked_schedule" not in steps[0]
        assert out["answer"] in ("Dependency cycle A -> B -> A.", "Dependency cycle B -> A -> B.")
        return "Infeasible / NoValidSchedule, dependency cycle, 0 sessions"

    assert p["error"] is None and same(steps[1]["checked_schedule"], after)
    assert steps[1]["tool_result"]["message"] == "No schedule conflicts found. Burnout score: 0/100"
    assert same(after["fixed_events"], before["fixed_events"])
    original = {s["id"]: s for s in before["study_sessions"]}
    rows = after["study_sessions"]
    assert isinstance(rows, list) and all(isinstance(s["id"], str) and s["id"].strip() for s in rows)
    by_id = {s["id"]: s for s in rows}
    assert len(by_id) == len(rows) and all(same(by_id[k], v) for k, v in original.items())
    assert set(original) == set(expected.get("preserve_session_ids", []))
    assert same({k: t["official_deadline_utc_seconds"] for k, t in tasks.items()},
                expected["deadline_utc_seconds"])
    slots = sorted((s["start_utc_seconds"], s["end_utc_seconds"]) for s in rows + after["fixed_events"])
    assert all(a < b for a, b in slots) and all(b <= c for (_, b), (c, _) in zip(slots, slots[1:]))
    totals = {}
    window = reference["study_window"]
    for sid in by_id.keys() - original.keys():
        s = by_id[sid]
        task, a, b = s["task_id"], s["start_utc_seconds"], s["end_utc_seconds"]
        assert type(a) is int and type(b) is int and s["status"] == "Planned" and s["is_locked"] is False
        assert start <= a < b <= min(end, expected["deadline_utc_seconds"][task])
        local = (a + 60 * window["utc_offset_minutes"]) % 86400
        assert 60 * window["start_minutes"] <= local and local + b - a <= 60 * window["end_minutes"]
        totals[task] = totals.get(task, 0) + b - a
    planned = expected["planned_minutes" if key == "R19-04" else "new_planned_minutes"]
    assert totals == {k: 60 * v for k, v in planned.items()}, totals
    if key == "R19-04":
        missing, = p["unscheduled_tasks"]
        deficit = expected["missing_minutes"]["SHORT"]
        total = tasks["SHORT"]["remaining_minutes"]
        assert missing["task_id"] == "SHORT" and same(missing["missing_minutes"], deficit)
        assert missing["official_deadline_utc_seconds"] == expected["deadline_utc_seconds"]["SHORT"]
        assert total == planned["SHORT"] + deficit
        assert out["answer"] == f"SHORT: scheduled {planned['SHORT']}/{total} minutes; missing {deficit} minutes."
        return p["status"] + " | " + out["answer"]
    assert p["operation"] == expected["operation"] and p["unscheduled_tasks"] == []
    missed = original[data["command"]["missed_session_id"]]
    assert missed["status"] == "Missed" and missed["task_id"] == "T1" and original["locked"]["is_locked"] is True
    assert out["answer"] == f"Recovered T1: {planned['T1']} minutes. Preview only, awaiting confirmation."
    return f"Scheduled | T1 +{totals['T1']//60} min in {len(rows)-len(original)} sessions, originals preserved"


def prepare(work, key):
    spec = cases[key]
    if key == "R19-02":
        text = (root / spec["input"]).read_text(encoding="utf-8").strip()
        request = dict(spec["request_fields_without_text"], text=text)
        path = work / "request.json"
        path.write_text(json.dumps(request), encoding="utf-8")
        return request, ["--schedule", "--request", path]
    data = read(root / spec["input"])
    subprocess.run([helper, "seed", root, key], cwd=work, check=True)
    schedule = work / "schedule.json"
    schedule.write_text(json.dumps(data["current_schedule"]), encoding="utf-8")
    args = ["--agent", "--goal", spec["instruction"], "--max-steps", str(spec["max_steps"]),
            "--db", "tasks.db", "--schedule", schedule, "--now-utc-seconds", str(data["now_utc_seconds"]),
            "--planning-end-utc-seconds", str(data["planning_end_utc_seconds"])]
    return data, args


def domain(work, key):
    spec = cases[key]
    data, args = prepare(work, key)
    db = (work / "tasks.db").read_bytes()
    schedule = work / "schedule.json"
    calls = [{"tool_name": "schedule_solver", "arguments": data["command"]}]
    if key != "R19-03":
        calls.append({"tool_name": "conflict_checker", "arguments": {}})
    if key == "R19-01":
        calls.append({"tool_name": "ics_exporter", "arguments": {"source": "proposal"}})
    final = {
        "R19-01": {"final_answer": "Scheduled A before B, 60 minutes each. No conflicts. Exported study.ics, preview only."},
        "R19-03": {"final_answer": "Dependency cycle A -> B -> A."},
        "R19-04": partial_report,
        "R19-05": {"final_answer": "Recovered T1: 60 minutes. Preview only, awaiting confirmation."},
    }[key]
    out, requests = run(work, args, calls + [final], 0)
    events = out["events"]
    assert out["status"] == "completed" and out["success"] is True and out["answer"]
    assert len(requests) == len(events) == out["steps"] == spec["max_steps"]
    assert requests[0][1]["content"] == spec["instruction"]
    assert out["tool_calls"] == len(spec["calls"]) == len(calls)
    for i, name in enumerate(spec["calls"]):
        step = events[i]
        success = spec.get("expected", {}).get("tool_success", True) if i == 0 else True
        assert step["decision"]["tool_name"] == name and step["tool_result"]["success"] is success
        prefix = "Observation: " if success else "Observation: Loi Tool: "
        assert requests[i+1][-1]["content"] == prefix + step["tool_result"]["message"]
        assert json.loads(step["decision"]["arguments"]) == calls[i]["arguments"]
        assert not step["error_message"] and step["terminal_status"] is None
    assert events[-1]["terminal_status"] == "completed" and events[-1]["decision"]["final_answer"] == out["answer"]
    assert not events[-1]["error_message"] and events[-1]["tool_result"] is None
    assert same(read(schedule), data["current_schedule"]) and (work / "tasks.db").read_bytes() == db
    files = {"schedule.json", "tasks.db", "result.json"}
    if key == "R19-01":
        files.add("study.ics")
        assert out["answer"] == final["final_answer"]
    assert {p.name for p in work.iterdir()} == files
    subprocess.run([helper, "verify", root, key], cwd=work, check=True)
    actual = "Solver -> Checker -> ICS" if key == "R19-01" else check_preview(key, data, out)
    print(f"{key} PASS | exit 0 | {out['steps']} steps | {actual}")


def ambiguous(work):
    spec = cases["R19-02"]
    expected = spec["expected"]
    request, args = prepare(work, "R19-02")
    text = request["text"]
    path = work / "request.json"
    item = dict(kind="submission", course="OOP", title="Report", date_text=text, location=None, evidence=text)
    out, requests = run(work, args, [{"items": [item]}], expected["exit_code"])
    assert len(requests) == 1 and text in requests[0][1]["content"]
    assert out["success"] is False and out["committed"] is False
    for key in ("status", "tasks", "events", "committed"):
        assert out[key] == expected[key], (key, out[key])
    pending, = out["confirmations"]
    assert pending["status"] == "pending" and expected["required_field"] in pending["required_fields"]
    assert pending["questions"] and all(q.strip() for q in pending["questions"])
    assert out["schedule_input"] == request["current_schedule"] and read(path) == request
    assert set(work.iterdir()) == {path, work / "result.json"}
    print("R19-02 PASS | exit 3 | needs_confirmation: year | no tools, DB or ICS")


def collect_live():
    if not all(os.getenv("EDUSCHEDULE_API_" + k) for k in ("BASE_URL", "PASSWORD")):
        raise SystemExit("Missing Kaggle environment")
    output = root / "output"
    output.mkdir(exist_ok=True)
    batch = Path(tempfile.mkdtemp(prefix="r19-live-", dir=output))
    print("Live evidence only:", batch, flush=True)
    summary = {}
    for key in case_ids:
        work = batch / key
        work.mkdir()
        data, args = prepare(work, key)
        db = work / "tasks.db"
        before = hashlib.sha256(db.read_bytes()).hexdigest() if db.exists() else None
        proc = subprocess.run([app, *args, "--kaggle", "--model", "qwen3.8:27b",
                               "--skills-dir", root / "skills", "--output", "result.json"],
                              cwd=work, stdout=subprocess.DEVNULL)
        path = work / "result.json"
        out = read(path) if path.exists() else {}
        after = hashlib.sha256(db.read_bytes()).hexdigest() if db.exists() else None
        summary[key] = dict(exit_code=proc.returncode, status=out.get("status"), db_before=before,
                            db_after=after, ics=(work / "study.ics").exists(),
                            input_unchanged=(read(work / "schedule.json") == data["current_schedule"]
                                             if before else read(work / "request.json") == data))
        (batch / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
        print(key, proc.returncode, out.get("status"), flush=True)
        if not out or out.get("status") == "llm_error" or "llm_error" in out.get("extraction_error", {}):
            raise SystemExit("Stopped at CLI/backend error. Inspect result.json before evaluating.")


def auth_guards(work):
    # Invalid configurations must stop before any HTTP request.
    _, schedule = prepare(work, "R19-02")
    for branch in (["--agent", "--goal", "Kiểm tra"], schedule):
        for url, password, extra, reason in (
            ("https://localhost", "", [], "requires EDUSCHEDULE"),
            ("", "test-only", [], "requires EDUSCHEDULE"),
            ("http://localhost", "test-only", [], "HTTPS origin"),
            ("https://localhost", "test-only", ["--url", "http://localhost"], "Cannot combine"),
        ):
            env = dict(os.environ, EDUSCHEDULE_API_BASE_URL=url, EDUSCHEDULE_API_PASSWORD=password)
            p = subprocess.run([app, branch[0], "--kaggle", *branch[1:], "--model", "mock",
                                "--output", "guard.json", *extra], env=env, cwd=work,
                               timeout=10, capture_output=True)
            assert p.returncode == 1 and reason.encode() in p.stderr, (branch[0], reason)
            assert b"test-only" not in p.stdout + p.stderr
    print("R19 Kaggle configuration guards PASS | 8 checks")


if __name__ == "__main__":
    if sys.argv[3:] == ["--kaggle"]:
        sys.exit(collect_live())
    if sys.argv[3:]:
        raise SystemExit("Unexpected options")
    with tempfile.TemporaryDirectory(prefix="r19-auth-") as folder:
        auth_guards(Path(folder))
    for key in case_ids:
        with tempfile.TemporaryDirectory(prefix="r19-") as folder:
            if key == "R19-02":
                ambiguous(Path(folder))
            else:
                domain(Path(folder), key)
