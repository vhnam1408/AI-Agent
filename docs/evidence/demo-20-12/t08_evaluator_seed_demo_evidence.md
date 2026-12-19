# Bằng chứng nghiệm thu Task T08 — `seed_demo` & Đối chứng `Evaluator`

- **Người thực hiện:** Ân (`Do-Hong-An`)
- **Nhánh:** `integrate/demo` (commit `1043ee0`)
- **Ngày ghi nhận:** 20/12/2026
- **Môi trường:** Windows, CMake `4.5.1`, Ninja `1.13.2`, `g++` `16.2.0` (MSYS2 UCRT64), Python `3.15.3` / `3.14.11`
- **Build toàn dự án:** `cmake -S . -B build -G Ninja -DBUILD_TESTING=ON` và `cmake --build build` — **xanh 100%** (209/209 bước, xuất đủ `build/ai_agent.exe`, `build/harness_contract_test.exe`, `build/run_eval.exe`).

---

## 1. Kiểm thử cơ chế reset nhanh dữ liệu mẫu (`seed_demo`)

### Lệnh chạy (dùng DB & workspace tạm trong `build/`)
```powershell
'{"op":"seed_demo","scenario":"scheduling"}' | .\build\ai_agent.exe --api --db build/t08_temp_demo.db --workspace build/t08_temp_ws
'{"op":"seed_demo","scenario":"recovery"}'   | .\build\ai_agent.exe --api --db build/t08_temp_demo.db --workspace build/t08_temp_ws
```

### Kết quả đo thời gian & đối chiếu trạng thái DB qua `get_state`
| Kịch bản (`scenario`) | Exit code | Thời gian đo (`Stopwatch`) | Phản hồi JSON | Dữ liệu trong DB tạm (`get_state`) |
|---|---:|---:|---|---|
| `"scheduling"` *(khởi tạo DB mới + seed)* | `0` | **148.36 ms** (< 1s) | `{"ok":true,"scenario":"scheduling"}` | 3 task (`T_OOP_PROJ`, `T_DSA_HW`, `T_DM_REV`), 2 fixed event (`FE_LEC1`, `FE_LEC2`), 0 session, `max_daily_study_minutes = 180` |
| `"recovery"` *(reset/ghi đè DB đang có)* | `0` | **39.96 ms** (< 1s) | `{"ok":true,"scenario":"recovery"}` | 3 task (`T_UML`, `T_CODE`, `T_DSA`), 2 fixed event (`FE_OOP`, `FE_LAB`), 2 session (`S_UML_LOCKED` Planned, `S_CODE_MISSED` Missed), `max_daily_study_minutes = 240` |

### Log gốc
```text
=== SCENARIO: scheduling | exit=0 | elapsed_ms=148.36 ===
seed_demo output: {"ok":true,"scenario":"scheduling"}
DB check -> ok=True, tasks=3, fixed_events=2, planned_sessions=0, missed_sessions=0, max_daily_study_minutes=180
Task IDs: T_OOP_PROJ, T_DSA_HW, T_DM_REV
Fixed Event IDs: FE_LEC1, FE_LEC2
Study Session IDs: 
=== SCENARIO: recovery | exit=0 | elapsed_ms=39.96 ===
seed_demo output: {"ok":true,"scenario":"recovery"}
DB check -> ok=True, tasks=3, fixed_events=2, planned_sessions=1, missed_sessions=1, max_daily_study_minutes=240
Task IDs: T_UML, T_CODE, T_DSA
Fixed Event IDs: FE_OOP, FE_LAB
Study Session IDs: S_CODE_MISSED(Missed,locked=), S_UML_LOCKED(Planned,locked=)
```

### Xác nhận repo sạch
- Vị trí cài đặt: `src/agent/api_cli.cpp` (dòng 932–971).
- Chạy `git status -s` sau khi test: **trống** (exit `0`), không tạo bất kỳ file `.db` hay file tạm untracked nào trong repo.

---

## 2. Kết quả `ctest` & 4 nhóm ca đối chứng `Evaluator` bắt buộc trượt (FAIL)

### Kết quả chạy test thực tế
1. **`ctest --test-dir build --output-on-failure`** (exit `0`):
   ```text
   13/35 Test #13: harness_contract .........................   Passed    0.11 sec
   14/35 Test #14: run_eval_offline .........................   Passed    0.54 sec
   32/35 Test #32: run_eval_cli .............................   Passed    3.29 sec
   100% tests passed out of 35
   Total Test time (real) =  23.17 sec
   ```
2. **`.\build\harness_contract_test.exe`** (exit `0`):
   ```text
   [PASS] BM-05 constructed trajectories.
   [PASS] BM-06 reversed events and six invalid calendars.
   === BAT DAU KIEM THU HARNESS CONTRACT ===
   [PASS] KeywordEvaluator.
   ...
   [PASS] REM-301 FunctionalEvaluator & VLMEvaluator positive/negative tests & Strategy factory.
   === TAT CA TEST HARNESS CONTRACT DA VUOT QUA ===
   ```
3. **`python tests/run_eval_cli_test.py build/run_eval.exe benchmark/tasks.json`** (exit `0`):
   ```text
   [PASS] Tat ca ca kiem thu CLI run_eval (11 ca offline, VLM, UTF-8, live HTTP ollama, no-fallback, R15 BM-05..08, exit 0/1/2/3) da vuot qua.
   ```

### Đối chiếu 4 nhóm ca đối chứng bắt buộc `passed = false` (FAIL)
| Nhóm ca đối chứng | Kịch bản cố tình làm sai | Kết quả Evaluator | Vị trí dẫn chứng |
|---|---|---|---|
| **Ca 1 — Đáp đúng chữ nhưng thiếu/sai file** | Trả lời `"Da xuat file study.ics"` nhưng thiếu file trên ổ đĩa; 6 file `.ics` hỏng ở BM-06; sai đường dẫn/số event `.ics` | `passed == false` (`run_eval` trả `exit 2`) | `tests/harness_contract_test.cpp:540-563`, `tests/harness_contract_test.cpp:107-111`, `tests/run_eval_cli_test.py:376-377` |
| **Ca 2 — Lỗi tool hoặc giả mạo kết quả không gọi tool** | `wrongNum` trả `9999`, `fakeClaim` trả `4669` không gọi `calculator`, `toolFailed` có `tool_success = false`; `FAIL-FUNC-1` trả `999` | `passed == false` (`run_eval` báo `[FAIL]`, `exit 2`) | `tests/harness_contract_test.cpp:505-538`, `tests/run_eval_cli_test.py:267-296` |
| **Ca 3 — Thiếu dữ liệu bắt buộc hoặc thiếu bước tool** | `VLMEvaluator` thiếu ground truth hoặc thiếu phòng `F203`/`E203`; `BM-05` thiếu bước tool (`three calls`) / đảo thứ tự / `conflict_checker` fail; `BM-07` trả `"missing"`, `BM-08` sai phòng `E204` | `passed == false` (`run_eval` `reject`, `exit 2`) | `tests/harness_contract_test.cpp:678-691`, `tests/harness_contract_test.cpp:167-185`, `tests/run_eval_cli_test.py:391-398` |
| **Ca 4 — Lịch chồng giờ hoặc vi phạm thứ tự / thời lượng** | `overlap` (buổi học `2000–8000` chồng `fixed_events` `1000–5000`); `badDag` xếp `T_B` trước `T_A` vi phạm DAG; `overDaily` xếp 180 phút > `max_daily_study_minutes = 120` | `passed == false` (kèm `failure_reason` nêu rõ lỗi) | `tests/harness_contract_test.cpp:596-677` |

---

## 3. Bằng chứng Strategy Pattern (`IEvaluator`) & tách rời khỏi `AgentLoop`

- **Interface chung (`src/harness/evaluator.h:108-119`):**
  - Lớp thuần ảo `IEvaluator` định nghĩa duy nhất hàm `virtual EvaluationResult evaluate(const Trajectory&, const BenchmarkTask&) const = 0`.
- **3 chiến lược cài đặt dùng chung interface `evaluate()`:**
  - `KeywordEvaluator` (`src/harness/evaluator.h:258-267`)
  - `FunctionalEvaluator` (`src/harness/evaluator.h:319-333`)
  - `VLMEvaluator` (`src/harness/evaluator.h:750-760`)
- **Đổi Strategy động theo cấu hình task (`src/harness/evaluator.h:794-826`):**
  - `createEvaluator(evalType)` và `DispatchingEvaluator::evaluate(...)` chọn Strategy theo `task.eval_type` (`"keyword"`, `"functional"`, `"vlm"`).
- **Tách rời hoàn toàn khỏi Agent:**
  - `src/agent/agent_loop.h` → `include/agent/agent_loop.h:1-15` và `src/agent/agent_loop.cpp:1-10` **không `#include` bất kỳ header nào trong `harness/`** và không phụ thuộc vào `IEvaluator`. Việc thay đổi giữa 3 Evaluator không phải sửa bất kỳ dòng code nào của `AgentLoop`.
