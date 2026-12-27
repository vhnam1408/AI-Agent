# Bằng chứng Nghiệm thu Task W01 (Vision Ctrl+V, Chat Guard, BUG-05/06 & U01)

- **Người thực hiện:** Võ Hoàng Nam
- **Ngày hoàn thiện:** 25–26/12/2026

## 1. Hạng mục đã hoàn thành & kiểm chứng

1. **Dán ảnh `Ctrl+V` & trích xuất thời khóa biểu qua Kaggle Vision (`op: "extract_image"`):**
   - Hỗ trợ dán ảnh trực tiếp từ clipboard (`Ctrl+V` / sự kiện `paste`) tại Tab *Nhiệm vụ & Trích xuất* (`ui/static/app.js`, `ui/static/index.html`).
   - Định tuyến tự động `EDUSCHEDULE_VISION_BASE_URL` / `EDUSCHEDULE_VISION_MODEL` (`qwen3.8:27b`) trong `ui/server.py` và `src/agent/api_cli.cpp`.
   - Notebook Kaggle Vision chuẩn sạch (Ngrok v3 Basic Auth + Traffic Policy): `docs/kaggle_vision_qwen38_ngrok.ipynb`.
   - **Ảnh minh chứng trích xuất thật 6/6 mục từ `assets/timetable_w01_sample.png`:** [01_vision_extract_table.jpg](./01_vision_extract_table.jpg).
   - **Ảnh xác nhận lưu SQLite (đã bấm F5 tải lại trang, `Tổng nhiệm vụ = 4`, đúng hạn `30/12/2026 23:59`):** [02_saved_sqlite.png](./02_saved_sqlite.png).

2. **Chặn nuốt ảnh ngầm ở Tab Trợ lý AI khi model tắt Vision:**
   - Chặn ngay khi chọn tệp ảnh hoặc dán `Ctrl+V` vào khung chat ở `ui/static/app.js` và bảo vệ phía backend ở `ui/server.py` (`/api/chat`).
   - **Ảnh minh chứng chặn ảnh (toast đỏ ở Tab Trợ lý AI):** [03_chat_block_image.png](./03_chat_block_image.png).

3. **Đóng lỗi tồn đọng từ T10 / T11 (`BUG-05`, `BUG-06`) & UX nhập giờ 24h:**
   - **`BUG-05`:** Bổ sung `ExecTool::schema()` (`required: ["command"]`), sửa `skills/adaptive_recovery.md`, `ScheduleSolverTool::description()` và `AgentLoop::buildSystemPrompt()` để tránh gọi thừa `exec({})`, `memory_search` và `conflict_checker` khi `Infeasible`.
   - **`BUG-06`:** Bổ sung trường top-level `local_time_summary_utc_plus_7` (`YYYY-MM-DD HH:MM+07:00`) trong `ScheduleSolverTool.cpp` để Agent báo đúng giờ Việt Nam (`UTC+07:00`) mà vẫn giữ nguyên 100% tương thích JSON cũ.
   - **Kiểm chứng tự động:**
     - Toàn bộ **36/36 CTest PASS (100%)**: [ctest.log](./ctest.log).
     - `BM-H01` offline PASS (`3 steps`, `score=1.0`): [offline_h01/eval_summary.json](./offline_h01/eval_summary.json).
     - `BM-H02` offline PASS (`2 steps`, `score=1.0`): [offline_h02/eval_summary.json](./offline_h02/eval_summary.json).

4. **Hoàn thiện sơ đồ U01 đúng chuẩn `sequenceDiagram` (nền tối `#1e1e1e`, độ phân giải cao):**
   - `docs/uml/seq_agent_nam.mmd` + `docs/uml/seq_agent_nam.png` (đủ nhánh lỗi mạng & dừng lặp).
