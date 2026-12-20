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
| **Ca 3 — DB thiếu dòng bắt buộc hoặc thiếu bước tool** | Xóa thật dòng `uml-02` khỏi bảng `memories` trong SQLite (giữ nguyên truy vấn `CS202-UML`, `limit=1`); ngoài ra `VLMEvaluator` thiếu ground truth/phòng `F203`/`E203`; `BM-05` thiếu bước tool (`three calls`) | `passed == false` (`run_eval` trả `exit 2`) | Đối chứng thực tế bên dưới; `tests/harness_contract_test.cpp:167-185`, `678-691`; `tests/run_eval_cli_test.py:391-398` |
| **Ca 4 — Lịch chồng giờ hoặc vi phạm thứ tự / thời lượng** | `overlap` (buổi học `2000–8000` chồng `fixed_events` `1000–5000`); `badDag` xếp `T_B` trước `T_A` vi phạm DAG; `overDaily` xếp 180 phút > `max_daily_study_minutes = 120` | `passed == false` (kèm `failure_reason` nêu rõ lỗi) | `tests/harness_contract_test.cpp:596-677` |

### Bổ sung đối chứng Ca 3: Xóa thật dòng `uml-02` trong DB SQLite (`BM-07`)

- **Fixture DB chuẩn của `BM-07`** (`benchmark/fixtures/bm07_memory.sql`): bảng `memories` gồm 2 bản ghi `uml-01` (`estimated_minutes=100 actual_minutes=90`) và `uml-02` (`estimated_minutes=120 actual_minutes=150`).
- **Kiểm chứng `BM-07` gốc trên `build/run_eval.exe`:**
  ```powershell
  .\build\run_eval.exe --tasks benchmark/fixtures/r15.json --task-id BM-07 --output build/t08_bm07_tmp/out_r15
  ```
  ```text
  exit=0
  [1/1] [PASS] BM-07 (medium) status=completed steps=4 score=1
  summary: {"passed": true, "score": 1.0, "feedback": "BM-07 verified", "failure_reason": ""}
  ```
- **Kiểm chứng 2 lượt PASS / FAIL khi xóa dòng `uml-02` khỏi DB SQLite tạm (`build/t08_bm07_tmp/t08_bm07_test.db`):**
  - Vì `R15Agent` nạp cứng từ `benchmark/fixtures/bm07_memory.sql`, ta tạo DB tạm `build/t08_bm07_tmp/t08_bm07_test.db` từ đúng file SQL đó, đọc các dòng đang có trong SQLite nạp vào `setup.memories` để `run_eval.exe` khởi tạo SQLite `benchmark_task.db` thật cho `MemorySearchTool`, giữ nguyên câu truy vấn `memory_search(query="CS202-UML", limit=1)` và `final_answer` (`uml-02`, `1.25`, `113`) ở cả 2 lượt.
  - **Lượt 1 — Đối chiếu PASS (DB tạm có đủ `uml-01` và `uml-02`):**
    ```powershell
    .\build\run_eval.exe --mode offline --tasks build/t08_bm07_tmp/bm07_pass.json --output build/t08_bm07_tmp/out_pass
    ```
    ```text
    DB rows: [('uml-01', 'CS202-UML estimated_minutes=100 actual_minutes=90', 'course', 'CS202-UML'), ('uml-02', 'CS202-UML estimated_minutes=120 actual_minutes=150', 'course', 'CS202-UML')]
    exit=0
    [1/1] [PASS] BM-07-DB (medium) status=completed steps=4 score=1
    Passed 1/1 (100%)
    memory_search result: {"count":1,"query":"CS202-UML","results":[{"content":"CS202-UML estimated_minutes=120 actual_minutes=150","created_at_utc":"2026-12-20T03:56:53Z","memory_id":"uml-02","score":80.0,"source_id":"CS202-UML","source_type":"course"}]}
    eval_summary result: {"passed": true, "score": 1.0, "feedback": "Đạt tất cả tiêu chí kiểm chứng chức năng (6/6).", "failure_reason": ""}
    ```
  - **Lượt 2 — Đối chứng FAIL (chạy `DELETE FROM memories WHERE memory_id = 'uml-02'` bằng Python `sqlite3`, xác nhận DB chỉ còn `uml-01`, chạy lại y nguyên lệnh `run_eval.exe`):**
    ```powershell
    .\build\run_eval.exe --mode offline --tasks build/t08_bm07_tmp/bm07_fail.json --output build/t08_bm07_tmp/out_fail
    ```
    ```text
    DB rows after DELETE: [('uml-01', 'CS202-UML estimated_minutes=100 actual_minutes=90', 'course', 'CS202-UML')]
    exit=2
    [1/1] [FAIL] BM-07-DB (medium) status=completed steps=4 score=0.833333 reason=Tool 'memory_search' output missing 'uml-02'
    Passed 0/1 (0%)
    memory_search result: {"count":1,"query":"CS202-UML","results":[{"content":"CS202-UML estimated_minutes=100 actual_minutes=90","created_at_utc":"2026-12-20T03:56:54Z","memory_id":"uml-01","score":80.0,"source_id":"CS202-UML","source_type":"course"}]}
    eval_summary result: {"passed": false, "score": 0.8333333333333334, "feedback": "Chưa đạt đủ tiêu chí chức năng (5/6).", "failure_reason": "Tool 'memory_search' output missing 'uml-02'"}
    ```
  - **Kết luận Ca 3:** Dù câu trả lời cuối của Agent vẫn giữ nguyên chữ `uml-02`, `1.25`, `113`, khi bản ghi `uml-02` bị xóa khỏi SQLite thì `memory_search` chỉ trả về `uml-01` và `FunctionalEvaluator` lập tức đánh **FAIL** (`passed=false`, `exit 2`).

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
