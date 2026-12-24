# EduSchedule-Agent Web UI

Giao diện Web cục bộ cho **EduSchedule-Agent** chạy tại `http://127.0.0.1:8765`, kết nối trực tiếp tới backend C++ thật (`ai_agent.exe --api` và `run_eval.exe`).

## Kiến trúc tích hợp (Thin Adapter → Real C++ Backend)

- **Browser (`ui/static/index.html`, `styles.css`, `app.js`)**: Giao diện 5 tab (Tổng quan, Trợ lý AI, Nhiệm vụ & Trích xuất, Lịch học & Xuất ICS, Phục hồi & Giả định) + Advanced Drawer (Agent Monitor & Benchmark Viewer).
- **Python Local Adapter (`ui/server.py`)**: Chỉ dùng thư viện chuẩn Python (`http.server`, `subprocess`, `json`), bind độc quyền trên `127.0.0.1`, redact bí mật/token, kiểm tra upload hợp lệ và chuyển tiếp toàn bộ nghiệp vụ sang tiến trình C++.
- **C++ Backend (`build/release/ai_agent.exe --api` & `run_eval.exe`)**: Thực thi 100% logic cốt lõi:
  - `SqliteTaskRepository`: Lưu bền vững Tasks, Dependencies, Memories, FixedEvents, StudySessions (`Planned`/`Completed`/`Missed`/`Locked`), `recovered_from_session_id` và `DailyStudyWindow` bằng giao dịch nguyên tử.
  - `Scheduler` + `ConstraintValidator` + `ConflictCheckerTool`: Lập lịch ràng buộc (`max_daily_study_minutes`, DAG phụ thuộc, lịch cố định, phiên khóa, deadline) và Adaptive Recovery.
  - `ICSExporterTool`: Xuất tệp `.ics` chuẩn RFC 5545 theo 3 phạm vi (`all`, `fixed_events`, `study_sessions`, múi giờ `Asia/Ho_Chi_Minh`).
  - `AgentLoop` + `ToolRegistry` + `SkillLoader` + `DeadlineExtractor` + `OllamaClient`: Điều phối công cụ AI thật (Local Ollama / Kaggle Qwen4-35B-A3B). Không giả lập trả lời khi ngoại tuyến.
  - `HarnessRunner` + `FunctionalEvaluator` + `VLMEvaluator` (`run_eval.exe`): Chạy và chấm bộ benchmark chính thức.

## Khởi chạy nhanh (Windows 11 + MSYS2 GCC 16)

1. Chạy `SETUP.bat` tại thư mục gốc `AI-Agent\` để biên dịch `build\release\ai_agent.exe` và `build\release\run_eval.exe`.
2. Chạy `START.bat` để mở ứng dụng tại `http://127.0.0.1:8765`.
3. Kiểm tra kết nối AI (Ollama / Kaggle Qwen4) bằng `CHECK_CONNECTION.bat` hoặc trực tiếp trên Tab **Tổng quan**.
4. Chạy `STOP.bat` để dừng an toàn đúng tiến trình máy chủ của ứng dụng (xác thực qua `server.pid.json` token, không dừng nhầm tiến trình khác).

## An toàn & Quyền riêng tư

- Chỉ lắng nghe trên `127.0.0.1` (localhost).
- Không ghi hoặc in mật khẩu, `Basic Auth`, token hay nội dung nhạy cảm của `.env` ra giao diện hoặc log.
- Kết nối Kaggle Remote yêu cầu `https://` và không tắt xác thực TLS.
- Mọi dữ liệu mẫu (`Mẫu lập lịch`, `Mẫu phục hồi`) dùng tệp SQLite cô lập (`demo_scheduling.db`, `demo_recovery.db`), tách biệt hoàn toàn khỏi `primary.db`.
- Chế độ **What-If Sandbox** chạy hoàn toàn trong RAM C++ và tuyệt đối không ghi xuống SQLite.
