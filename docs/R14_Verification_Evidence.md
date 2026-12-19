# Minh chứng kiểm thử R14 / CORE-02 / TASK-18 / TASK-26

> **Mục đích:** Bổ sung đầy đủ bằng chứng log chạy thực tế và khắc phục 4 điểm phản hồi trên PR #30 / commit T04.

## 1. Bảng đối chiếu 4 tiêu chí kiểm tra

| STT | Tiêu chí | File kiểm thử | Exit code | Kết quả |
| :-: | :--- | :--- | :-: | :--- |
| 1 | Hai test CORE-02 và TASK-26 PASS | `tests/core02_skill_loader_registry_test.cpp`, `tests/task26_tool_registry_repository_test.cpp` | `0`, `0` | **PASS** (đã bổ sung đầy đủ cả 5 file test đang thiếu trên nhánh PR) |
| 2 | `ExecTool` chặn lệnh cấm và không tạo file rác | `tests/task18_exec_dag_test.cpp`, `tests/r14_easy_benchmarks_and_tools_test.cpp` | `0`, `0` | **PASS** (`rm`, `cmd`, `../` đều bị chặn; `junk_files_created=0`) |
| 3 | Hai (ba) lượt liên tiếp chọn đúng skill, không rò sang lượt sau | `tests/core02_skill_loader_registry_test.cpp` (`[Test 4]`) | `0` | **PASS** (`[Run 1]` -> `[Run 2]` -> `[Run 3]` không rò skill cũ) |
| 4 | Bốn ca dễ `S01–S04` đều đạt | `tests/r14_easy_benchmarks_and_tools_test.cpp` + `benchmark/fixtures/r14.json` | `0` | **PASS** (`S01 / task_001` .. `S04 / task_004` + oracle + failure cases) |

---

## 2. Môi trường & lệnh tái lập

- **Trình biên dịch:** `g++.exe (Rev8, Built by MSYS2 project) 15.2.0` (`-std=c++23 -Wall -Wextra`)
- **Thư viện liên kết:** `-lsqlite3 -lstdc++exp` (máy local Windows UCRT64 không cài `cmake`/`libcurl` nên biên dịch trực tiếp bằng `g++`; phần `web_search` trong `r14_easy_benchmarks_and_tools_test` dùng nhánh fallback offline stub có sẵn).
- **Lệnh build & chạy:**

```powershell
# 1. R14 (4 ca de S01-S04 + 13 tools + Exec khong tao file rac)
g++ -std=c++23 -Wall -Wextra -Iinclude -Isrc tests/r14_easy_benchmarks_and_tools_test.cpp src/agent/SkillLoader.cpp src/agent/tool_registry.cpp src/agent/agent_loop.cpp src/client/tool_parser.cpp src/harness/trajectory.cpp src/models/Task.cpp src/models/TaskRepository.cpp src/scheduler/priority_strategy.cpp src/scheduler/constraint_validator.cpp src/scheduler/scheduler.cpp src/tools/dependency_dag.cpp src/tools/ScheduleSolverTool.cpp src/tools/ConflictCheckerTool.cpp src/tools/exec_tool.cpp src/tools/file_tool.cpp src/tools/memory_tool.cpp src/tools/calculator_tool.cpp src/tools/TaskLookupTool.cpp src/tools/task_management_tool.cpp src/tools/task_decomposer.cpp src/tools/ics_exporter_tool.cpp -lsqlite3 -lstdc++exp -o build/r14_easy_benchmarks_and_tools_test.exe
.\build\r14_easy_benchmarks_and_tools_test.exe

# 2. CORE-02 (SkillLoader + ToolRegistry + Fixture + 3 luot chon skill lien tiep)
g++ -std=c++23 -Wall -Wextra -Iinclude -Isrc tests/core02_skill_loader_registry_test.cpp src/agent/SkillLoader.cpp src/agent/tool_registry.cpp src/agent/agent_loop.cpp src/client/tool_parser.cpp src/models/Task.cpp src/models/TaskRepository.cpp src/tools/file_tool.cpp src/tools/TaskLookupTool.cpp src/tools/task_management_tool.cpp src/tools/task_decomposer.cpp src/tools/dependency_dag.cpp -o build/core02_skill_loader_registry_test.exe
.\build\core02_skill_loader_registry_test.exe

# 3. TASK-26 (ToolRegistry + TaskRepository + AutoSync)
g++ -std=c++23 -Wall -Wextra -Iinclude -Isrc tests/task26_tool_registry_repository_test.cpp src/agent/tool_registry.cpp src/tools/TaskLookupTool.cpp src/tools/task_management_tool.cpp src/tools/task_decomposer.cpp src/tools/dependency_dag.cpp src/models/Task.cpp src/models/TaskRepository.cpp -o build/task26_tool_registry_repository_test.exe
.\build\task26_tool_registry_repository_test.exe

# 4. TASK-18 (ExecTool chan lenh cam + khong tao file rac + DependencyDAG)
g++ -std=c++23 -Wall -Wextra -Iinclude -Isrc tests/task18_exec_dag_test.cpp src/tools/exec_tool.cpp src/tools/dependency_dag.cpp -o build/task18_exec_dag_test.exe
.\build\task18_exec_dag_test.exe
```

---

## 3. Log chạy thực tế (nguyên văn stdout)

### 3.1. `core02_skill_loader_registry_test.exe` (`CORE02_EXIT=0`)
```text
====================================================
>>> RUNNING CORE-02 COMPREHENSIVE INTEGRATION TEST <<<
====================================================
[Test 1] SkillLoader: Loading markdown skills & Path Traversal protection...
  ✓ SkillLoader loaded 4 valid skills successfully.
  ✓ Path Traversal blocked effectively.
[Test 2] ToolRegistry: Runtime registration, Default-Deny policy & Exception safety...
  ✓ ToolRegistry Default-Deny & Exception Safety verified.
[Test 3] Fixture Pipeline: ReadFileTool -> TaskRepository -> TaskLookupTool...
  ✓ Fixture 3 courses & 10 tasks loaded and queried via TaskLookupTool successfully.
[Test 4] Skill Selection (hit/miss) & AgentLoop system prompt injection...
  [Run 1] Goal="Hay phan ra do an OOP thanh subtasks" -> injected=[task_decomposition.md] | has_task_decomposition=true | has_adaptive_recovery=false
  [Run 2] Goal="Tinh 15 + 17 giup toi" -> injected=[] (none) | leaked_previous_skill=false
  [Run 3] Goal="Toi bi lo phien hoc, can adaptive recovery" -> injected=[adaptive_recovery.md] | leaked_task_decomposition=false
  ✓ Skill keyword selection (hit/miss) and clean per-run injection verified.

>>> [CORE-02] ALL INTEGRATION TESTS PASSED 100%! <<<
CORE02_EXIT=0
```

### 3.2. `task26_tool_registry_repository_test.exe` (`TASK26_EXIT=0`)
```text
[Test 1] ToolRegistry Standardization & Exception Safety...
[Test 2] TaskLookupTool with TaskRepository Integration...
[Test 3] TaskManagementTool with TaskRepository CRUD...
[Test 4] ToolRegistry AutoSync Results to TaskRepository...

>>> ALL TASK-26 INTEGRATION TESTS PASSED SUCCESSFULLY! <<<
TASK26_EXIT=0
```

### 3.3. `task18_exec_dag_test.exe` (`TASK18_EXIT=0`)
```text
====================================================
>>> RUNNING TASK-18 EXEC & DAG SECURITY TEST <<<
====================================================
[Exec Allowed] cmd=workspace_info -> success=true | msg=C:\Users\HONGAN~1\AppData\Local\Temp\eduschedule_task18_sandbox
[Exec Blocked] cmd=rm -> success=false | msg=Command is not allowlisted: rm
[Exec Blocked] cmd=cmd -> success=false | msg=Command is not allowlisted: cmd
[Exec Blocked] path=../ -> success=false | msg=Path is outside the sandbox.
[Sandbox Clean] entries_before=1, entries_after=1, junk_files_created=0

>>> ALL TASK-18 EXEC & DAG TESTS PASSED! <<<
TASK18_EXIT=0
```

### 3.4. `r14_easy_benchmarks_and_tools_test.exe` (`exit code 0`)
```text
[Part 1] Running 4 Easy Benchmarks (Compute, Read, Write, Time) + Oracle & Failure Cases...
  ✓ S01 / task_001 (compute): PASSED + oracle verified (result.txt = 255)
  ✓ S02 / task_002 (read): PASSED + oracle verified (CSC10003, 4)
  ✓ S03 / task_003 (write): PASSED + oracle verified (study_plan.txt)
  ✓ S04 / task_004 (time): PASSED + oracle verified (300 minutes)
  ✓ Failure case A: Text-only hallucination rejected by oracle
  ✓ Failure case B: Denied write_file rejected by policy & oracle
  ✓ Failure case C: Path traversal blocked on real ToolRegistry
[Part 2] Testing 5 Core Tool Groups + 3 Extension Categories on Real ToolRegistry...
  ✓ Core 1 (exec): pass + forbidden commands blocked (rm: Command is not allowlisted: rm; cmd: Command is not allowlisted: cmd; entries_before=0, entries_after=0, junk_files_created=0)
  ✓ Core 2 (read_file / write_file): pass + failure case
  ✓ Core 3 (web_search [offline stub]): pass + failure case
  ✓ Core 4 (memory_save / memory_search): pass + failure case
  ✓ Core 5 (calculator): pass + failure case
  ✓ Extension 1 (task_lookup / task_manager): pass + failure case
  ✓ Extension 2 (schedule_solver / conflict_checker): pass + failure case
  ✓ Extension 3 (task_decomposer / ics_exporter): pass + failure case

>>> ALL TASK-R14 BENCHMARK & TOOL REGISTRY TESTS PASSED! <<<
```
