# Báo cáo Nghiệm thu Task T10 — Batch Qwen4 Thật (`v1.0-demo`) & Bàn giao Lỗi

- **Người thực hiện:** Ân (`Do-Hong-An`)
- **Ngày chạy:** 24/12/2026
- **Commit / Tag:** `main` @ `6d5ac49` (đã có tag `v1.0-demo`)
- **Backend thực tế:** Kaggle GPU `2 × Tesla T4`, Strata `qwen4-35b-a3b-compact` (`model: qwen4-35b-a3b`, `context_length: 32768`, `VISION_MODE="off"`) qua HTTPS Bridge Ngrok (URL gốc đã ẩn theo quy tắc bảo mật)
- **Môi trường local:** Windows PowerShell 5.1, MSYS2 UCRT64 `g++ 15.2.0`, `MinGW Makefiles`, `CURL_CA_BUNDLE=C:\msys64\ucrt64\etc\ssl\certs\ca-bundle.crt` (229,042 bytes)
- **Lệnh chạy thực tế:**
  ```powershell
  .\build\run_eval.exe --mode ollama --tasks .\benchmark\tasks.json --model qwen4-35b-a3b --timeout-ms 300000 --output .\docs\evidence\demo-20-12\t10_qwen4_batch
  ```
- **Lưu ý quan trọng:** `ollama_client.cpp` đọc biến môi trường trực tiếp qua `std::getenv` (không tự parse `.env`), nên đã nạp biến `EDUSCHEDULE_*` và `CURL_CA_BUNDLE` vào phiên PowerShell khi gọi `run_eval.exe`. (Khuyến nghị bổ sung vào lưu ý vận hành trên Windows: đường dẫn chứng chỉ CA thực tế trên bản MSYS2 UCRT64 của máy này là `C:\msys64\ucrt64\etc\ssl\certs\ca-bundle.crt` thay vì `C:\msys64\ucrt64\ssl\certs\ca-bundle.crt`.)

---

## 1. Kết quả Batch 10 ca chính trên Qwen4 thật (`9/10 PASS — 90.0%`)

> Tách riêng ca ảnh `BM-M05` (Mục 2) để không gộp lẫn vào tỷ lệ 10 ca chính.  
> Trong `eval_summary.json` gốc (gồm cả 11 ca), `run_eval.exe` ghi `passed_tasks: 9`, `total_tasks: 11` (`81.82%`), `average_latency_ms: 12659`, `total_tokens: 76124`. Tính riêng **10 ca chính**: **9/10 PASS (90.0%)**, tổng thời gian **138,748 ms**, độ trễ trung bình **13,874.8 ms/ca**, tổng token **76,124**.

| # | Mã ca | Độ khó | Trạng thái | Kết quả | Điểm | Số bước | Thời gian (ms) | Tokens | Chuỗi bước (tool / action) | File trajectory |
|---:|---|---|---|---:|---:|---:|---:|---:|---|---|
| 1 | `BM-S01` | easy | `completed` | **PASS** | 1.0 | 2 | 10,760 | 3,653 | `s1:calculator(ok)` → `s2:final_answer` | [`trajectory_BM-S01.json`](./t10_qwen4_batch/trajectory_BM-S01.json) |
| 2 | `BM-S02` | easy | `completed` | **PASS** | 1.0 | 3 | 9,740 | 5,768 | `s1:write_file(ok)` → `s2:read_file(ok)` → `s3:final_answer` | [`trajectory_BM-S02.json`](./t10_qwen4_batch/trajectory_BM-S02.json) |
| 3 | `BM-S03` | easy | `completed` | **PASS** | 1.0 | 3 | 12,383 | 6,093 | `s1:memory_save(ok)` → `s2:memory_search(ok)` → `s3:final_answer` | [`trajectory_BM-S03.json`](./t10_qwen4_batch/trajectory_BM-S03.json) |
| 4 | `BM-S04` | easy | `completed` | **PASS** | 1.0 | 2 | 8,042 | 3,851 | `s1:task_lookup(ok)` → `s2:final_answer` | [`trajectory_BM-S04.json`](./t10_qwen4_batch/trajectory_BM-S04.json) |
| 5 | `BM-M01` | medium | `completed` | **PASS** | 1.0 | 4 | 10,011 | 7,829 | `s1:calculator(ok)` → `s2:write_file(ok)` → `s3:read_file(ok)` → `s4:final_answer` | [`trajectory_BM-M01.json`](./t10_qwen4_batch/trajectory_BM-M01.json) |
| 6 | `BM-M02` | medium | `completed` | **PASS** | 1.0 | 3 | 8,708 | 5,966 | `s1:memory_search(ok)` → `s2:calculator(ok)` → `s3:final_answer` | [`trajectory_BM-M02.json`](./t10_qwen4_batch/trajectory_BM-M02.json) |
| 7 | `BM-M03` | medium | `completed` | **PASS** | 1.0 | 5 | 20,126 | 9,579 | `s1:task_lookup(ok)` → `s2:exec(FAIL)` → `s3:schedule_solver(ok)` → `s4:conflict_checker(ok)` → `s5:final_answer` | [`trajectory_BM-M03.json`](./t10_qwen4_batch/trajectory_BM-M03.json) |
| 8 | `BM-M04` | medium | `completed` | **PASS** | 1.0 | 4 | 14,493 | 9,127 | `s1:schedule_solver(ok)` → `s2:conflict_checker(ok)` → `s3:ics_exporter(ok)` → `s4:final_answer` | [`trajectory_BM-M04.json`](./t10_qwen4_batch/trajectory_BM-M04.json) |
| 9 | `BM-H01` | hard | `max_steps_reached` | **FAIL** | 0.0 | 8 | 16,484 | 11,441 | `s1:exec(FAIL)` → `s2:task_lookup(ok)` → `s3..s6:memory_search(count=0)` → `s7:schedule_solver(ok)` → `s8:conflict_checker(ok)` | [`trajectory_BM-H01.json`](./t10_qwen4_batch/trajectory_BM-H01.json) |
| 10 | `BM-H02` | hard | `completed` | **PASS** | 1.0 | 5 | 28,001 | 12,817 | `s1:schedule_solver(Infeasible)` → `s2:task_lookup(ok)` → `s3:conflict_checker(FAIL)` → `s4:conflict_checker(FAIL,loop_warning)` → `s5:final_answer` | [`trajectory_BM-H02.json`](./t10_qwen4_batch/trajectory_BM-H02.json) |

- **File tổng hợp gốc:** [`eval_summary.json`](./t10_qwen4_batch/eval_summary.json)
- **Thư mục bằng chứng:** `docs/evidence/demo-20-12/t10_qwen4_batch/` (đủ `eval_summary.json` và 11 file `trajectory_*.json`).

---

## 2. Trạng thái & Kết quả riêng của ca ảnh `BM-M05` (tách khỏi 10 ca chính)

| Mã ca | Độ khó | Model phiên chạy | Trạng thái | Kết quả | Điểm | Số bước | Thời gian (ms) | File trajectory |
|---|---|---|---|---|---:|---:|---:|---|
| `BM-M05` | medium (`vlm`) | `qwen4-35b-a3b` (`VISION_MODE="off"`) | `llm_error` | **BLOCKED (Capability Guard)** | 0.0 | 1 | 501 | [`trajectory_BM-M05.json`](./t10_qwen4_batch/trajectory_BM-M05.json) |

- **Lý do thực tế trong trajectory (`step_id: 1`, `terminal_status: "llm_error"`):**
  > `InvalidRequest: Capability error: model/backend 'qwen4-35b-a3b' does not support vision (capabilities exclude 'vision'). Do not send images to a vision-disabled provider; use a vision-capable model such as moondream or enable vision on the backend.`
- **Đánh giá:** Cơ chế **Capability Guard** hoạt động đúng thiết kế — chặn an toàn ngay ở bước 1 (501 ms, không tốn token) thay vì gửi ảnh `assets/timetable.png` sang phiên Qwen4 `VISION_MODE="off"`. Ca này **chưa được chấm trên model Vision** trong phiên chạy này.
- **Hướng dẫn chạy riêng `BM-M05` với Vision (`qwen3.8:27b`) theo [`docs/KAGGLE_QWEN4_SETUP.md`](../../KAGGLE_QWEN4_SETUP.md) (Mục 3):**
  - **Cách A — Qua Ngrok HTTPS từ máy Windows** (mở notebook Kaggle Ollama `qwen3.8:27b` trên phiên riêng/tài khoản thứ 2):
    ```powershell
    $env:EDUSCHEDULE_BACKEND = "kaggle_remote"
    $env:EDUSCHEDULE_MODEL = "qwen3.8:27b"
    $env:EDUSCHEDULE_API_BASE_URL = "<URL_HTTPS_PHIEN_KAGGLE_VISION>"
    .\build\run_eval.exe --mode ollama --tasks .\benchmark\tasks.json --task-id BM-M05 --model qwen3.8:27b --timeout-ms 600000 --output .\docs\evidence\demo-20-12\bm-m05
    ```
  - **Cách B — Khép kín trong cùng 1 phiên Kaggle** (sau khi chạy `stop_demo()`, chạy `ollama serve` trên `127.0.0.1:11435`, `ollama pull qwen3.8:27b`, kiểm tra `"vision"` trong `/api/show["capabilities"]`):
    ```bash
    run_eval --mode ollama --tasks benchmark/tasks.json --task-id BM-M05 --url http://127.0.0.1:11435 --model qwen3.8:27b --timeout-ms 600000 --output /kaggle/working/evidence/bm-m05
    ```

---

## 3. Danh sách lỗi còn sót bàn giao cho Huy (T11) & Nam (W01)

### 3.1. Ca trượt (`passed=false`) trong 10 ca chính

#### **`BM-H01` — Hard 1 (Adaptive Recovery)**
- **Trạng thái cuối:** `max_steps_reached` (`steps=8/8`, `score=0.0`, `total_time_ms=16484`, `total_tokens=11441`)
- **Bước sai đầu tiên:** **`step_id: 1`**
  - **Tool call:** `exec` với `args: "{}"`
  - **Output:** `tool_success: false` — `"Expected JSON object with a string command."` (`latency_ms: 8157`, `tokens_used: 2369`)
- **Các bước lãng phí tiếp theo (`step_id: 3..6`):**
  - Model gọi liên tiếp 4 lần `memory_search` để dò tìm `S_CODE_MISSED`, `F_CLASS`, `F_LAB`, `S_UML_LOCKED` (dữ liệu lịch vốn nằm trong `schedule_solver`, không nằm trong SQLite `memories`), tất cả trả về `{"count":0,...}`.
- **Lý do lỗi (`failure_reason`):** `"Dung vi da dat gioi han 8 buoc."`
  - Đáng chú ý: Ở **`step_id: 7`**, model **ĐÃ** gọi đúng `schedule_solver({"missed_session_id":"S_CODE_MISSED","operation":"recovery_preview"})` → `tool_success: true`, `status: "Scheduled"`, `committed: false`, `requires_confirmation: true`, phục hồi đủ 90 phút cho `T_CODE`, giữ nguyên `S_UML_LOCKED`, `S_CODE_MISSED`, `F_CLASS`, `F_LAB`.
  - Ở **`step_id: 8`**, model **ĐÃ** gọi đúng `conflict_checker({})` → `tool_success: true`, `"No schedule conflicts found. Burnout score: 12/100"`.
  - Tuy nhiên do đã tiêu tốn **5/8 bước** ở `s1` (`exec({})`) và `s3..s6` (`memory_search`), Agent chạm trần `max_steps=8` ngay trước khi kịp xuất `final_answer`.
- **Gợi ý xử lý cho Huy (T11) / Nam (W01):**
  1. Bổ sung chỉ dẫn rõ trong system prompt / skill `scheduling`: khi cần xem hoặc phục hồi phiên học bị bỏ lỡ (`missed_session_id`, `fixed_events`, `locked session`), gọi thẳng `schedule_solver(operation="recovery_preview", ...)` — **không** dùng `exec` rỗng và **không** dò `memory_search` cho session/fixed event.
  2. Có thể cân nhắc giữ `max_steps=8` sau khi tinh chỉnh prompt (khi bỏ 5 bước thừa, `BM-H01` chỉ cần **3 bước**: `schedule_solver` → `conflict_checker` → `final_answer`).

### 3.2. Ca chặn an toàn (không tính lỗi logic Agent)

#### **`BM-M05` — Medium 5 (Vision `assets/timetable.png`)**
- **Bước dừng đầu tiên:** `step_id: 1`, `terminal_status: "llm_error"`, `tool: ""`
- **Output:** `InvalidRequest: Capability error: model/backend 'qwen4-35b-a3b' does not support vision (capabilities exclude 'vision')...`
- **Bàn giao:** Không sửa code Guard; trưởng nhóm/nhóm chạy riêng `--task-id BM-M05` trên phiên Kaggle Vision `qwen3.8:27b` theo Mục 2 để chốt kết quả Vision riêng biệt.

### 3.3. Quan sát phụ trên 2 ca đã PASS (khuyến nghị tối ưu cho T11 / W01)

| Mã ca | Bước phát sinh | Hiện tượng ghi nhận trong trajectory | Tác động & Đề xuất |
|---|---|---|---|
| `BM-M03` *(PASS, 5 bước)* | `step_id: 2` | Gọi song song `exec` với `args: "{}"` → `"Expected JSON object with a string command."` (`tool_success: false`). | Tương tự `step_id: 1` ở `BM-H01`; làm tốn 1 bước. Nên làm rõ mô tả tool `exec` (hoặc loại khỏi ngữ cảnh nếu không cần khi lập lịch). |
| `BM-H02` *(PASS, 5 bước)* | `step_id: 3` & `step_id: 4` | Sau khi `schedule_solver` trả `Infeasible` ở `s1`, model vẫn gọi `conflict_checker({})` 2 lần (`"Run schedule_solver before conflict_checker"`, `loop_warning: true` ở `s4`) rồi mới trả `final_answer` rất chính xác ở `s5`. | Không trượt, nhưng kéo tổng thời gian lên 28,001 ms và 12,817 tokens. Nên ghi rõ trong hướng dẫn: nếu `schedule_solver` trả `Infeasible`, **không** gọi `conflict_checker`. |

---

## 4. Xác nhận Tuân thủ Bảo mật & Vệ sinh Repo

- File `.env` chỉ lưu cục bộ và bị `.gitignore:72:.env` chặn hoàn toàn (không xuất hiện trong `git status -s`).
- Không sửa bất kỳ file code C++/Python nào trong `src/`, `tests/`, `benchmark/`.
- Không ghi mật khẩu API, `NGROK_AUTHTOKEN`, chuỗi Basic Auth hay URL Ngrok hoạt động vào báo cáo này hoặc các file trajectory/summary.
- Các file `benchmark_task.db` trong `t10_qwen4_batch/workspaces/*/` bị `*.db` trong `.gitignore` bỏ qua, không được đưa lên Git.
- Không tự ý chạy `git commit` hay `git push`.
