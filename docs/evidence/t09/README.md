# Bằng chứng Nghiệm thu Task T09 (Kaggle Qwen4 & Vision BM-M05)

## 1. Notebook Kaggle sạch & Hướng dẫn 4 bước Copy & Edit
- **Link Notebook Kaggle Qwen4 sạch (0 output, không lộ URL ngrok cũ):**  
  https://www.kaggle.com/code/jassminvo211/ai-agent-ngrok
- **Hướng dẫn 4 bước Copy & Edit + Cấu hình `BM-M05` trên Kaggle:** [docs/KAGGLE_QWEN4_SETUP.md](../../KAGGLE_QWEN4_SETUP.md) và [.env.example](../../../.env.example).

## 2. Kết quả chạy `benchmark/r13/verify_r13.py` trên Qwen4 thật (`qwen4-35b-a3b-compact`, Kaggle 2×T4)
- **Log & tổng hợp:** [h01-h02.log](./h01-h02.log), [r13_summary.json](./r13_summary.json)
- **`BM-H01` (Adaptive Recovery):** **PASS** (`30.373 ms`, `7.753 tokens`) — bảo toàn `S_UML_LOCKED` và `S_CODE_MISSED`, bù đủ `90 phút` cho `T_CODE` không vi phạm hạn nộp và DAG ([trajectory_BM-H01.json](./trajectory_BM-H01.json)).
- **`BM-H02` (Infeasible Schedule):** **PASS** (`20.184 ms`, `7.630 tokens`) — báo `Infeasible`, nêu rõ `T_PREP` thiếu `90 phút` và `T_SUBMIT` thiếu `120 phút`, không tự bịa buổi học hay dời deadline ([trajectory_BM-H02.json](./trajectory_BM-H02.json)).

## 3. Chốt phương án Vision `BM-M05` 100% trên Kaggle (`qwen3.8:27b` Vision, 0 GB local)
- **Quỹ đạo trích xuất thực tế trên Kaggle 2×T4:** [trajectory_BM-M05.json](./trajectory_BM-M05.json) (`qwen3.8:27b`, `3.316 tokens`) nhận diện đầy đủ các môn học (`Xác Suất Thống Kê`, `PP Lập Trình Hướng Đối Tượng`, `Mạng Máy Tính`, `Toán Tổ Hợp`) và 4 mã phòng (`F203`, `E203`, `E206`, `PM_D202`) từ `assets/timetable.png`.
- **Khắc phục lỗi chấm UTF-8 tiếng Việt:** Đã nâng cấp `eval_detail::containsIgnoreCase` trong `src/harness/evaluator.h` hỗ trợ chuẩn hóa chữ hoa/thường Unicode UTF-8 tiếng Việt (thay vì chỉ ASCII `std::tolower`), giúp `VLMEvaluator` chấm chính xác `"Xác Suất Thống Kê"` khớp `"XÁC SUẤT THỐNG KÊ"` và `"Mạng Máy Tính"` khớp `"MẠNG MÁY TÍNH"` đạt `10/10` (`score = 1.0`, **PASS**), có unit test hồi quy trong `tests/harness_contract_test.cpp`.
