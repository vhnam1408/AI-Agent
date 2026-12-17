"""R13 verifier: chay 2 benchmark Hard (BM-H01 Recovery, BM-H02 Infeasible) bang ai_agent --schedule,
cham oracle nghiep vu/rang buoc, xuat Trajectory JSON chuan va kiem tra tai lap (repeatability)."""
import argparse
import json
import os
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

if not __debug__:
    raise SystemExit("R13 verifier requires assertions: do not use -O/PYTHONOPTIMIZE")

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parents[1]
FIXTURES = [
    SCRIPT_DIR / "bm_h01_recovery.json",
    SCRIPT_DIR / "bm_h02_infeasible.json",
]


def overlaps(a_start: int, a_end: int, b_start: int, b_end: int) -> bool:
    return a_start < b_end and b_start < a_end


def check_oracle(fixture: dict, result: dict) -> tuple[bool, list[str]]:
    """Oracle nghiep vu doc lap kiem tra lich, rang buoc cung, dependency va quyet dinh tool."""
    errors: list[str] = []
    exp = fixture["expected_outcome"]
    bid = fixture["benchmark_id"]

    def expect(cond: bool, msg: str) -> None:
        if not cond:
            errors.append(msg)

    expect(result.get("status") == exp["cli_status"], f"cli status != {exp['cli_status']}: {result.get('status')}")
    expect(result.get("committed") is exp["committed"], "committed flag mismatch")
    expect(result.get("schedule_valid") is exp["schedule_valid"], f"schedule_valid != {exp['schedule_valid']}")

    events = result.get("events", [])
    called_tools = [
        (e.get("decision") or {}).get("tool_name")
        for e in events
        if (e.get("decision") or {}).get("tool_name") and e.get("tool_result") is not None
    ]
    expect(called_tools == exp["required_tools"], f"tool sequence {called_tools} != {exp['required_tools']}")

    solver = result.get("solver") or {}
    expect(solver.get("operation") == exp["solver_operation"], f"solver.operation != {exp['solver_operation']}")
    expect(solver.get("status") == exp["solver_status"], f"solver.status != {exp['solver_status']}")

    proposed = solver.get("proposed_schedule") or {}
    cur_fixed = {f["id"]: f for f in fixture["current_schedule"]["fixed_events"]}
    prop_fixed = {f["id"]: f for f in proposed.get("fixed_events", [])}
    for fid in exp["preserved_fixed_event_ids"]:
        expect(prop_fixed.get(fid) == cur_fixed.get(fid), f"FixedEvent {fid} was modified or missing")

    cur_sessions = {s["id"]: s for s in fixture["current_schedule"]["study_sessions"]}
    prop_sessions = proposed.get("study_sessions", [])
    prop_by_id = {s["id"]: s for s in prop_sessions}
    new_sessions = [s for s in prop_sessions if s["id"] not in cur_sessions]

    if bid == "BM-H01":
        missed_id = exp["preserved_missed_session_id"]
        locked_id = exp["preserved_locked_session_id"]
        expect(prop_by_id.get(missed_id) == cur_sessions[missed_id], "Missed session history was altered")
        expect(prop_by_id.get(locked_id) == cur_sessions[locked_id], "Locked session was altered")
        expect(solver.get("unscheduled_tasks") == [], f"Unexpected unscheduled_tasks: {solver.get('unscheduled_tasks')}")

        total_new_min = 0
        occupied_fixed = list(cur_fixed.values())
        locked_sess = cur_sessions[locked_id]
        for s in new_sessions:
            expect(s["task_id"] == exp["target_task_id"], f"Recovered session wrong task_id: {s['task_id']}")
            expect(s["status"] == "Planned", f"Recovered session not Planned: {s['status']}")
            st, en = s["start_utc_seconds"], s["end_utc_seconds"]
            expect(st < en, f"Invalid slot {s['id']}")
            expect(st >= fixture["now_utc_seconds"], f"Session {s['id']} starts in past")
            expect(st >= exp["dependency_end_utc_seconds"], f"Session {s['id']} violates dependency T_UML end")
            expect(en <= exp["target_deadline_utc_seconds"], f"Session {s['id']} exceeds deadline")
            for f in occupied_fixed:
                expect(not overlaps(st, en, f["start_utc_seconds"], f["end_utc_seconds"]),
                       f"Session {s['id']} overlaps FixedEvent {f['id']}")
            expect(not overlaps(st, en, locked_sess["start_utc_seconds"], locked_sess["end_utc_seconds"]),
                   f"Session {s['id']} overlaps locked session {locked_id}")
            total_new_min += (en - st) // 60
        for i in range(len(new_sessions)):
            for j in range(i + 1, len(new_sessions)):
                a, b = new_sessions[i], new_sessions[j]
                expect(not overlaps(a["start_utc_seconds"], a["end_utc_seconds"],
                                    b["start_utc_seconds"], b["end_utc_seconds"]),
                       f"Recovered sessions overlap: {a['id']} vs {b['id']}")
        expect(total_new_min == exp["expected_recovered_minutes"],
               f"Recovered minutes {total_new_min} != {exp['expected_recovered_minutes']}")

    elif bid == "BM-H02":
        expect(len(new_sessions) == exp["expected_new_sessions"],
               f"Infeasible schedule fabricated {len(new_sessions)} session(s)")
        unscheduled = {u["task_id"]: u["missing_minutes"] for u in solver.get("unscheduled_tasks", [])}
        expect(unscheduled == exp["expected_unscheduled_missing_minutes"],
               f"unscheduled_tasks {unscheduled} != {exp['expected_unscheduled_missing_minutes']}")
        reasons = result.get("reasons") or []
        expect(len(reasons) > 0, "Missing infeasibility reasons")
        ans = result.get("answer", "")
        expect("Infeasible" in ans and "90" in ans and "120" in ans,
               f"Answer does not explain infeasibility/missing minutes: {ans}")

    return len(errors) == 0, errors


def build_trajectory(fixture: dict, result: dict, model: str, elapsed_ms: int) -> dict:
    """Chuyen StepEvent tu CLI sang Trajectory JSON chuan (muc VII.7.1) de ban giao cho An."""
    steps = []
    total_tokens = 0
    has_tokens = False
    for ev in result.get("events", []):
        dec = ev.get("decision") or {}
        is_tool = "tool_name" in dec
        tr = ev.get("tool_result") or {}
        mr = ev.get("model_response") or {}
        tok = mr.get("total_tokens")
        if isinstance(tok, int) and tok > 0:
            total_tokens += tok
            has_tokens = True
        steps.append({
            "step_id": ev.get("step_index", 0),
            "thought": ev.get("thought", ""),
            "action": {
                "type": "tool_call" if is_tool else "final_answer",
                "tool": dec.get("tool_name", "") if is_tool else "",
                "args": dec.get("arguments", "") if is_tool else dec.get("final_answer", ""),
            },
            "tool_result": tr.get("message", ""),
            "tool_success": bool(tr.get("success", True)) if is_tool else True,
            "tokens_used": tok if isinstance(tok, int) and tok > 0 else None,
            "latency_ms": ev.get("duration_ms", 0),
            "loop_warning": bool(ev.get("is_loop_warning", False)),
            "error_message": ev.get("error_message", ""),
            "terminal_status": ev.get("terminal_status"),
        })
    return {
        "task_id": fixture["benchmark_id"],
        "difficulty": fixture["difficulty"],
        "model": (result.get("extraction", {}).get("response_metadata") or {}).get("model_used") or model,
        "success": bool(result.get("success")),
        "total_tokens": total_tokens if has_tokens else None,
        "total_time_ms": elapsed_ms,
        "final_answer": result.get("answer", ""),
        "steps": steps,
    }


def start_mock_server() -> tuple[ThreadingHTTPServer, threading.Thread]:
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            user_msg = req["messages"][1]["content"]
            if user_msg.startswith("SOURCE_ID:"):
                lines = [ln.strip() for ln in user_msg.splitlines() if ln.strip().startswith("Môn ")]
                items = []
                for ln in lines:
                    course = ln.split(":", 1)[0].replace("Môn ", "").strip()
                    title = ln.split("Nộp ", 1)[1].split(" trước ", 1)[0].strip()
                    items.append({
                        "kind": "submission", "course": course, "title": title,
                        "date_text": ln, "location": "LMS", "evidence": ln,
                    })
                content = json.dumps({"items": items}, ensure_ascii=False)
            else:
                prev = sum(m["role"] == "assistant" for m in req["messages"])
                if prev == 0:
                    if '"operation":"recovery_preview"' in user_msg:
                        content = json.dumps({
                            "tool_name": "schedule_solver",
                            "arguments": {"operation": "recovery_preview", "missed_session_id": "S_CODE_MISSED"},
                        })
                    else:
                        content = json.dumps({"tool_name": "schedule_solver", "arguments": {"operation": "preview"}})
                elif prev == 1:
                    content = json.dumps({"tool_name": "conflict_checker", "arguments": {}})
                else:
                    content = json.dumps({"final_answer": "Da hoan tat goi cong cu lap lich va kiem tra rang buoc."})
            raw = json.dumps({
                "model": req["model"], "done": True,
                "message": {"role": "assistant", "content": content}, "eval_count": 20,
            }).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread


def main() -> int:
    parser = argparse.ArgumentParser(description="R13 Hard Benchmark Verifier (BM-H01 & BM-H02)")
    parser.add_argument("--app", default=str(REPO_ROOT / "build/current/product/ai_agent.exe"))
    parser.add_argument("--mode", choices=["mock", "live"], default="mock")
    parser.add_argument("--model", default="qwen3.8:27b")
    parser.add_argument("--runs", type=int, default=2, help="So lan chay moi benchmark de kiem tra tai lap")
    parser.add_argument("--output-dir", default=str(REPO_ROOT / "output/r13"))
    parser.add_argument("--timeout-ms", type=int, default=600000)
    args = parser.parse_args()

    out_dir = Path(args.output_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    server = thread = None
    mock_url = None
    if args.mode == "mock":
        server, thread = start_mock_server()
        mock_url = f"http://127.0.0.1:{server.server_port}"

    summary_items = []
    all_passed = True
    try:
        for fixture_path in FIXTURES:
            fixture = json.loads(fixture_path.read_text(encoding="utf-8"))
            bid = fixture["benchmark_id"]
            run_outcomes = []
            for run_idx in range(1, args.runs + 1):
                raw_out = out_dir / f"raw_{bid}_run{run_idx}.json"
                cmd = [
                    str(Path(args.app).resolve()), "--schedule",
                    "--model", args.model,
                    "--request", str(fixture_path),
                    "--skills-dir", str(REPO_ROOT / "skills"),
                    "--timeout-ms", str(args.timeout_ms),
                    "--output", str(raw_out),
                ]
                if mock_url:
                    cmd += ["--url", mock_url]
                env = os.environ.copy()
                if args.mode == "mock":
                    for k in ("EDUSCHEDULE_BACKEND", "EDUSCHEDULE_API_BASE_URL",
                              "EDUSCHEDULE_API_USERNAME", "EDUSCHEDULE_API_PASSWORD"):
                        env.pop(k, None)

                t0 = time.monotonic()
                proc = subprocess.run(cmd, capture_output=True, text=True, timeout=(args.timeout_ms // 1000) + 120, env=env)
                elapsed_ms = int((time.monotonic() - t0) * 1000)
                if not raw_out.is_file():
                    passed, errs = False, [f"Missing output JSON (exit={proc.returncode}): {proc.stderr.strip()}"]
                    traj = {"task_id": bid, "model": args.model, "success": False, "steps": []}
                else:
                    cli_data = json.loads(raw_out.read_text(encoding="utf-8"))
                    passed, errs = check_oracle(fixture, cli_data)
                    traj = build_trajectory(fixture, cli_data, args.model, elapsed_ms)

                traj_path = out_dir / (f"trajectory_{bid}.json" if run_idx == 1 else f"trajectory_{bid}_run{run_idx}.json")
                traj_path.write_text(json.dumps(traj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
                run_outcomes.append({
                    "run": run_idx, "passed": passed, "exit_code": proc.returncode,
                    "elapsed_ms": elapsed_ms, "errors": errs, "trajectory_file": traj_path.name,
                })
                status_lbl = "PASS" if passed else "FAIL"
                print(f"[{bid} | run {run_idx}/{args.runs}] {status_lbl} ({elapsed_ms} ms) errors={errs}", flush=True)

            repeatable = all(r["passed"] for r in run_outcomes)
            if not repeatable:
                all_passed = False
            summary_items.append({
                "task_id": bid, "difficulty": fixture["difficulty"], "category": fixture["category"],
                "passed": repeatable, "runs": run_outcomes,
            })
    finally:
        if server:
            server.shutdown()
            server.server_close()
            thread.join()

    passed_count = sum(1 for item in summary_items if item["passed"])
    summary = {
        "benchmark_group": "R13-Hard",
        "source": "real_cpp_cli_real_ollama_live" if args.mode == "live" else "real_cpp_cli_http_mock_offline",
        "model": args.model,
        "runs_per_task": args.runs,
        "total_tasks": len(summary_items),
        "passed_tasks": passed_count,
        "success_rate": (passed_count / len(summary_items) * 100.0) if summary_items else 0.0,
        "results": summary_items,
    }
    summary_path = out_dir / "r13_summary.json"
    summary_path.write_text(json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"R13 Summary ({args.mode}): {passed_count}/{len(summary_items)} PASS -> {summary_path}")
    return 0 if all_passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
