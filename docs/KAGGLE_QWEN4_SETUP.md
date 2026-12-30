# Hướng dẫn Thiết lập Kaggle Qwen4-35B-A3B & Vision BM-M05 (0 GB Model Local)

Tài liệu này chốt cấu hình chuẩn của **Task T09** để cả nhóm 4 thành viên chạy **Web UI Demo**, **R13 Hard Benchmarks (`BM-H01`, `BM-H02`)**, **10 ca Benchmark chính** và **ca ảnh Vision `BM-M05`** hoàn toàn trên GPU Kaggle (`2 × NVIDIA Tesla T4`, quỹ 30h GPU/tuần/tài khoản), **không cần tải bất kỳ model nào về máy cá nhân**.

> **Quy tắc bảo mật bắt buộc:** Tuyệt đối không lưu mật khẩu, `NGROK_AUTHTOKEN`, chuỗi Basic Auth hay URL ngrok đang chạy vào mã nguồn, `.env.example`, tài liệu hoặc Git. Luôn thực hiện **Clear All Outputs** trước khi lưu/chia sẻ notebook Kaggle, và nhập mật khẩu ẩn trên PowerShell bằng `Read-Host -AsSecureString`.

---

## 1. Link Notebook Kaggle Sạch & Hướng dẫn 4 Bước Copy & Edit (Gửi Cả Nhóm)

- **Link Notebook Kaggle Qwen4 sạch (đã Clear All Outputs, 0 output ngrok cũ — bản đang hoạt động mới nhất):**
  https://www.kaggle.com/code/jassminvolynct/notebookf1e7d7b7a5

Mỗi thành viên thực hiện đúng **4 bước** sau trên tài khoản Kaggle cá nhân của mình:

1. **Bước 1 — Copy & Edit:** Mở link notebook ở trên, bấm **Copy & Edit** để tạo bản chạy riêng trên tài khoản Kaggle cá nhân (tận dụng 30h GPU/tuần riêng của từng thành viên).
2. **Bước 2 — Bật GPU T4 × 2, Internet & Secrets:** Trong thanh **Session options** bên phải, chọn **Accelerator: GPU T4 × 2**, bật **Internet: On**; vào mục **Add-ons → Secrets** bật 2 khóa `NGROK_AUTHTOKEN` và `EDUSCHEDULE_API_PASSWORD` (độ dài 8–128 ký tự).
3. **Bước 3 — Khởi chạy Strata Qwen4 + Bridge + Ngrok (Cell 01 → Cell 14):** Chạy tuần tự từ **Cell 01 đến Cell 14**:
   - Cell 04–05 tải và khởi chạy `qwen4-35b-a3b-compact` (`context=32768`, `kv=int8`, `VISION_MODE="off"`) trên 2 GPU T4 tại `127.0.0.1:8080`.
   - Cell 06–08 mở bộ chuyển đổi giao thức tại `127.0.0.1:11434` và tự kiểm chứng `capabilities: ["completion", "tools"]` + Native Tool Calling.
   - Cell 12–14 mở tunnel HTTPS Ngrok kèm **Basic Auth + Traffic Policy** (chỉ cho phép `/api/tags`, `/api/ps`, `/api/chat`, `/api/show`) và in `EDUSCHEDULE_API_BASE_URL` ở Cell 14.
4. **Bước 4 — Kết nối từ máy Local & Đóng phiên sạch:** Dán `EDUSCHEDULE_API_BASE_URL` vào `.env` hoặc biến môi trường PowerShell (xem Mục 2) và giữ tab Kaggle mở trong suốt buổi Demo/chấm bài. Khi kết thúc, chạy **Cell 15 (`stop_demo()`)** để đóng tunnel và nhớ chọn **Edit → Clear All Outputs** nếu lưu lại notebook.

---

## 2. Cấu hình PowerShell 5.1 trên Windows (An toàn, Không lộ Mật khẩu)

Chạy các lệnh sau tại thư mục gốc repository (thay `$NgrokUrl` bằng URL HTTPS gốc in ở Cell 14 — **không** thêm `/v1` hoặc `/api/chat`):

```powershell
# 1. Thiết lập URL, backend và model Qwen4
$NgrokUrl = "https://your-session-host.ngrok-free.dev"
Remove-Item Env:EDUSCHEDULE_MODEL -ErrorAction SilentlyContinue

$env:EDUSCHEDULE_UI_BACKEND   = "kaggle_remote"
$env:EDUSCHEDULE_BACKEND      = "kaggle_remote"
$env:EDUSCHEDULE_API_BASE_URL = $NgrokUrl
$env:EDUSCHEDULE_API_USERNAME = "eduschedule"
$env:EDUSCHEDULE_MODEL        = "qwen4-35b-a3b"

# 2. Nhập mật khẩu ẩn (không lưu vào lịch sử lệnh PowerShell)
$sec = Read-Host "Nhap EDUSCHEDULE_API_PASSWORD (tu Kaggle Secret)" -AsSecureString
$env:EDUSCHEDULE_API_PASSWORD = [System.Net.NetworkCredential]::new("", $sec).Password
Remove-Variable sec

# 3. Trỏ CURL_CA_BUNDLE tới tệp chứng chỉ CA hợp lệ (dành cho MSYS2 UCRT64 libcurl trên Windows)
$CaCandidates = @(
    "C:\msys64\ucrt64\etc\ssl\certs\ca-bundle.crt",
    "C:\msys64\ucrt64\ssl\certs\ca-bundle.crt",
    "C:\msys64\usr\ssl\certs\ca-bundle.crt",
    "C:\Program Files\Git\mingw64\etc\ssl\certs\ca-bundle.crt"
)
$env:CURL_CA_BUNDLE = ($CaCandidates | Where-Object { (Test-Path $_) -and ((Get-Item $_).Length -gt 0) } | Select-Object -First 1)
if (-not $env:CURL_CA_BUNDLE) { throw "Khong tim thay tep ca-bundle.crt hop le." }
```

*(Nếu dùng Web UI qua `START.bat`, bạn cũng có thể sao chép `.env.example` thành `.env` ở thư mục gốc và điền các trường tương ứng — `.gitignore` đã chặn sẵn `.env`.)*

---

## 3. Phương án Chốt cứng Chạy Ca Ảnh `BM-M05` 100% trên Kaggle (0 GB Local)

### Lý do kỹ thuật chốt phương án
- Trên `2 × Tesla T4` (30 GiB VRAM), Strata `qwen4-35b-a3b-compact` được giữ ở `VISION_MODE="off"` để dành trọn VRAM cho `context=32768`, `kv=int8` và **Native Tool Calling** ổn định trên 10 ca chính cùng 2 ca khó `BM-H01`, `BM-H02`.
- Đối với ca ảnh **`BM-M05`** (`assets/timetable.png` — chấm bằng `VLMEvaluator`), nhóm chốt cứng phương án sử dụng **Ollama `qwen3.8:27b` (`Q4_K_M`, có `vision` trong `/api/show`) chạy 100% trên Kaggle GPU T4 × 2**, hoàn toàn không tải model về máy local.

### Hai cách vận hành `BM-M05` trên Kaggle (tùy kịch bản của T10 / W01 / W03)

| Chế độ | Khi nào sử dụng | Cấu hình & Lệnh chạy |
|---|---|---|
| **Cách A — Qua Ngrok HTTPS từ máy Windows** | Khi chạy `run_eval.exe` trên máy Windows kết nối tới phiên Kaggle chạy Ollama `qwen3.8:27b` + Ngrok Basic Auth (có thể mở trên tài khoản Kaggle thứ 2 song song với phiên Qwen4) | Đặt `$env:EDUSCHEDULE_BACKEND="kaggle_remote"`, `$env:EDUSCHEDULE_MODEL="qwen3.8:27b"`, `$env:EDUSCHEDULE_API_BASE_URL=$VisionNgrokUrl`, sau đó chạy:<br>`.\build\release\run_eval.exe --mode ollama --tasks .\benchmark\tasks.json --task-id BM-M05 --model qwen3.8:27b --timeout-ms 600000 --output .\docs\evidence\demo-20-12\bm-m05` |
| **Cách B — Khép kín trong cùng 1 phiên Kaggle** | Khi gom cả R13/10 ca chính và `BM-M05` trong một phiên Kaggle duy nhất mà không cần mở tunnel ra ngoài | Sau khi chạy xong Qwen4, gọi `stop_demo()` để giải phóng 2 GPU T4, khởi chạy `ollama serve` trên `127.0.0.1:11435`, `ollama pull qwen3.8:27b`, kiểm tra `"vision" in /api/show["capabilities"]`, rồi chạy:<br>`run_eval --mode ollama --tasks benchmark/tasks.json --task-id BM-M05 --url http://127.0.0.1:11435 --model qwen3.8:27b --timeout-ms 600000 --output /kaggle/working/evidence/bm-m05` |

---

## 4. Lệnh Chạy Kiểm Chứng R13 (`BM-H01`, `BM-H02`) & Batch Benchmark (`T09` / `T10`)

### 4.1. Kiểm chứng 2 ca khó R13 (`BM-H01` Adaptive Recovery & `BM-H02` Infeasible) trên Qwen4 thật
```powershell
python .\benchmark\r13\verify_r13.py `
  --mode live `
  --app .\build\release\ai_agent.exe `
  --model qwen4-35b-a3b `
  --runs 2 `
  --timeout-ms 600000 `
  --output-dir .\docs\evidence\t09\r13_live
```

### 4.2. Chạy Batch 10 ca chính trên Qwen4 thật (phục vụ T10)
```powershell
# Chạy từng ca hoặc toàn bộ 10 ca chính với backend kaggle_remote (qwen4-35b-a3b)
.\build\release\run_eval.exe `
  --mode ollama `
  --tasks .\benchmark\tasks.json `
  --model qwen4-35b-a3b `
  --timeout-ms 300000 `
  --output .\docs\evidence\demo-20-12
```
*(Lưu ý: Nếu chạy `run_eval.exe` cho toàn bộ `tasks.json` trên phiên Qwen4 `VISION_MODE="off"`, ca `BM-M05` sẽ bị chặn an toàn bởi Capability Guard; chạy riêng `--task-id BM-M05` trên phiên Vision `qwen3.8:27b` theo Mục 3 để tách riêng tỷ lệ 10 ca chính và `BM-M05` đúng yêu cầu T10.)*

---

## 5. Khắc phục Nhanh Lỗi Thường gặp & Lưu ý Trước Khi Đóng Tag

| Triệu chứng | Nguyên nhân | Cách xử lý |
|---|---|---|
| `HTTP 401 Unauthorized` | Sai username/password Basic Auth | Đảm bảo `EDUSCHEDULE_API_USERNAME=eduschedule` và mật khẩu khớp `EDUSCHEDULE_API_PASSWORD` trong Kaggle Secrets. |
| `HTTP 403 Endpoint not allowed` | URL bị nối dư `/v1` hoặc gọi đường dẫn ngoài allowlist | Chỉ đặt `EDUSCHEDULE_API_BASE_URL` là URL gốc `https://...` (không có `/v1` ở cuối). |
| `HTTP 404` / `503` (`ERR_NGROK_3200`) | Phiên Kaggle hoặc Ngrok đã đóng | Mở lại phiên Kaggle, chạy Cell 01–14 và cập nhật `$NgrokUrl` mới. |
| Lỗi `SSL CA cert` trên Windows | `CURL_CA_BUNDLE` chưa đặt hoặc trỏ tệp rỗng | Chạy đoạn dò tìm `$env:CURL_CA_BUNDLE` ở bước 3 của Mục 2. |
| `Capability error: ... does not support vision` | Gửi ảnh (`BM-M05` / `extract_image`) vào phiên Qwen4 đang để `VISION_MODE="off"` | Chuyển sang endpoint Kaggle Vision `qwen3.8:27b` theo đúng Mục 3. |
| `ollama.com/install.sh` báo thiếu `zstd` trên Kaggle | Image Kaggle mặc định thiếu gói giải nén `zstd` | Cài trước `apt-get update -qq && apt-get install -y zstd` (hoặc cài `zstd` qua `micromamba`). |
