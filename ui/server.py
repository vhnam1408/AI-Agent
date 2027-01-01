#!/usr/bin/env python3
"""EduSchedule-Agent Local Web UI Server (Thin HTTP Adapter -> Real C++ Backend).
100% of business logic (SQLite Repository, Scheduler, ConstraintValidator, Recovery,
ConflictChecker, ICSExporter, MemoryTool, TaskDecomposer, SkillLoader, AgentLoop,
DeadlineExtractor, OllamaClient, HarnessRunner/Evaluator) runs in C++ executables
(`ai_agent.exe --api` and `run_eval.exe`).
"""
import argparse
import base64
import hashlib
import json
import os
import pathlib
import re
import secrets
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import uuid
from datetime import datetime, timedelta, timezone
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
STATIC_DIR = pathlib.Path(__file__).resolve().parent / "static"
MAX_UPLOAD_BYTES = 4 * 1024 * 1024
ALLOWED_TEXT_EXT = {".txt", ".md"}
ALLOWED_IMAGE_EXT = {".png", ".jpg", ".jpeg"}


def _secret_values() -> list[str]:
    vals = []
    for k in ("EDUSCHEDULE_API_PASSWORD", "NGROK_AUTHTOKEN"):
        v = os.environ.get(k, "").strip()
        if len(v) >= 4:
            vals.append(v)
    return vals


def redact_text(text: str) -> str:
    s = str(text)
    s = re.sub(r"KGAT_[A-Za-z0-9_]+", "[REDACTED]", s)
    s = re.sub(r"https?://[^/\s:@]+:[^/\s@]+@", "https://[REDACTED]@", s)
    s = re.sub(r"Basic\s+[A-Za-z0-9+/=]+", "Basic [REDACTED]", s, flags=re.I)
    for sec in _secret_values():
        s = s.replace(sec, "[REDACTED]")
    return s


def redact_obj(obj):
    if isinstance(obj, dict):
        out = {}
        for k, v in obj.items():
            if str(k).lower() in {"password", "api_password", "secret", "authorization", "api_key", "token", "thinking"}:
                out[k] = "[REDACTED]"
            else:
                out[k] = redact_obj(v)
        return out
    if isinstance(obj, list):
        return [redact_obj(x) for x in obj]
    if isinstance(obj, str):
        return redact_text(obj)
    return obj


def _png_dims(data: bytes):
    if len(data) >= 24 and data[:8] == b"\x89PNG\r\n\x1a\n" and data[12:16] == b"IHDR":
        return int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")
    return None


def _jpeg_dims(data: bytes):
    if len(data) < 4 or data[:2] != b"\xff\xd8":
        return None
    i = 2
    while i + 9 < len(data):
        if data[i] != 0xFF:
            i += 1
            continue
        marker = data[i + 1]
        i += 2
        if marker in (0xD8, 0xD9):
            continue
        if i + 2 > len(data):
            break
        seg_len = int.from_bytes(data[i : i + 2], "big")
        if marker in (0xC0, 0xC1, 0xC2) and i + 7 < len(data):
            return int.from_bytes(data[i + 5 : i + 7], "big"), int.from_bytes(data[i + 3 : i + 5], "big")
        i += seg_len
    return None


def find_executable(name: str, explicit: str | None = None) -> pathlib.Path | None:
    exe_name = f"{name}.exe" if os.name == "nt" else name
    candidates = []
    if explicit:
        candidates.append(pathlib.Path(explicit))
    env_key = "EDUSCHEDULE_BIN" if name == "ai_agent" else "EDUSCHEDULE_RUN_EVAL_BIN"
    if os.environ.get(env_key):
        candidates.append(pathlib.Path(os.environ[env_key]))
    candidates.extend([
        REPO_ROOT / "build" / "release" / exe_name,
        REPO_ROOT / "build" / "current" / exe_name,
        REPO_ROOT / "build" / exe_name,
        REPO_ROOT.parent / "acceptance" / "builds" / "release_test" / exe_name,
    ])
    for c in candidates:
        if c and c.is_file():
            return c.resolve()
    return None


def load_dotenv(env_file: pathlib.Path) -> None:
    if not env_file.is_file():
        return
    values = {}
    for raw in env_file.read_text(encoding="utf-8-sig", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip().strip('"').strip("'")
        if k:
            values.setdefault(k, v)

    # Prefer the saved password only for the server and user it belongs to.
    password = "EDUSCHEDULE_API_PASSWORD"
    identity = ("EDUSCHEDULE_API_BASE_URL", "EDUSCHEDULE_API_USERNAME")
    if values.get(password) and all(
        values.get(k) and os.environ.get(k, values[k]) == values[k] for k in identity
    ):
        os.environ[password] = values[password]
    for k, v in values.items():
        os.environ.setdefault(k, v)


def detect_ca_bundle() -> str | None:
    for cand in (
        os.environ.get("CURL_CA_BUNDLE", ""),
        r"C:\msys64\usr\ssl\certs\ca-bundle.crt",
        r"C:\Program Files\Git\mingw64\etc\ssl\certs\ca-bundle.crt",
    ):
        if cand:
            p = pathlib.Path(cand)
            if p.is_file() and p.stat().st_size > 0:
                return str(p)
    return None


class AppRuntime:
    def __init__(self, ai_agent_bin: pathlib.Path, run_eval_bin: pathlib.Path | None, data_dir: pathlib.Path, env_file: pathlib.Path):
        self.ai_agent_bin = ai_agent_bin.resolve()
        self.run_eval_bin = run_eval_bin.resolve() if run_eval_bin else None
        self.data_dir = data_dir.resolve()
        self.env_file = env_file.resolve()
        self.workspace_dir = self.data_dir / "workspace"
        self.uploads_dir = self.workspace_dir / "uploads"
        self.workspace_dir.mkdir(parents=True, exist_ok=True)
        self.uploads_dir.mkdir(parents=True, exist_ok=True)

        self.lock = threading.RLock()
        self.dataset = "primary"  # primary | demo_scheduling | demo_recovery
        self.backend_mode = os.environ.get("EDUSCHEDULE_UI_BACKEND", "offline")
        if self.backend_mode not in ("offline", "local_ollama", "kaggle_remote"):
            self.backend_mode = "offline"

        self.pending_proposal = None
        self.chat_history: list[dict] = []
        self.last_monitor: dict = {
            "backend": self.backend_mode,
            "model": self._active_model(),
            "stop_reason": "idle",
            "steps": 0,
            "tool_calls": 0,
            "latency_ms": 0,
            "selected_skills": [],
            "events": [],
        }
        self.last_benchmark: dict | None = None
        self.last_probe: dict = {
            "ok": True,
            "reachable": False,
            "backend": self.backend_mode,
            "model": self._active_model(),
            "supports_tools": False,
            "supports_vision": False,
            "message": "Chế độ Ngoại tuyến (Offline). Nhấn Kiểm tra kết nối khi bật Ollama hoặc Colab.",
        }
        self.shutdown_token = secrets.token_hex(16)
        self.server_ref: ThreadingHTTPServer | None = None
        self.binary_sha256 = hashlib.sha256(self.ai_agent_bin.read_bytes()).hexdigest()[:16]

    def _active_model(self) -> str:
        if self.backend_mode == "offline":
            return "offline"
        if self.backend_mode == "local_ollama":
            return os.environ.get("EDUSCHEDULE_LOCAL_MODEL", "qwen2.5:7b")
        return os.environ.get("EDUSCHEDULE_MODEL") or os.environ.get("MODEL") or "qwen4-35b-a3b"

    def _active_url(self) -> str:
        if self.backend_mode == "local_ollama":
            return os.environ.get("EDUSCHEDULE_LOCAL_URL", "http://127.0.0.1:11434")
        if self.backend_mode == "kaggle_remote":
            return os.environ.get("EDUSCHEDULE_API_BASE_URL", "")
        return ""

    def _vision_llm_override(self) -> dict | None:
        vision_url = os.environ.get("EDUSCHEDULE_VISION_BASE_URL", "").strip()
        if not vision_url:
            return None
        vision_model = os.environ.get("EDUSCHEDULE_VISION_MODEL", "qwen3.8:27b").strip() or "qwen3.8:27b"
        backend = "local_ollama" if vision_url.startswith(("http://127.0.0.1", "http://localhost")) else "kaggle_remote"
        return {
            "backend": backend,
            "url": vision_url,
            "model": vision_model,
            "timeout_ms": 300000,
        }

    def db_path_for(self, dataset: str | None = None) -> pathlib.Path:
        ds = dataset or self.dataset
        if ds == "demo_scheduling":
            return self.data_dir / "demo_scheduling.db"
        if ds == "demo_recovery":
            return self.data_dir / "demo_recovery.db"
        return self.data_dir / "primary.db"

    def _cpp_env(self, target_backend: str | None = None) -> dict[str, str]:
        env = dict(os.environ)
        msys_bin = r"C:\msys64\ucrt64\bin"
        if os.name == "nt" and os.path.isdir(msys_bin):
            env["PATH"] = msys_bin + ";" + env.get("PATH", "")
        ca = detect_ca_bundle()
        if ca:
            env["CURL_CA_BUNDLE"] = ca
        env["EDUSCHEDULE_REPO_ROOT"] = str(REPO_ROOT)
        eff_backend = target_backend or self.backend_mode
        env["EDUSCHEDULE_BACKEND"] = eff_backend
        if eff_backend == "local_ollama":
            env["EDUSCHEDULE_API_BASE_URL"] = self._active_url()
            env["EDUSCHEDULE_MODEL"] = self._active_model()
            env.pop("EDUSCHEDULE_API_USERNAME", None)
            env.pop("EDUSCHEDULE_API_PASSWORD", None)
        elif eff_backend == "offline":
            env.pop("EDUSCHEDULE_API_USERNAME", None)
            env.pop("EDUSCHEDULE_API_PASSWORD", None)
        return env

    def call_cpp_api(self, payload: dict, timeout_sec: int = 180, *, dataset: str | None = None) -> dict:
        with self.lock:
            db_path = self.db_path_for(dataset)
            req = dict(payload)
            if "llm" not in req:
                req["llm"] = {
                    "backend": self.backend_mode,
                    "url": self._active_url(),
                    "model": self._active_model(),
                    "timeout_ms": min(timeout_sec * 1000, 180000),
                }
            cmd = [
                str(self.ai_agent_bin),
                "--api",
                "--db",
                str(db_path),
                "--workspace",
                str(self.workspace_dir),
            ]
            proc = subprocess.run(
                cmd,
                input=json.dumps(req, ensure_ascii=False),
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=timeout_sec,
                cwd=str(REPO_ROOT),
                env=self._cpp_env(req.get("llm", {}).get("backend")),
            )
            stdout = (proc.stdout or "").strip()
            if not stdout:
                return {
                    "ok": False,
                    "error_code": "BACKEND_EMPTY",
                    "error": redact_text(proc.stderr or f"C++ backend exited with code {proc.returncode}"),
                }
            try:
                data = json.loads(stdout.splitlines()[-1])
            except json.JSONDecodeError:
                return {
                    "ok": False,
                    "error_code": "BACKEND_PARSE",
                    "error": redact_text(stdout[:400]),
                }
            return redact_obj(self._localize_offline(data))

    @staticmethod
    def _localize_offline(data: dict) -> dict:
        if isinstance(data, dict) and data.get("error_code") == "OFFLINE_MODE":
            data = dict(data)
            data["error"] = (
                "Đang ở chế độ Ngoại tuyến (Offline). Hệ thống không giả lập câu trả lời AI; "
                "vui lòng chuyển sang Local Ollama hoặc Qwen4 trực tuyến để sử dụng Trợ lý AI / Trích xuất tự động."
            )
        return data

    def get_backend_config(self) -> dict:
        return {
            "backend": self.backend_mode,
            "has_kaggle_url": bool(os.environ.get("EDUSCHEDULE_API_BASE_URL", "").strip()),
            "kaggle_username": os.environ.get("EDUSCHEDULE_API_USERNAME", "eduschedule"),
            "kaggle_model": os.environ.get("EDUSCHEDULE_MODEL") or os.environ.get("MODEL") or "qwen4-35b-a3b",
            "has_password": bool(os.environ.get("EDUSCHEDULE_API_PASSWORD", "")),
            "local_url": os.environ.get("EDUSCHEDULE_LOCAL_URL", "http://127.0.0.1:11434"),
            "local_model": os.environ.get("EDUSCHEDULE_LOCAL_MODEL", "qwen2.5:7b"),
            "active_model": self._active_model(),
        }

    def update_backend_config(self, body: dict) -> dict:
        with self.lock:
            backend = str(body.get("backend", self.backend_mode)).strip()
            if backend not in ("offline", "local_ollama", "kaggle_remote"):
                raise ValueError("Chế độ trợ lý không hợp lệ.")

            incoming_url = str(body.get("kaggle_url", "")).strip().rstrip("/")
            kaggle_url = incoming_url if incoming_url else os.environ.get("EDUSCHEDULE_API_BASE_URL", "").strip().rstrip("/")
            kaggle_user = str(body.get("kaggle_username", os.environ.get("EDUSCHEDULE_API_USERNAME", "eduschedule"))).strip() or "eduschedule"
            kaggle_pass = str(body.get("kaggle_password", "")).strip()
            kaggle_model = str(body.get("kaggle_model", os.environ.get("EDUSCHEDULE_MODEL", "qwen4-35b-a3b"))).strip() or "qwen4-35b-a3b"
            local_url = str(body.get("local_url", os.environ.get("EDUSCHEDULE_LOCAL_URL", "http://127.0.0.1:11434"))).strip().rstrip("/")
            local_model = str(body.get("local_model", os.environ.get("EDUSCHEDULE_LOCAL_MODEL", "qwen2.5:7b"))).strip() or "qwen2.5:7b"

            if backend == "kaggle_remote" and kaggle_url and not kaggle_url.startswith("https://"):
                raise ValueError("URL máy chủ bắt buộc bắt đầu bằng https:// (không tắt TLS).")
            if local_url and not (local_url.startswith("http://127.0.0.1") or local_url.startswith("http://localhost")):
                raise ValueError("Local Ollama chỉ cho phép localhost / 127.0.0.1.")

            self.backend_mode = backend
            os.environ["EDUSCHEDULE_UI_BACKEND"] = backend
            os.environ["EDUSCHEDULE_BACKEND"] = backend
            os.environ["EDUSCHEDULE_API_BASE_URL"] = kaggle_url
            os.environ["EDUSCHEDULE_API_USERNAME"] = kaggle_user
            os.environ["EDUSCHEDULE_MODEL"] = kaggle_model
            os.environ["EDUSCHEDULE_LOCAL_URL"] = local_url
            os.environ["EDUSCHEDULE_LOCAL_MODEL"] = local_model
            if kaggle_pass:
                os.environ["EDUSCHEDULE_API_PASSWORD"] = kaggle_pass

            # Ghi .env cục bộ (nếu người dùng muốn lưu cấu hình)
            if body.get("save_env", True):
                lines = [
                    f"EDUSCHEDULE_UI_BACKEND={backend}",
                    f"EDUSCHEDULE_BACKEND={backend}",
                    f"EDUSCHEDULE_API_BASE_URL={kaggle_url}",
                    f"EDUSCHEDULE_API_USERNAME={kaggle_user}",
                    f"EDUSCHEDULE_MODEL={kaggle_model}",
                    f"EDUSCHEDULE_LOCAL_URL={local_url}",
                    f"EDUSCHEDULE_LOCAL_MODEL={local_model}",
                ]
                cur_pass = os.environ.get("EDUSCHEDULE_API_PASSWORD", "")
                if cur_pass:
                    lines.append(f"EDUSCHEDULE_API_PASSWORD={cur_pass}")
                self.env_file.write_text("\n".join(lines) + "\n", encoding="utf-8")

            self.last_probe = self.call_cpp_api({"op": "probe_backend"}, timeout_sec=20)
            return {"ok": True, "config": self.get_backend_config(), "probe": self.last_probe}

    def switch_dataset(self, dataset: str, reseed: bool = False) -> dict:
        with self.lock:
            if dataset not in ("primary", "demo_scheduling", "demo_recovery"):
                raise ValueError("Dataset không hợp lệ.")
            db = self.db_path_for(dataset)
            if dataset != "primary" and (reseed or not db.is_file() or db.stat().st_size == 0):
                scenario = "recovery" if dataset == "demo_recovery" else "scheduling"
                result = self.call_cpp_api({"op": "seed_demo", "scenario": scenario}, dataset=dataset)
                if not result.get("ok"):
                    return result
            self.dataset = dataset
            self.pending_proposal = None
            return self.full_state()

    def prepare_chat_proposal(self, res: dict) -> dict | None:
        """Only publish new, valid sessions. A draft and its cap stay local until confirmation."""
        draft = res.pop("study_draft", None)
        if draft is None and not res.get("proposal"):
            return None
        state = self.call_cpp_api({"op": "get_state"})
        if not state.get("ok"):
            res.pop("proposal", None)
            res.update(ok=False, error="Không đọc được lịch hiện tại.")
            return None
        window = dict(state["study_window"])
        if draft:
            draft["id"] = "CHAT_" + uuid.uuid4().hex
            cap = res.pop("daily_minutes")
            window["max_daily_study_minutes"] = min(cap, window.get("max_daily_study_minutes") or cap)
            preview = self.call_cpp_api({
                "op": "schedule_preview", "task_id": draft["id"], "draft_task": draft,
                "study_window": window, "planning_end_utc_seconds": draft["deadline_utc_seconds"],
            })
            if not preview.get("ok"):
                res.update(ok=False, error=preview.get("error") or "Không thể lập lịch.")
                return None
            res["proposal"] = preview["proposal"]
            validation = preview["validation"]
        else:
            validation = {"valid": True}
        proposal = res["proposal"]
        old = {s["id"] for s in state["schedule"]["study_sessions"]}
        sessions = proposal.get("proposed_schedule", {}).get("study_sessions", [])
        added = sorted((s for s in sessions if s["id"] not in old), key=lambda s: s["start_utc_seconds"])
        if (not added or not validation.get("valid") or
                proposal.get("status") not in ("Scheduled", "PartiallyScheduled")):
            res.pop("proposal", None)
            res["answer"] = "Không có buổi học mới hợp lệ. Hãy kiểm tra hạn nộp và giờ học còn trống."
            return None
        titles = {t["id"]: t["title"] for t in state["tasks"]}
        if draft:
            titles[draft["id"]] = draft["title"]
        vn = timezone(timedelta(hours=7))
        lines = []
        for s in added:
            start = datetime.fromtimestamp(s["start_utc_seconds"], vn)
            end = datetime.fromtimestamp(s["end_utc_seconds"], vn)
            lines.append(f"- {start:%d/%m/%Y %H:%M}–{end:%H:%M} · {titles.get(s['task_id'], 'Tự học')}")
        total = sum(s["end_utc_seconds"] - s["start_utc_seconds"] for s in added) // 60
        if draft and total < draft["estimated_minutes"]:
            lines.append(f"Còn thiếu {draft['estimated_minutes'] - total} phút trước hạn.")
        res["answer"] = (f"Đề xuất {len(added)} buổi, tổng {total} phút (giờ Việt Nam).\n" +
                         "\n".join(lines) + "\nHãy kiểm tra và xác nhận trước khi lưu.")
        return {"kind": "agent_chat", "proposal": proposal, "proposal_id": uuid.uuid4().hex,
                "added_sessions": added, "validation": validation, "study_window": window,
                "draft_task": draft, "task_id": draft["id"] if draft else None}

    def full_state(self) -> dict:
        st = self.call_cpp_api({"op": "get_state"})
        st["dataset"] = self.dataset
        st["backend_config"] = self.get_backend_config()
        st["probe"] = self.last_probe
        st["pending_proposal"] = self.pending_proposal
        if st.get("ok") and "kpis" in st:
            st["kpis"]["pending_proposals"] = 1 if self.pending_proposal else 0
        st["chat_history"] = self.chat_history[-40:]
        st["monitor"] = self.last_monitor
        st["benchmark"] = self.last_benchmark
        st["cpp_binary"] = {
            "name": self.ai_agent_bin.name,
            "sha256_short": self.binary_sha256,
            "has_run_eval": self.run_eval_bin is not None,
        }
        return st

    def run_benchmark(self, mode: str = "offline") -> dict:
        if not self.run_eval_bin:
            return {"ok": False, "error": "Không tìm thấy binary run_eval.exe trong thư mục build."}
        if mode not in ("offline", "ollama"):
            return {"ok": False, "error": "Mode benchmark chỉ nhận offline hoặc ollama."}
        if mode == "ollama" and self.backend_mode == "offline":
            return {"ok": False, "error": "Đang ở chế độ Offline. Hãy chọn Local Ollama hoặc Kaggle Qwen4 để chạy benchmark live."}

        out_dir = self.workspace_dir / "benchmark_runs" / f"{mode}_{int(time.time())}"
        out_dir.mkdir(parents=True, exist_ok=True)
        cmd = [
            str(self.run_eval_bin),
            "--mode",
            mode,
            "--tasks",
            str(REPO_ROOT / "benchmark" / "tasks.json"),
            "--output",
            str(out_dir),
        ]
        if mode == "ollama":
            cmd.extend(["--model", self._active_model(), "--timeout-ms", "120000"])
            if self._active_url():
                cmd.extend(["--url", self._active_url()])
        t0 = time.time()
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=600 if mode == "ollama" else 60,
            cwd=str(REPO_ROOT),
            env=self._cpp_env(),
        )
        elapsed_ms = int((time.time() - t0) * 1000)
        summary_file = out_dir / "eval_summary.json"
        if not summary_file.is_file():
            return {
                "ok": False,
                "mode": mode,
                "exit_code": proc.returncode,
                "error": redact_text((proc.stderr or proc.stdout or "run_eval failed")[:500]),
            }
        summary = json.loads(summary_file.read_text(encoding="utf-8"))
        summary["mode"] = mode
        summary["wall_ms"] = elapsed_ms
        summary["exit_code"] = proc.returncode
        self.last_benchmark = redact_obj(summary)
        return {"ok": True, "summary": self.last_benchmark}


def make_handler(rt: AppRuntime):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def _send_json(self, data: dict, status: int = 200):
            body = json.dumps(redact_obj(data), ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _read_json(self) -> dict:
            length = int(self.headers.get("Content-Length", "0"))
            if length > MAX_UPLOAD_BYTES * 2:
                raise ValueError("Payload vượt quá giới hạn cho phép.")
            raw = self.rfile.read(length) if length > 0 else b"{}"
            return json.loads(raw.decode("utf-8"))

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path
            qs = urllib.parse.parse_qs(parsed.query)

            if path == "/api/health":
                return self._send_json({
                    "ok": True,
                    "service": "EduSchedule-Agent Web UI",
                    "cpp_binary": rt.ai_agent_bin.name,
                    "sha256_short": rt.binary_sha256,
                    "dataset": rt.dataset,
                    "backend": rt.backend_mode,
                })
            if path == "/api/state":
                return self._send_json(rt.full_state())
            if path == "/api/config/backend":
                return self._send_json({"ok": True, "config": rt.get_backend_config(), "probe": rt.last_probe})
            if path == "/api/monitor":
                return self._send_json({"ok": True, "monitor": rt.last_monitor, "benchmark": rt.last_benchmark})
            if path == "/api/files/download":
                fname = (qs.get("filename") or [""])[0]
                if not fname or "/" in fname or "\\" in fname or ".." in fname:
                    return self._send_json({"ok": False, "error": "Tên tệp không hợp lệ."}, 400)
                target = (rt.workspace_dir / fname).resolve()
                if target.parent != rt.workspace_dir or not target.is_file():
                    return self._send_json({"ok": False, "error": "Không tìm thấy tệp trong workspace."}, 404)
                content = target.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", "text/calendar; charset=utf-8" if fname.endswith(".ics") else "application/octet-stream")
                self.send_header("Content-Disposition", f'attachment; filename="{fname}"')
                self.send_header("Content-Length", str(len(content)))
                self.end_headers()
                self.wfile.write(content)
                return

            # Static files
            rel = "index.html" if path in ("/", "") else path.lstrip("/")
            if ".." in rel:
                self.send_error(HTTPStatus.FORBIDDEN)
                return
            static_file = (STATIC_DIR / rel).resolve()
            if not str(static_file).startswith(str(STATIC_DIR.resolve())) or not static_file.is_file():
                self.send_error(HTTPStatus.NOT_FOUND)
                return
            ctype = "text/html; charset=utf-8"
            if static_file.suffix == ".css":
                ctype = "text/css; charset=utf-8"
            elif static_file.suffix == ".js":
                ctype = "application/javascript; charset=utf-8"
            elif static_file.suffix == ".svg":
                ctype = "image/svg+xml"
            data = static_file.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            path = parsed.path
            try:
                body = self._read_json()
            except Exception as exc:
                return self._send_json({"ok": False, "error": f"JSON không hợp lệ: {exc}"}, 400)

            try:
                if path == "/api/config/backend":
                    return self._send_json(rt.update_backend_config(body))

                if path == "/api/probe":
                    with rt.lock:
                        rt.last_probe = rt.call_cpp_api({"op": "probe_backend"}, timeout_sec=20)
                        return self._send_json({"ok": True, "probe": rt.last_probe})

                if path == "/api/dataset":
                    return self._send_json(rt.switch_dataset(body.get("dataset", "primary"), bool(body.get("reseed", False))))

                if path == "/api/op":
                    op = str(body.get("op", ""))
                    allowed_ops = {
                        "task_create", "task_update", "deadline_move", "task_delete", "task_decompose",
                        "fixed_event_create", "fixed_event_update", "fixed_event_delete", "settings_update",
                        "schedule_preview", "schedule_commit", "session_update_status",
                        "session_move", "session_resize", "session_create", "recovery_preview", "what_if_preview",
                        "export_ics", "memory_save", "memory_search", "extract_text",
                    }
                    if op not in allowed_ops:
                        return self._send_json({"ok": False, "error": f"Thao tác không được phép: {op}"}, 400)
                    try:
                        res = rt.call_cpp_api(body)
                    except subprocess.TimeoutExpired:
                        return self._send_json({"ok": False, "error_code": "LOCAL_TIMEOUT",
                                                "error": "C++ backend timed out."}, 504)
                    except OSError as exc:
                        return self._send_json({"ok": False, "error_code": "LOCAL_SERVER_ERROR",
                                                "error": redact_text(str(exc))}, 500)
                    if op in ("schedule_preview", "recovery_preview") and res.get("ok"):
                        prop = res.get("proposal") or {}
                        rt.pending_proposal = None
                        if (prop.get("status") in ("Scheduled", "PartiallyScheduled")
                                and (res.get("validation") or {}).get("valid")
                                and res.get("added_sessions")):
                            rt.pending_proposal = {
                                "kind": op,
                                "proposal": prop,
                                "validation": res.get("validation"),
                                "recovery_links": res.get("recovery_links", {}),
                                "study_window": res.get("study_window"),
                                "missed_session_id": res.get("missed_session_id"),
                                "missed_minutes": res.get("missed_minutes"),
                                "recovered_minutes": res.get("recovered_minutes"),
                                "before_schedule": res.get("before_schedule"),
                                "added_sessions": res.get("added_sessions", []),
                                "task_id": res.get("task_id"),
                                "retained_conflicts": res.get("retained_conflicts", []),
                            }
                    elif op in {"schedule_commit", "task_create", "task_update", "deadline_move", "task_delete", "task_decompose",
                                "fixed_event_create", "fixed_event_update", "fixed_event_delete", "session_create",
                                "session_move", "session_resize", "session_update_status", "settings_update"} and res.get("ok"):
                        rt.pending_proposal = None
                    return self._send_json(res)

                if path == "/api/proposal/reject":
                    with rt.lock:
                        rt.pending_proposal = None
                    return self._send_json({"ok": True, "rejected": True})

                if path == "/api/chat":
                    goal = str(body.get("goal", "")).strip()
                    chat = {"op": "agent_chat", "goal": goal, "max_steps": int(body.get("max_steps", 8))}
                    if body.get("image_path") or body.get("has_image"):
                        name = str(body.get("image_path", ""))
                        if body.get("search_web") or not re.fullmatch(r"[a-f0-9]{8}_[A-Za-z0-9._-]+", name):
                            return self._send_json({"ok": False, "error": "Ảnh đính kèm không hợp lệ."}, 400)
                        image = (rt.uploads_dir / name).resolve()
                        if (image.parent != rt.uploads_dir.resolve() or image.suffix.lower() not in ALLOWED_IMAGE_EXT
                                or not image.is_file() or image.stat().st_size > MAX_UPLOAD_BYTES):
                            return self._send_json({"ok": False, "error": "Hãy tải lại ảnh PNG hoặc JPEG."}, 400)
                        if not rt.last_probe.get("supports_vision"):
                            return self._send_json({"ok": False, "error": "Hãy kiểm tra kết nối với model hỗ trợ ảnh."}, 400)
                        chat["image_path"] = str(image)
                    if not goal:
                        return self._send_json({"ok": False, "error": "Vui lòng nhập nội dung câu hỏi."}, 400)
                    with rt.lock:
                        rt.chat_history.append({"role": "user", "content": goal, "ts": int(time.time())})
                        if body.get("search_web") is True:
                            res = rt.call_cpp_api({"op": "web_search", "query": goal}, timeout_sec=15)
                        else:
                            res = rt.call_cpp_api(chat, timeout_sec=300 if "image_path" in chat else 180)
                        rt.last_monitor = {
                            "backend": res.get("backend", rt.backend_mode),
                            "model": res.get("model", rt._active_model()),
                            "tool_calling_mode": res.get("tool_calling_mode", "json"),
                            "stop_reason": res.get("stop_reason", res.get("error_code", "error")),
                            "steps": res.get("steps", 0),
                            "tool_calls": res.get("tool_calls", 0),
                            "latency_ms": res.get("latency_ms", 0),
                            "selected_skills": res.get("selected_skills", []),
                            "events": res.get("events", []),
                        }
                        pending = None
                        if res.get("ok") and (res.get("study_draft") or res.get("proposal")):
                            pending = rt.prepare_chat_proposal(res)
                            rt.pending_proposal = pending
                        if res.get("ok"):
                            rt.chat_history.append({
                                "role": "assistant",
                                "content": res.get("answer", ""),
                                "events": res.get("events", []),
                                "selected_skills": res.get("selected_skills", []),
                                "proposal": res.get("proposal"),
                                "proposal_id": pending["proposal_id"] if pending else None,
                                "new_session_count": len(pending["added_sessions"]) if pending else 0,
                                "latency_ms": res.get("latency_ms", 0),
                                "ts": int(time.time()),
                            })
                        else:
                            rt.chat_history.append({
                                "role": "error",
                                "content": res.get("error") or res.get("answer") or "Không thể kết nối tới Trợ lý AI.",
                                "error_code": res.get("error_code"),
                                "ts": int(time.time()),
                            })
                    return self._send_json(res)

                if path == "/api/chat/clear":
                    with rt.lock:
                        rt.chat_history.clear()
                    return self._send_json({"ok": True})

                if path == "/api/upload":
                    filename = pathlib.Path(str(body.get("filename", ""))).name
                    b64 = str(body.get("content_base64", ""))
                    ext = pathlib.Path(filename).suffix.lower()
                    if ext not in (ALLOWED_TEXT_EXT | ALLOWED_IMAGE_EXT):
                        return self._send_json({"ok": False, "error": "Chỉ chấp nhận tệp .txt, .md, .png, .jpg, .jpeg."}, 400)
                    raw = base64.b64decode(b64, validate=True)
                    if not raw or len(raw) > MAX_UPLOAD_BYTES:
                        return self._send_json({"ok": False, "error": "Kích thước tệp trống hoặc vượt quá 4 MB."}, 400)
                    safe_name = f"{uuid.uuid4().hex[:8]}_{re.sub(r'[^A-Za-z0-9._-]', '_', filename)}"
                    saved = rt.uploads_dir / safe_name
                    if ext in ALLOWED_IMAGE_EXT:
                        dims = _png_dims(raw) or _jpeg_dims(raw)
                        if not dims:
                            return self._send_json({"ok": False, "error": "Tệp ảnh PNG/JPEG không hợp lệ."}, 400)
                        saved.write_bytes(raw)
                        if body.get("extract", False):
                            extract_payload = {"op": "extract_image", "image_path": str(saved)}
                            vision_override = rt._vision_llm_override()
                            if vision_override is not None:
                                extract_payload["llm"] = vision_override
                            res = rt.call_cpp_api(extract_payload, timeout_sec=300)
                            res["uploaded_path"] = safe_name
                            res["dimensions"] = {"width": dims[0], "height": dims[1]}
                            return self._send_json(res)
                        return self._send_json({"ok": True, "kind": "image", "uploaded_path": safe_name, "dimensions": {"width": dims[0], "height": dims[1]}})
                    else:
                        text = raw.decode("utf-8", errors="replace")
                        saved.write_text(text, encoding="utf-8")
                        if body.get("extract", False):
                            res = rt.call_cpp_api({"op": "extract_text", "text": text})
                            res["uploaded_path"] = safe_name
                            res["text_preview"] = text[:1000]
                            return self._send_json(res)
                        return self._send_json({"ok": True, "kind": "text", "uploaded_path": safe_name, "text": text})

                if path == "/api/benchmark/run":
                    return self._send_json(rt.run_benchmark(str(body.get("mode", "offline"))))

                if path == "/api/shutdown":
                    if body.get("token") != rt.shutdown_token:
                        return self._send_json({"ok": False, "error": "Token dừng máy chủ không hợp lệ."}, 403)
                    self._send_json({"ok": True, "message": "Đang dừng EduSchedule-Agent Web UI..."})
                    threading.Thread(target=lambda: (time.sleep(0.2), rt.server_ref.shutdown()), daemon=True).start()
                    return

                return self._send_json({"ok": False, "error": "Endpoint không tồn tại."}, 404)
            except Exception as exc:
                return self._send_json({"ok": False, "error": redact_text(str(exc))}, 400)

    return Handler


def main() -> int:
    parser = argparse.ArgumentParser(description="EduSchedule-Agent Local Web UI")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--binary", default=None)
    parser.add_argument("--run-eval", default=None)
    parser.add_argument("--data-dir", default=str(REPO_ROOT / "ui" / "runtime_data"))
    parser.add_argument("--env-file", default=str(REPO_ROOT / ".env"))
    parser.add_argument("--pid-file", default=str(REPO_ROOT / "ui" / "runtime_data" / "server.pid.json"))
    parser.add_argument("--probe", action="store_true", help="Kiem tra ket noi backend C++ va thoat")
    parser.add_argument("--stop", action="store_true", help="Dung an toan phien Web UI theo server.pid.json")
    args = parser.parse_args()

    if args.stop:
        import urllib.request
        pid_file = pathlib.Path(args.pid_file)
        if not pid_file.is_file():
            print("[THONG BAO] Khong tim thay phien EduSchedule-Agent Web UI dang chay.")
            return 0
        try:
            d = json.loads(pid_file.read_text(encoding="utf-8"))
            req = urllib.request.Request(
                d["url"] + "/api/shutdown",
                data=json.dumps({"token": d["token"]}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            urllib.request.urlopen(req, timeout=3)
            print(f"[OK] Da dung an toan may chu EduSchedule-Agent (PID {d.get('pid')}).")
            return 0
        except Exception as exc:
            print(f"[CANH BAO] Khong ket noi duoc may chu theo server.pid.json ({exc}).")
            return 0

    if args.host not in ("127.0.0.1", "localhost"):
        print("Loi bao mat: Web UI chi phep bind tren 127.0.0.1/localhost.", file=sys.stderr)
        return 1

    env_file = pathlib.Path(args.env_file)
    load_dotenv(env_file)

    ai_bin = find_executable("ai_agent", args.binary)
    if not ai_bin:
        print("Loi: Khong tim thay ai_agent.exe. Hay chay SETUP.bat truoc.", file=sys.stderr)
        return 1
    eval_bin = find_executable("run_eval", args.run_eval)

    data_dir = pathlib.Path(args.data_dir)
    data_dir.mkdir(parents=True, exist_ok=True)
    rt = AppRuntime(ai_bin, eval_bin, data_dir, env_file)

    if args.probe:
        res = rt.call_cpp_api({"op": "probe_backend"}, timeout_sec=20)
        print("Backend  :", res.get("backend", rt.backend_mode))
        print("Model    :", res.get("model", rt._active_model()))
        print("San sang :", res.get("reachable", False))
        print("Tools    :", res.get("supports_tools", False), "/ Vision:", res.get("supports_vision", False))
        print("Chi tiet :", redact_text(res.get("message") or res.get("error") or "OK"))
        return 0 if res.get("ok") else 1

    class ExclusiveHTTPServer(ThreadingHTTPServer):
        allow_reuse_address = False
        def server_bind(self):
            if hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
                self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
            super().server_bind()

    try:
        server = ExclusiveHTTPServer((args.host, args.port), make_handler(rt))
    except OSError as exc:
        print(f"Loi: Cong {args.host}:{args.port} dang duoc tien trinh khac su dung ({exc}). Hay dung tien trinh cu hoac dung --port khac.", file=sys.stderr)
        return 1
    rt.server_ref = server

    pid_file = pathlib.Path(args.pid_file)
    pid_file.parent.mkdir(parents=True, exist_ok=True)
    pid_file.write_text(
        json.dumps({
            "pid": os.getpid(),
            "host": args.host,
            "port": args.port,
            "url": f"http://{args.host}:{args.port}",
            "token": rt.shutdown_token,
            "binary": str(ai_bin),
        }, indent=2),
        encoding="utf-8",
    )

    print(f"EDUSCHEDULE_URL=http://{args.host}:{args.port}", flush=True)
    print(f"EduSchedule-Agent Web UI running on http://{args.host}:{args.port} (C++: {ai_bin})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        try:
            if pid_file.is_file():
                pid_file.unlink()
        except OSError:
            pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
