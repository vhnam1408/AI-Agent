"""Kiem thu CLI cua run_eval (R12): co dong lenh, tien do, JSON va ma thoat 0/1/2/3."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def run_cli(exe: Path, args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(exe), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=30,
    )


def check(condition: bool, message: str) -> None:
    if not condition:
        print(f"[FAIL] {message}", file=sys.stderr)
        sys.exit(1)


def main() -> int:
    if len(sys.argv) != 3:
        print("Usage: run_eval_cli_test.py <path_to_run_eval> <path_to_tasks_json>", file=sys.stderr)
        return 1

    exe = Path(sys.argv[1])
    tasks_json = Path(sys.argv[2])
    check(exe.is_file(), f"Khong tim thay binary run_eval: {exe}")
    check(tasks_json.is_file(), f"Khong tim thay tasks.json: {tasks_json}")

    with tempfile.TemporaryDirectory(prefix="eduschedule_run_eval_cli_") as tmp:
        tmp_dir = Path(tmp)

        # 1. --help -> exit 0
        res = run_cli(exe, ["--help"])
        check(res.returncode == 0, f"--help phai tra exit 0, nhan {res.returncode}")
        for flag in ("--tasks", "--output", "--mode", "--model", "--url"):
            check(flag in res.stdout, f"--help thieu mo ta co {flag}")

        # 2. Chay offline dat het -> exit 0, in tien do tung ca, xuat JSON hop le
        ok_out = tmp_dir / "ok_run"
        res = run_cli(
            exe,
            [
                "--mode", "offline",
                "--model", "test-offline-model",
                "--tasks", str(tasks_json),
                "--output", str(ok_out),
            ],
        )
        check(res.returncode == 0, f"Offline dat het phai tra exit 0, nhan {res.returncode}: {res.stderr}")
        check("[1/2] [PASS] BM-S01" in res.stdout, "Thieu dong tien do ca 1")
        check("[2/2] [PASS] BM-S02" in res.stdout, "Thieu dong tien do ca 2")

        summary_path = ok_out / "eval_summary.json"
        check(summary_path.is_file(), "Thieu eval_summary.json")
        summary = json.loads(summary_path.read_text(encoding="utf-8"))
        check(summary["model"] == "test-offline-model", "Sai model trong eval_summary.json")
        check(summary["total_tasks"] == 2 and summary["passed_tasks"] == 2, "Sai tong ket so ca dat")
        check(summary["total_tokens"] is None, "total_tokens gia lap phai la null")
        for item in summary["results"]:
            check(item["trajectory_saved"] is True and item["trajectory_error"] == "", "Sai trang thai luu trajectory")
            traj_path = ok_out / f"trajectory_{item['task_id']}.json"
            check(traj_path.is_file(), f"Thieu file {traj_path.name}")
            traj_data = json.loads(traj_path.read_text(encoding="utf-8"))
            check(traj_data["task_id"] == item["task_id"], "Sai task_id trong file trajectory")

        # 3. Only BM-05 supports live tools.
        res = run_cli(exe, ["--unknown-flag", "1"])
        check(res.returncode == 1, f"Co khong hop le phai tra exit 1, nhan {res.returncode}")

        res = run_cli(exe, ["--mode", "badmode"])
        check(res.returncode == 1, f"--mode sai phai tra exit 1, nhan {res.returncode}")

        res = run_cli(
            exe,
            ["--tasks", str(tasks_json), "--mode", "ollama", "--model", "qwen3:8b"],
        )
        check(res.returncode == 1, f"--mode ollama phai tra exit 1, nhan {res.returncode}")
        check("BM-05" in res.stderr, "Live mode must reject the fake lookup batch")

        r15 = Path(__file__).resolve().parents[1] / "benchmark/fixtures/r15.json"
        bm_out = tmp_dir / "bm05"
        res = run_cli(exe, ["--tasks", str(r15), "--task", "BM-05", "--output", str(bm_out)])
        check(res.returncode == 0 and "[1/1] [PASS] BM-05" in res.stdout, res.stdout + res.stderr)
        steps = json.loads((bm_out / "trajectory_BM-05.json").read_text(encoding="utf-8"))["steps"]
        check(len(steps) == 4 and [s["action"]["tool"] for s in steps[:3]] ==
              ["read_file", "schedule_solver", "conflict_checker"], "Wrong BM-05 tools")
        check(steps[2]["checked_schedule"] == json.loads(steps[1]["tool_result"])["proposed_schedule"]
              and "checked_schedule" not in steps[1], "Missing checker-side evidence")

        batch = tmp_dir / "r15"
        res = run_cli(exe, ["--tasks", str(r15), "--output", str(batch)])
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
            result = run_cli(exe, ["--tasks", str(case), "--output", str(target)])
            check(result.returncode == (0 if passes else 2), f"Unexpected result: {task_id} {result.stdout} {result.stderr}")
            trace = json.loads((target / f"trajectory_{task_id}.json").read_text(encoding="utf-8"))
            if before_tools:
                check(not trace["steps"], "Tools executed before verification")
                if task_id == "BM-08":
                    proof = json.loads((target / "vision_BM-08.json").read_text(encoding="utf-8"))
                    check("extraction_error" in proof or ("questions" in proof and "items" in proof["extraction"]),
                          "Missing pre-tool Vision evidence")
                    check("raw_model_content" not in proof and "source" not in proof, "Unexpected raw Vision payload")
            if task_id == "BM-06":
                check(len(list(target.rglob("*.ics"))) == int(exported), "Unexpected export count")
            return trace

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
        res = run_cli(exe, ["--tasks", str(stale), "--output", str(stale_out)])
        steps = json.loads((stale_out / "trajectory_BM-05.json").read_text(encoding="utf-8"))["steps"]
        check(res.returncode == 2 and [s["tool_success"] for s in steps[:3]] == [True, True, False]
              and "Unknown tool: conflict_checker" in steps[3]["error_message"]
              and "checked_schedule" not in steps[3],
              "Checker reused a stale proposal")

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
        res = run_cli(exe, ["--tasks", str(bad_tasks), "--output", str(tmp_dir / "bad_out")])
        check(res.returncode == 1, f"Schema sai phai tra exit 1, nhan {res.returncode}")

        # 4. Co ca truot -> exit 2, van ghi du eval_summary.json
        fail_tasks = tmp_dir / "fail_tasks.json"
        fail_tasks.write_text(
            json.dumps({
                "tasks": [{
                    "id": "FAIL-1",
                    "difficulty": "easy",
                    "description": "Ca co tinh truot",
                    "instruction": "Tra loi",
                    "eval_type": "keyword",
                    "expected_keywords": ["tu-khoa-khong-co"],
                    "eval_script": "",
                    "max_steps": 2,
                    "fake_script": ['{"final_answer":"Khong khop"}'],
                }]
            }),
            encoding="utf-8",
        )
        fail_out = tmp_dir / "fail_out"
        res = run_cli(exe, ["--tasks", str(fail_tasks), "--output", str(fail_out)])
        check(res.returncode == 2, f"Co ca truot phai tra exit 2, nhan {res.returncode}: {res.stderr}")
        check("[1/1] [FAIL] FAIL-1" in res.stdout, "Thieu dong tien do ca truot")
        fail_summary = json.loads((fail_out / "eval_summary.json").read_text(encoding="utf-8"))
        check(fail_summary["passed_tasks"] == 0 and fail_summary["total_tasks"] == 1, "Sai tong ket ca truot")

        # 5. Loi ghi file (--output tro vao file thuong) -> exit 3
        blocker = tmp_dir / "blocked_output"
        blocker.write_text("file-not-dir", encoding="utf-8")
        res = run_cli(exe, ["--tasks", str(tasks_json), "--output", str(blocker)])
        check(res.returncode == 3, f"Loi ghi output phai tra exit 3, nhan {res.returncode}: {res.stderr}")
        check("blocked_output" in res.stderr, "Thong bao loi ghi file phai chua duong dan output")

        # Mixed batch: a keyword match cannot rescue a failed Agent or replace a functional oracle.
        sample = json.loads(tasks_json.read_text(encoding="utf-8"))["tasks"][0]
        functional = dict(sample, id="BM-05", eval_type="functional",
                          expected_keywords=[], fake_script=['{"final_answer":"Done"}'])
        failed = dict(sample, id="LLM-ERROR", expected_keywords=["fake_script"],
                      fake_script=['{"tool_name":"lookup","arguments":{"id":"T2"}}'])
        unknown = dict(functional, id="NO-ORACLE", eval_script="exit 1")
        mixed = tmp_dir / "mixed.json"
        out = tmp_dir / "mixed"
        mixed.write_text(json.dumps({"tasks": [functional, sample, failed, unknown]}), encoding="utf-8")
        res = run_cli(exe, ["--tasks", str(mixed), "--output", str(out)])
        check(res.returncode == 2, f"Mixed batch: {res.stdout} {res.stderr}")
        rows = json.loads((out / "eval_summary.json").read_text(encoding="utf-8"))["results"]
        check([r["passed"] for r in rows] == [False, True, False, False], "Wrong evaluator dispatch")
        check("three calls" in rows[0]["failure_reason"], "BM-05 must run its oracle")
        check(rows[2]["status"] == "llm_error" and rows[2]["score"] == 0
              and "fake_script" in rows[2]["failure_reason"], "Error text matched a keyword")
        check("No functional oracle" in rows[3]["failure_reason"], "Unsupported functional task passed")
        for kind in ("vlm", "invalid"):
            mixed.write_text(json.dumps({"tasks": [sample, dict(functional, eval_type=kind)]}),
                             encoding="utf-8")
            target = tmp_dir / kind
            res = run_cli(exe, ["--tasks", str(mixed), "--output", str(target)])
            check(res.returncode == 1 and kind in res.stderr and not target.exists(),
                  f"Expected rejection before running batch: {kind} {res.stderr}")

    print("[PASS] Tat ca ca kiem thu CLI run_eval (exit 0/1/2/3) da vuot qua.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
