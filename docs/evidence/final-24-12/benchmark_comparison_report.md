# Báo cáo Tổng hợp Nghiệm thu Cuối cùng (`final-24-12`) & So sánh Mô hình

> **Ngày nghiệm thu:** 30/12/2026  
> **Thư mục bằng chứng:** `docs/evidence/final-24-12/`  
> **Cấu hình chạy chính thức:** Google Colab `1 × NVIDIA Tesla T4` (15 GB VRAM) · Strata `qwen4-35b-a3b` Compact (`CTX=16384`, `kv=int8`, `VISION_MODE="cpu"`, Native Tool Calling `auto`) qua HTTPS Ngrok + Basic Auth (`Tools: True / Vision: True`).

---

## 1. Bảng so sánh tổng quan: Local vs Qwen3.8 vs Qwen4

*(Mọi số liệu đều trích trực tiếp từ tệp JSON/bằng chứng đã kiểm chứng trong repo; trường không có token ghi `N/A`, không điền `0` giả.)*

| Cấu hình / Mô hình | Phạm vi đánh giá | Pass Rate | Latency TB | Steps TB | Tổng / TB Tokens | Nguồn bằng chứng |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- |
| **Local Offline** (`fake-offline` — Scripted Harness Baseline) | 10 ca chính + `BM-M05` (11 ca) | **10/10 (100%)**<br>*(11/11 — 100%)* | **7.6 ms**<br>*(7 ms / 11 ca)* | **3.00**<br>*(2.82 / 11 ca)* | `N/A` *(offline mock)* | [`local_offline/eval_summary.json`](./local_offline/eval_summary.json) |
| **Qwen3.8** (`qwen3.8:27b` — Kaggle 2×T4, Ollama) | 4 ca TB R15 (`BM-05..08`) + Vision `BM-M05` | **3/4 (75.0%)** *(R15)*<br>**1/1 (100%)** *(BM-M05)* | **14,049 ms** *(R15)*<br>**252,632 ms** *(BM-M05)* | **3.67** *(ca xong)*<br>**1.00** *(BM-M05)* | **8,702** *(3 ca R15, TB 2,901)*<br>**3,316** *(BM-M05)* | [`docs/R15.md`](../../R15.md), [`t09/trajectory_BM-M05.json`](../t09/trajectory_BM-M05.json) |
| **Qwen4 — Kaggle 2×T4** (`qwen4-35b-a3b`, `VISION_MODE="off"`) | 10 ca chính (T10) + R13 Hard (T09) | **9/10 (90.0%)** *(T10)*<br>**2/2 (100%)** *(T09 R13)* | **13,874.8 ms** *(10 ca)*<br>**25,278.5 ms** *(T09)* | **3.90** *(10 ca)* | **76,124** *(TB 7,612.4/ca)* | `d0bc1c1` (`t10_qwen4_batch`), [`t09/r13_summary.json`](../t09/r13_summary.json) |
| **Qwen4 — Colab 1×T4** (`qwen4-35b-a3b`, `VISION_MODE="cpu"` — **Batch chính thức**) | **10 ca chính** + **Vision `BM-M05`** (11 ca) | **9/10 (90.0%)** *(10 ca)*<br>**9/11 (81.8%)** *raw* | **17,675.4 ms** *(10 ca)*<br>**70,231 ms** *(BM-M05)*<br>**22,453 ms** *(11 ca)* | **3.90** *(10 ca)*<br>**1.00** *(BM-M05)*<br>**3.64** *(11 ca)* | **83,922** *(TB 8,392.2/ca)*<br>**4,030** *(BM-M05)*<br>**87,952** *(tổng 11 ca)* | [`eval_summary.json`](./eval_summary.json) |

### Nhận xét chính cho Báo cáo & Slide
1. **Độ chính xác (Pass Rate):** Qwen4-35B-A3B đạt **90.0% (9/10 ca chính)** ổn định trên cả **Colab 1×T4** và **Kaggle 2×T4** (100% nhóm Dễ 4/4, 100% nhóm Trung bình 4/4, 50% nhóm Khó 1/2 trong batch; riêng R13 live T09 đạt 2/2), cao hơn mốc **75.0% (3/4)** của Qwen3.8:27b (R15).
2. **Tốc độ (Latency):**
   - Trên 10 ca chính: Kaggle 2×T4 (**13.87 s/ca**) nhanh hơn Colab 1×T4 (**17.68 s/ca**) khoảng **21.5%** nhờ có 2 GPU T4.
   - Trên ca ảnh Vision `BM-M05`: Qwen4 Colab (`VISION_MODE="cpu"`) hoàn thành trong **70.2 s**, **nhanh gấp 3.6 lần** so với Qwen3.8:27b trên Kaggle (**252.6 s**), trích xuất đầy đủ cả 4 môn học và 4 mã phòng và không bịa giờ học.
3. **Số bước & Tokens:** Trên 8 ca PASS nhóm Dễ & Trung bình, Qwen4 hoàn thành trung bình **3.25 bước/ca** (rất sát mức **3.13 bước/ca** của Local Offline baseline). Tổng tiêu thụ token của 10 ca chính trên Colab là **83,922 tokens** (trung bình **8,392.2 tokens/ca**).

---

## 2. Bảng chi tiết 11 ca nghiệm thu chính thức (`docs/evidence/final-24-12/eval_summary.json`)

| # | Mã ca | Mức độ | Kết quả (Colab Qwen4) | Điểm | Steps | Latency (ms) | Tokens | Đối chiếu Kaggle Qwen4 (T10) | File Trajectory |
| :-: | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :--- |
| 1 | `BM-S01` | Easy | **PASS** | 1.0 | 2 | 11,304 | 3,651 | PASS (10,760 ms · 3,653 tok) | [`trajectory_BM-S01.json`](./trajectory_BM-S01.json) |
| 2 | `BM-S02` | Easy | **PASS** | 1.0 | 3 | 10,863 | 5,768 | PASS (9,740 ms · 5,768 tok) | [`trajectory_BM-S02.json`](./trajectory_BM-S02.json) |
| 3 | `BM-S03` | Easy | **PASS** | 1.0 | 3 | 15,744 | 6,114 | PASS (12,383 ms · 6,093 tok) | [`trajectory_BM-S03.json`](./trajectory_BM-S03.json) |
| 4 | `BM-S04` | Easy | **PASS** | 1.0 | 2 | 10,546 | 3,855 | PASS (8,042 ms · 3,851 tok) | [`trajectory_BM-S04.json`](./trajectory_BM-S04.json) |
| 5 | `BM-M01` | Medium | **PASS** | 1.0 | 4 | 12,693 | 7,829 | PASS (10,011 ms · 7,829 tok) | [`trajectory_BM-M01.json`](./trajectory_BM-M01.json) |
| 6 | `BM-M02` | Medium | **PASS** | 1.0 | 3 | 11,168 | 5,960 | PASS (8,708 ms · 5,966 tok) | [`trajectory_BM-M02.json`](./trajectory_BM-M02.json) |
| 7 | `BM-M03` | Medium | **PASS** | 1.0 | 5 | 30,743 | 9,641 | PASS (20,126 ms · 9,579 tok) | [`trajectory_BM-M03.json`](./trajectory_BM-M03.json) |
| 8 | `BM-M04` | Medium | **PASS** | 1.0 | 4 | 20,340 | 9,234 | PASS (14,493 ms · 9,127 tok) | [`trajectory_BM-M04.json`](./trajectory_BM-M04.json) |
| 9 | `BM-H01` | Hard | **FAIL** *(max_steps)* | 0.0 | 8 | 17,220 | 15,743 | FAIL (16,484 ms · 11,441 tok) | [`trajectory_BM-H01.json`](./trajectory_BM-H01.json) |
| 10 | `BM-H02` | Hard | **PASS** | 1.0 | 5 | 36,133 | 16,127 | PASS (28,001 ms · 12,817 tok) | [`trajectory_BM-H02.json`](./trajectory_BM-H02.json) |
| 11 | `BM-M05` | Medium *(Vision)* | **0.8** *(lệch hoa/thường UTF-8)* | 0.8 | 1 | 70,231 | 4,030 | Blocked *(VISION_MODE=off)*; Qwen3.8 PASS (252,632 ms) | [`trajectory_BM-M05.json`](./trajectory_BM-M05.json) |

### Phân tích lỗi thực tế (Failure Analysis)
- **`BM-H01` (`max_steps_reached`, 8/8 bước):** Model lãng phí 4 bước đầu (`s1, s3, s4, s5`) truyền sai tên khóa `{"action":"workspace_info"}` / `{"action":"list_files"}` hoặc `{}` thay vì `{"command":"..."}` vào `exec`, khiến cạn ngân sách 8 bước trước khi hoàn tất gọi `schedule_solver` và `conflict_checker`.
- **`BM-M05` (Vision, `score=0.8`):** Trong [`trajectory_BM-M05.json`](./trajectory_BM-M05.json), Qwen4 **đọc đúng đầy đủ 4 môn học** (`Xác suất thống kê`, `PP Lập trình hướng đối tượng`, `Mạng máy tính`, `Toán tổ hợp`) và **4 mã phòng** (`F203`, `E203`, `E206`, `PM_D202`), đồng thời **từ chối bịa giờ học**. Nguyên nhân bị trừ 2/10 tiêu chí là binary `build/release/run_eval.exe` trên nhánh local chưa rebuild sau bản vá chuẩn hóa hoa/thường UTF-8 tiếng Việt (commit `3f13604` trên `origin/main`), nên `std::tolower` ASCII không khớp `"Xác suất thống kê"` với `"XÁC SUẤT THỐNG KÊ"` và `"Mạng máy tính"` với `"MẠNG MÁY TÍNH"`. Đối chiếu với [`docs/evidence/t09/trajectory_BM-M05.json`](../t09/trajectory_BM-M05.json), ca ảnh `BM-M05` đã xác nhận **PASS 10/10** trên model Vision (`qwen3.8:27b`).

---

## 3. Biểu đồ so sánh (sẵn sàng chèn Báo cáo & Slide)

![Biểu đồ so sánh Local vs Qwen3.8 vs Qwen4](./benchmark_comparison_charts.png)

*(Tệp ảnh PNG độ phân giải cao: [`docs/evidence/final-24-12/benchmark_comparison_charts.png`](./benchmark_comparison_charts.png).)*

---

## 4. Kiểm chứng luồng Bộ nhớ cá nhân (`memory_save` → `F5` → `memory_search`) trên Web UI

Đã kiểm chứng thực tế trên Web UI (`http://127.0.0.1:8765`, dataset **`Mẫu lập lịch`** / `ui/runtime_data/demo_scheduling.db`, backend live `qwen4-35b-a3b`, `Tool Mode: native`):

1. **Lượt 1 (`memory_save`):** Gửi `"Ghi nhớ giúp tôi rằng tôi học hiệu quả nhất từ 18:00 đến 22:00."`
   - Agent gọi `memory_save` (`duration_ms: 4116`, tổng lượt `8162 ms`, `2 bước / 1 công cụ`, `status: completed`), lưu bản ghi `memory_id: "study_optimal_time"` vào SQLite.
   - Ảnh chụp màn hình (kèm `Nhật ký hoạt động`): [`webui_memory_save.png`](./webui_memory_save.png)
2. **Tải lại toàn bộ trang (`F5`):** Xóa ngữ cảnh giao diện tạm thời để kiểm chứng lưu trữ bền vững trong SQLite.
3. **Lượt 2 (`memory_search`):** Gửi `"Hãy dùng memory_search tìm khung giờ học hiệu quả nhất tôi đã lưu."`
   - Agent gọi `memory_search` (`duration_ms: 3863`, tổng lượt `9871 ms`, `2 bước / 1 công cụ`, `status: completed`), truy xuất chính xác `18:00 đến 22:00` từ `study_optimal_time`.
   - Ảnh chụp màn hình (kèm `Nhật ký hoạt động`): [`webui_memory_search.png`](./webui_memory_search.png)
4. **Đối chiếu trực tiếp bảng `memories` trong SQLite:** [`webui_memory_sqlite_verify.json`](./webui_memory_sqlite_verify.json) xác nhận 1 bản ghi khớp 100% (`study_optimal_time` · `"Người dùng học hiệu quả nhất từ 18:00 đến 22:00."` · `user_preference` · `2026-12-30T14:07:44Z`).
