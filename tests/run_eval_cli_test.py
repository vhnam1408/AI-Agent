"""Kiem thu CLI cua run_eval (hop nhat REM-502/REM-601 & R15):
- Kiem tra --help va bo 11 benchmark chinh thuc (10 ca chinh + BM-M05 VLM).
- Kiem tra --mode offline/mock qua ToolRegistry production + FunctionalEvaluator/VLMEvaluator.
- Kiem tra --mode ollama voi local mock HTTP /api/show + /api/chat (native tool calling).
- Kiem tra --mode ollama KHONG fallback sang mock khi endpoint khong ket noi duoc.
- Kiem tra day du R15 (BM-05..BM-08) replay, oracle, artifact study.ics, mixed batch.
- Kiem tra duong dan tieng Viet UTF-8 va exit code 0 / 1 / 2 / 3.
"""

import http.server
import json
import os
import socketserver
import subprocess
import sys
import tempfile
import threading
from pathlib import Path


def run_cli(
    exe: Path,
    args: list[str],
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(exe), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60,
        cwd=str(cwd) if cwd else None,
        env=env,
    )


def check(condition: bool, message: str) -> None:
    if not condition:
        print(f"[FAIL] {message}", file=sys.stderr)
        sys.exit(1)


class MockOllamaHandler(http.server.BaseHTTPRequestHandler):
    call_count = 0

    def log_message(self, fmt: str, *args) -> None:
        pass

    def do_POST(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length).decode("utf-8")) if length > 0 else {}

        if self.path == "/api/show":
            resp = {
                "model": body.get("model", "qwen4-35b-a3b"),
                "provider": "strata",
                "capabilities": ["completion", "tools"],
                "model_info": {"context_length": 32768},
            }
            payload = json.dumps(resp).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return

        if self.path == "/api/chat":
            messages = body.get("messages", [])
            has_tool_result = any(m.get("role") == "tool" for m in messages)
            if not has_tool_result:
                resp = {
                    "model": body.get("model", "qwen4-35b-a3b"),
                    "message": {
                        "role": "assistant",
                        "content": "",
                        "tool_calls": [
                            {
                                "id": "call_mock_calc_1",
                                "type": "function",
                                "function": {
                                    "name": "calculator",
                                    "arguments": {"expression": "(127 * 36) + (485 / 5)"},
                                },
                            }
                        ],
                    },
                    "done": True,
                    "prompt_eval_count": 40,
                    "eval_count": 15,
                }
            else:
                resp = {
                    "model": body.get("model", "qwen4-35b-a3b"),
                    "message": {
                        "role": "assistant",
                        "content": "Ket qua la 4669.",
                    },
                    "done": True,
                    "prompt_eval_count": 60,
                    "eval_count": 10,
                }
            payload = json.dumps(resp).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return

        self.send_response(404)
        self.end_headers()


def main() -> int:
    if len(sys.argv) != 3:
        print("Usage: run_eval_cli_test.py <path_to_run_eval> <path_to_tasks_json>", file=sys.stderr)
        return 1

    exe = Path(sys.argv[1])
    tasks_json = Path(sys.argv[2])
    repo_root = tasks_json.resolve().parent.parent
    check(exe.is_file(), f"Khong tim thay binary run_eval: {exe}")
    check(tasks_json.is_file(), f"Khong tim thay tasks.json: {tasks_json}")

    # Xac minh bo benchmark chinh thuc co it nhat 10 ca chinh + BM-M05 (11 ca)
    tasks_doc = json.loads(tasks_json.read_text(encoding="utf-8"))
    task_list = tasks_doc.get("tasks", [])
    total_expected = len(task_list)
    check(total_expected >= 11, f"Bo benchmark chinh thuc phai co >= 11 task (10 ca chinh + BM-M05), hien co {total_expected}")
    diff_counts = {"easy": 0, "medium": 0, "hard": 0}
    for t in task_list:
        diff_counts[t["difficulty"]] = diff_counts.get(t["difficulty"], 0) + 1
    check(diff_counts["easy"] >= 4 and diff_counts["medium"] >= 5 and diff_counts["hard"] >= 2,
          f"Phan bo difficulty sai: {diff_counts}")

    clean_env = dict(os.environ)
    for key in (
        "EDUSCHEDULE_BACKEND",
        "EDUSCHEDULE_API_BASE_URL",
        "EDUSCHEDULE_API_USERNAME",
        "EDUSCHEDULE_API_PASSWORD",
        "EDUSCHEDULE_MODEL",
        "MODEL",
    ):
        clean_env.pop(key, None)

    with tempfile.TemporaryDirectory(prefix="eduschedule_run_eval_cli_") as tmp:
        tmp_dir = Path(tmp)

        # 1. --help -> exit 0
        res = run_cli(exe, ["--help"], cwd=repo_root, env=clean_env)
        check(res.returncode == 0, f"--help phai tra exit 0, nhan {res.returncode}")
        for flag in ("--tasks", "--output", "--mode", "--model", "--url", "--tool-mode"):
            check(flag in res.stdout, f"--help thieu mo ta co {flag}")

        # 2. Chay offline tren toan bo 11 ca tasks.json -> exit 0, xuat trajectory + eval_summary.json
        ok_out = tmp_dir / "ok_run"
        res = run_cli(
            exe,
            [
                "--mode", "offline",
                "--model", "test-offline-model",
                "--tasks", str(tasks_json),
                "--output", str(ok_out),
            ],
            cwd=repo_root,
            env=clean_env,
        )
        check(res.returncode == 0, f"Offline dat het phai tra exit 0, nhan {res.returncode}:\n{res.stdout}\n{res.stderr}")
        check(f"[1/{total_expected}] [PASS] {task_list[0]['id']}" in res.stdout, "Thieu dong tien do ca 1")
        check(f"[{total_expected}/{total_expected}] [PASS] {task_list[-1]['id']}" in res.stdout, "Thieu dong tien do ca cuoi")

        summary_path = ok_out / "eval_summary.json"
        check(summary_path.is_file(), "Thieu eval_summary.json")
        summary = json.loads(summary_path.read_text(encoding="utf-8"))
        check(summary["model"] == "test-offline-model", "Sai model trong eval_summary.json")
        check(summary["total_tasks"] == total_expected and summary["passed_tasks"] == total_expected,
              f"Sai tong ket: {summary['passed_tasks']}/{summary['total_tasks']}")
        check(summary["total_tokens"] is None, "total_tokens gia lap phai la null")
        for item in summary["results"]:
            check(item["trajectory_saved"] is True and item["trajectory_error"] == "", "Sai trang thai luu trajectory")
            traj_path = ok_out / f"trajectory_{item['task_id']}.json"
            check(traj_path.is_file(), f"Thieu file {traj_path.name}")
            traj_data = json.loads(traj_path.read_text(encoding="utf-8"))
            check(traj_data["task_id"] == item["task_id"], "Sai task_id trong file trajectory")
            check(traj_data["stop_reason"] == "completed", "Thieu stop_reason trong trajectory")

        # BUG-02 & BUG-03 regression: xac minh deadline chinh thuc cua BM-H01 va BM-H02 khong bi doi gio
        h01_traj = json.loads((ok_out / "trajectory_BM-H01.json").read_text(encoding="utf-8"))
        h01_solver = json.loads(h01_traj["steps"][0]["tool_result"])
        h01_deadlines = {t["task_id"]: t["official_deadline_utc_seconds"] for t in h01_solver["tasks"]}
        check(h01_deadlines.get("T_UML") == 1797224400,
              f"BUG-02: T_UML deadline phai la 1797224400 (12:00+07:00), nhan {h01_deadlines.get('T_UML')}")
        check(h01_deadlines.get("T_CODE") == 1797238800,
              f"BUG-02: T_CODE deadline phai la 1797238800 (16:00+07:00), nhan {h01_deadlines.get('T_CODE')}")

        h02_traj = json.loads((ok_out / "trajectory_BM-H02.json").read_text(encoding="utf-8"))
        h02_solver = json.loads(h02_traj["steps"][0]["tool_result"])
        h02_deadlines = {t["task_id"]: t["official_deadline_utc_seconds"] for t in h02_solver["tasks"]}
        check(h02_deadlines.get("T_PREP") == 1797238800,
              f"BUG-03: T_PREP deadline phai la 1797238800 (16:00+07:00), nhan {h02_deadlines.get('T_PREP')}")
        check(h02_deadlines.get("T_SUBMIT") == 1797242400,
              f"BUG-03: T_SUBMIT deadline phai la 1797242400 (17:00+07:00), nhan {h02_deadlines.get('T_SUBMIT')}")

        # 3. Chay --mode ollama qua HTTP server cuc bo co /api/show + /api/chat (native tool calling)
        with socketserver.TCPServer(("127.0.0.1", 0), MockOllamaHandler) as httpd:
            port = httpd.server_address[1]
            thread = threading.Thread(target=httpd.serve_forever, daemon=True)
            thread.start()
            try:
                live_out = tmp_dir / "ollama_http_ok"
                res = run_cli(
                    exe,
                    [
                        "--mode", "ollama",
                        "--model", "qwen4-35b-a3b",
                        "--url", f"http://127.0.0.1:{port}",
                        "--tool-mode", "auto",
                        "--task-id", "BM-S01",
                        "--tasks", str(tasks_json),
                        "--output", str(live_out),
                    ],
                    cwd=repo_root,
                    env=clean_env,
                )
                check(res.returncode == 0,
                      f"--mode ollama qua HTTP server hop le phai PASS, nhan {res.returncode}:\n{res.stdout}\n{res.stderr}")
                live_summary = json.loads((live_out / "eval_summary.json").read_text(encoding="utf-8"))
                check(live_summary["passed_tasks"] == 1 and live_summary["total_tasks"] == 1,
                      "Live HTTP mock task BM-S01 phai PASS")
                check(live_summary["total_tokens"] == 125,
                      f"Token usage tu API phai duoc cong dung (expected 125, got {live_summary['total_tokens']})")
            finally:
                httpd.shutdown()

        # 4. --mode ollama voi endpoint dong -> PHAI FAIL (exit 2), tuyet doi khong fallback sang mock
        closed_out = tmp_dir / "ollama_closed"
        res = run_cli(
            exe,
            [
                "--mode", "ollama",
                "--model", "qwen4-35b-a3b",
                "--url", "http://127.0.0.1:1",
                "--timeout-ms", "2000",
                "--task-id", "BM-S01",
                "--tasks", str(tasks_json),
                "--output", str(closed_out),
            ],
            cwd=repo_root,
            env=clean_env,
        )
        check(res.returncode == 2, f"--mode ollama endpoint dong phai tra exit 2 (khong fallback mock), nhan {res.returncode}")
        closed_summary = json.loads((closed_out / "eval_summary.json").read_text(encoding="utf-8"))
        check(closed_summary["passed_tasks"] == 0, "Khong duoc PASS khi endpoint dong")

        # 5. Loi dau vao -> exit 1
        res = run_cli(exe, ["--unknown-flag", "1"], cwd=repo_root, env=clean_env)
        check(res.returncode == 1, f"Co khong hop le phai tra exit 1, nhan {res.returncode}")

        res = run_cli(exe, ["--mode", "badmode"], cwd=repo_root, env=clean_env)
        check(res.returncode == 1, f"--mode sai phai tra exit 1, nhan {res.returncode}")

        bad_tasks = tmp_dir / "bad_tasks.json"
        bad_tasks.write_text(
            json.dumps({
                "tasks": [{
                    "id": "BAD-1",
                    "difficulty": "easy",
                    "description": "d",
                    "instruction": "i",
                    "eval_type": "keyword",
                    "expected_keywords": ["a"],
                    "max_steps": 0,
                }]
            }),
            encoding="utf-8",
        )
        res = run_cli(exe, ["--tasks", str(bad_tasks), "--output", str(tmp_dir / "bad_out")], cwd=repo_root, env=clean_env)
        check(res.returncode == 1, f"Schema sai phai tra exit 1, nhan {res.returncode}")

        # 6. Co ca truot (FunctionalEvaluator phat hien dap an sai) -> exit 2, van ghi eval_summary.json
        fail_tasks = tmp_dir / "fail_tasks.json"
        fail_tasks.write_text(
            json.dumps({
                "tasks": [{
                    "id": "FAIL-FUNC-1",
                    "difficulty": "easy",
                    "description": "Ca functional co tinh sai gia tri so",
                    "instruction": "Tinh 2 + 2",
                    "eval_type": "functional",
                    "expected_keywords": [],
                    "max_steps": 3,
                    "functional": {
                        "required_tools": ["calculator"],
                        "expected_numeric_value": 4
                    },
                    "fake_script": [
                        '{"tool_name":"calculator","arguments":{"expression":"2 + 2"}}',
                        '{"final_answer":"Ket qua la 999"}'
                    ],
                }]
            }),
            encoding="utf-8",
        )
        fail_out = tmp_dir / "fail_out"
        res = run_cli(exe, ["--tasks", str(fail_tasks), "--output", str(fail_out)], cwd=repo_root, env=clean_env)
        check(res.returncode == 2, f"Co ca truot phai tra exit 2, nhan {res.returncode}: {res.stderr}")
        check("[1/1] [FAIL] FAIL-FUNC-1" in res.stdout, "Thieu dong tien do ca truot")
        fail_summary = json.loads((fail_out / "eval_summary.json").read_text(encoding="utf-8"))
        check(fail_summary["passed_tasks"] == 0 and fail_summary["total_tasks"] == 1, "Sai tong ket ca truot")

        # 7. Loi ghi file (--output tro vao file thuong) -> exit 3
        blocker = tmp_dir / "blocked_output"
        blocker.write_text("file-not-dir", encoding="utf-8")
        res = run_cli(exe, ["--tasks", str(tasks_json), "--output", str(blocker)], cwd=repo_root, env=clean_env)
        check(res.returncode == 3, f"Loi ghi output phai tra exit 3, nhan {res.returncode}: {res.stderr}")
        check("blocked_output" in res.stderr, "Thong bao loi ghi file phai chua duong dan output")

        # 8. Duong dan tieng Viet co dau & khoang trang tren Windows (DEF-007 + ICS UTF-8)
        vn_out = tmp_dir / "thu muc tieng Viet co dau — kết quả"
        res = run_cli(
            exe,
            ["--mode", "offline", "--tasks", str(tasks_json), "--task-id", "BM-M05", "--output", str(vn_out)],
            cwd=repo_root,
            env=clean_env,
        )
        check(res.returncode == 0, f"run_eval voi duong dan tieng Viet & BM-M05 VLM phai exit 0, nhan {res.returncode}: {res.stderr}")
        vn_summary = json.loads((vn_out / "eval_summary.json").read_text(encoding="utf-8"))
        check(vn_summary["passed_tasks"] == 1 and vn_summary["total_tasks"] == 1, "BM-M05 VLM offline phai PASS")

        vn_ics_out = tmp_dir / "thư mục lịch tiếng Việt — BM-M04"
        res = run_cli(
            exe,
            ["--mode", "offline", "--tasks", str(tasks_json), "--task-id", "BM-M04", "--output", str(vn_ics_out)],
            cwd=repo_root,
            env=clean_env,
        )
        check(res.returncode == 0, f"run_eval BM-M04 (ICSExporter) trong thu muc tieng Viet phai exit 0, nhan {res.returncode}: {res.stderr}")
        check((vn_ics_out / "workspaces" / "BM-M04" / "study_plan.ics").is_file(),
              "study_plan.ics phai duoc xuat thanh cong trong thu muc tieng Viet UTF-8")

        # 9. R15 regression: BM-05..BM-08 batch, checker evidence, study.ics artifact & replay checks
        r15 = repo_root / "benchmark/fixtures/r15.json"
        bm_out = tmp_dir / "bm05"
        res = run_cli(exe, ["--tasks", str(r15), "--task", "BM-05", "--output", str(bm_out)], cwd=repo_root, env=clean_env)
        check(res.returncode == 0 and "[1/1] [PASS] BM-05" in res.stdout, res.stdout + res.stderr)
        steps = json.loads((bm_out / "trajectory_BM-05.json").read_text(encoding="utf-8"))["steps"]
        check(len(steps) == 4 and [s["action"]["tool"] for s in steps[:3]] ==
              ["read_file", "schedule_solver", "conflict_checker"], "Wrong BM-05 tools")
        check(steps[2]["checked_schedule"] == json.loads(steps[1]["tool_result"])["proposed_schedule"]
              and "checked_schedule" not in steps[1], "Missing checker-side evidence")

        batch = tmp_dir / "r15"
        res = run_cli(exe, ["--tasks", str(r15), "--output", str(batch)], cwd=repo_root, env=clean_env)
        check(res.returncode == 0 and "Passed 4/4" in res.stdout, res.stdout + res.stderr)
        calendar, = batch.glob("BM-06-*/study.ics")
        trace = json.loads((batch / "trajectory_BM-06.json").read_text(encoding="utf-8"))
        check(calendar.read_bytes() == trace["steps"][1]["evidence"]["ics"].encode(), "Wrong artifact")
        exported = trace["steps"][1]
        check(exported["tool_result"].endswith(" to study.ics") and
              exported["evidence"]["export_message"].endswith(str(calendar)),
              "Workspace path leaked or exporter evidence lost")
        check(trace["steps"][-1]["tool_success"] is False, "Final answer was counted as a successful tool")
        check(not list(batch.rglob("memory.db")), "Leaked memory database")

        def replay(task_id, change, before_tools=False, *, raw=False, passes=False, exported=False):
            task = next(t for t in json.loads(r15.read_text(encoding="utf-8"))["tasks"] if t["id"] == task_id)
            script = task["fake_script"] if raw else list(map(json.loads, task["fake_script"]))
            change(script)
            task["fake_script"] = script if raw else list(map(json.dumps, script))
            case = tmp_dir / "replay.json"
            case.write_text(json.dumps({"tasks": [task]}), encoding="utf-8")
            target = Path(tempfile.mkdtemp(dir=tmp_dir))
            result = run_cli(exe, ["--tasks", str(case), "--output", str(target)], cwd=repo_root, env=clean_env)
            check(result.returncode == (0 if passes else 2), f"Unexpected result: {task_id} {result.stdout} {result.stderr}")
            trace_data = json.loads((target / f"trajectory_{task_id}.json").read_text(encoding="utf-8"))
            if before_tools:
                check(not trace_data["steps"], "Tools executed before verification")
                if task_id == "BM-08":
                    proof = json.loads((target / "vision_BM-08.json").read_text(encoding="utf-8"))
                    check("extraction_error" in proof or ("questions" in proof and "items" in proof["extraction"]),
                          "Missing pre-tool Vision evidence")
                    check("raw_model_content" not in proof and "source" not in proof, "Unexpected raw Vision payload")
            if task_id == "BM-06":
                check(len(list(target.rglob("*.ics"))) == int(exported), "Unexpected export count")
            return trace_data

        reject = replay

        def fenced(script):
            script[0] = "```json\r\n" + script[0] + "\r\n```"

        for task_id in ("BM-07", "BM-08"):
            replay(task_id, fenced, raw=True, passes=True)
            reject(task_id, lambda s: s.__setitem__(0, "Explanation:\n" + s[0]), task_id == "BM-08", raw=True)
        for bad in ("plain text", "[]", '{"tool_name":"memory_search","arguments":{"query":"CS202-UML","limit":1,"limit":1}}'):
            failed = reject("BM-07", lambda s: s.__setitem__(0, bad), raw=True)
            step, = failed["steps"]
            check(step["terminal_status"] == "invalid_decision" and not step["action"]["tool"]
                  and step["tool_success"] is False, "Invalid decision counted as a tool")
        reject("BM-06", lambda s: s[-1].update(final_answer='{"file":"other/study.ics","events":2}'), exported=True)
        reject("BM-06", lambda s: s[-1].update(final_answer='{"file":"study.ics","events":1}'), exported=True)
        reject("BM-07", lambda s: s[0].update(extra=True))
        reject("BM-07", lambda s: s[0]["arguments"].update(limit=True))
        reject("BM-07", lambda s: s[1]["arguments"].update(expression=123))
        reject("BM-07", lambda s: s[-1].update(final_answer='{"memory_id":"uml-02","compensation_factor":1.25,"adjusted_minutes":"113"}'))
        replay("BM-08", lambda s: s[0]["items"].reverse(), passes=True)
        reject("BM-08", lambda s: s[0]["items"].pop(0), True)
        reject("BM-08", lambda s: s[0]["items"][1].update(kind="other"), True)
        reject("BM-08", lambda s: s[0]["items"][1].update(date_text="10/12/2026 09:00"), True)
        reject("BM-08", lambda s: s[0]["items"][1].update(location=203), True)
        reject("BM-08", lambda s: s[0].update(extra=True), True)

        reject("BM-06", lambda s: s.insert(0, s.pop(1)))
        reject("BM-06", lambda s: s[1]["arguments"].update(events=[]))
        reject("BM-07", lambda s: s[0]["arguments"].update(query="missing"))
        reject("BM-07", lambda s: s[1]["arguments"].update(expression="compensation_factor(100,90)"))
        reject("BM-07", lambda s: s[2]["arguments"].update(expression="113"))
        reject("BM-08", lambda s: s[0]["items"][1].update(location="E204"), True)
        reject("BM-08", lambda s: s[0]["items"][1].update(evidence="OOP E203"), True)
        reject("BM-08", lambda s: s[0]["items"][1].update(evidence="10/12/2026 09:00 08:00 OOP E203"), True)
        reject("BM-08", lambda s: s[0]["items"][0].update(date_text=None), True)
        reject("BM-08", lambda s: s.insert(1, s.pop(2)))

        # Failed reread invalidates the last successful preview.
        task = next(t for t in json.loads(r15.read_text(encoding="utf-8"))["tasks"] if t["id"] == "BM-05")
        script = task["fake_script"]
        script.insert(2, '{"tool_name":"read_file","arguments":{"path":"wrong.json"}}')
        task["max_steps"] = len(script)
        stale = tmp_dir / "stale.json"
        stale.write_text(json.dumps({"tasks": [task]}), encoding="utf-8")
        stale_out = tmp_dir / "stale"
        res = run_cli(exe, ["--tasks", str(stale), "--output", str(stale_out)], cwd=repo_root, env=clean_env)
        steps = json.loads((stale_out / "trajectory_BM-05.json").read_text(encoding="utf-8"))["steps"]
        check(res.returncode == 2 and [s["tool_success"] for s in steps[:3]] == [True, True, False]
              and "Unknown tool: conflict_checker" in steps[3]["error_message"]
              and "checked_schedule" not in steps[3],
              "Checker reused a stale proposal")

        # 10. Mixed batch: keyword/functional dispatch, R15 BM-05 oracle, llm_error, NO-ORACLE, invalid eval_type
        sample_kw = {
            "id": "KW-SAMPLE",
            "difficulty": "easy",
            "description": "Keyword sample",
            "instruction": "Reply ok",
            "eval_type": "keyword",
            "expected_keywords": ["ok-token"],
            "eval_script": "",
            "max_steps": 2,
            "fake_script": ['{"final_answer":"ok-token"}'],
        }
        functional_bm05 = dict(sample_kw, id="BM-05", eval_type="functional",
                               expected_keywords=[], fake_script=['{"final_answer":"Done"}'])
        failed_llm = dict(sample_kw, id="LLM-ERROR", expected_keywords=["fake_script"],
                          fake_script=['{"tool_name":"calculator","arguments":{"expression":"1+1"}}'])
        unknown_oracle = dict(functional_bm05, id="NO-ORACLE", eval_script="exit 1")
        mixed = tmp_dir / "mixed.json"
        out = tmp_dir / "mixed"
        mixed.write_text(json.dumps({"tasks": [functional_bm05, sample_kw, failed_llm, unknown_oracle]}), encoding="utf-8")
        res = run_cli(exe, ["--tasks", str(mixed), "--output", str(out)], cwd=repo_root, env=clean_env)
        check(res.returncode == 2, f"Mixed batch: {res.stdout} {res.stderr}")
        rows = json.loads((out / "eval_summary.json").read_text(encoding="utf-8"))["results"]
        check([r["passed"] for r in rows] == [False, True, False, False], f"Wrong evaluator dispatch: {rows}")
        check("three calls" in rows[0]["failure_reason"], f"BM-05 must run its oracle: {rows[0]}")
        check(rows[2]["status"] == "llm_error" and rows[2]["score"] == 0
              and "fake_script" in rows[2]["failure_reason"], f"Error text matched a keyword: {rows[2]}")
        check("No functional oracle" in rows[3]["failure_reason"], f"Unsupported functional task passed: {rows[3]}")

        mixed.write_text(json.dumps({"tasks": [sample_kw, dict(functional_bm05, eval_type="invalid")]}),
                         encoding="utf-8")
        target = tmp_dir / "invalid"
        res = run_cli(exe, ["--tasks", str(mixed), "--output", str(target)], cwd=repo_root, env=clean_env)
        check(res.returncode == 1 and "invalid" in res.stderr and not target.exists(),
              f"Expected rejection before running batch: invalid {res.stderr}")

    print("[PASS] Tat ca ca kiem thu CLI run_eval (11 ca offline, VLM, UTF-8, live HTTP ollama, no-fallback, R15 BM-05..08, exit 0/1/2/3) da vuot qua.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
