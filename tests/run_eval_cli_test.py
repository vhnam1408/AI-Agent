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

        # 3. Loi dau vao & --mode ollama chua co registry tool that -> exit 1
        res = run_cli(exe, ["--unknown-flag", "1"])
        check(res.returncode == 1, f"Co khong hop le phai tra exit 1, nhan {res.returncode}")

        res = run_cli(exe, ["--mode", "badmode"])
        check(res.returncode == 1, f"--mode sai phai tra exit 1, nhan {res.returncode}")

        res = run_cli(
            exe,
            ["--mode", "ollama", "--model", "qwen3:8b", "--url", "http://localhost:11434"],
        )
        check(res.returncode == 1, f"--mode ollama phai tra exit 1, nhan {res.returncode}")
        check("ToolRegistry" in res.stderr, "Thong bao --mode ollama phai neu ro chua co ToolRegistry dung chung")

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

    print("[PASS] Tat ca ca kiem thu CLI run_eval (exit 0/1/2/3) da vuot qua.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
