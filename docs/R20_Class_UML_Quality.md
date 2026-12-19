# Báo cáo Kiến trúc OOP, Class UML & Kiểm định Chất lượng (R20)

> **Phụ trách:** Trần Hồng Anh (`R20`)  
> **Phạm vi:** Tổng hợp Class Diagram toàn hệ thống (bản tổng quan + 3 bản Zoom chi tiết), giải trình LSP, 4 Design Patterns bắt buộc, Ownership/RAII, kiểm tra lỗi/leak trên luồng chính và đối chiếu đóng góp Git theo người thật.

---

## 1. Sơ đồ lớp tổng quan toàn hệ thống (Overview Class Diagram)

> Lưu ý: Sơ đồ dưới đây phản ánh chính xác các lớp, giao diện và quan hệ hiện hữu trong mã nguồn `include/` và `src/`.

```mermaid
classDiagram
    direction TB

    namespace Client_Layer {
        class LLMClient {
            <<interface>>
            +chat(messages) LLMResult
            +set_config(config) void
            +get_config() LLMConfig
        }
        class OllamaClient {
            -curl_handle_ : CurlHandle
            +chat(messages) LLMResult
        }
    }

    namespace Agent_Core {
        class AgentLoop {
            <<abstract>>
            #llm_client_ : shared_ptr~LLMClient~
            #tool_registry_ : ToolRegistry*
            #loop_detector_ : LoopDetector
            #step_hook_ : StepHook
            +run(user_goal) string
            #think(step, obs) optional~AgentDecision~
            #act(decision) ToolResult
        }
        class ToolRegistry {
            -tools_ : map~string, unique_ptr~ITool~~
            -taskRepository_ : shared_ptr~ITaskRepository~
            +registerTool(tool) void
            +allowTool(name) void
            +denyTool(name) void
            +execute(name, input) ToolResult
        }
        class ITool {
            <<interface>>
            +name() string_view
            +description() string_view
            +schema() string_view
            +execute(input) ToolResult
        }
        class SkillLoader {
            +load(filename) optional~Skill~
            +loadAll() map~string, Skill~
            +selectSkills(query, maxResults) vector~Skill~
        }
        class LoopDetector {
            +recordAndCheck(signature) LoopCheckResult
            +reset() void
        }
    }

    namespace Domain_And_Repo {
        class ITaskRepository {
            <<interface>>
            +add(task) bool
            +findById(id) optional~Task~
            +findAll() vector~Task~
            +update(task) bool
            +remove(id) bool
        }
        class InMemoryTaskRepository
        class SqliteTaskRepository {
            -db_ : unique_ptr~sqlite3, DbDeleter~
        }
        class Task
        class DependencyDAG
    }

    namespace Scheduler_Layer {
        class Scheduler {
            -validator_ : shared_ptr~ConstraintValidator~
            -priorityStrategy_ : shared_ptr~PriorityStrategy~
            +createProposal(req) SchedulingResult
            +createRecoveryProposal(req) SchedulingResult
        }
        class ConstraintValidator
        class PriorityStrategy {
            <<interface>>
            +evaluate(task, now) PriorityScore
        }
        class UrgencySlackPriorityStrategy
    }

    namespace Harness_Layer {
        class HarnessRunner {
            -environment_ : shared_ptr~IEnvironment~
            -evaluator_ : shared_ptr~IEvaluator~
            +runTask(agent, task) BenchmarkResult
            +runBatch(agent, tasks) BatchSummary
        }
        class IEnvironment {
            <<interface>>
            +isPathAllowed(path) bool
        }
        class NativeEnvironment
        class SandboxEnvironment
        class IEvaluator {
            <<interface>>
            +evaluate(trajectory, task) EvaluationResult
        }
        class KeywordEvaluator
        class FunctionalEvaluator
        class VLMEvaluator
        class Trajectory
    }

    LLMClient <|.. OllamaClient
    AgentLoop o-- LLMClient : "shared_ptr"
    AgentLoop --> ToolRegistry : "borrows*"
    AgentLoop *-- LoopDetector
    ToolRegistry *-- ITool : "owns unique_ptr"
    ToolRegistry o-- ITaskRepository : "shared_ptr"

    ITaskRepository <|.. InMemoryTaskRepository
    ITaskRepository <|.. SqliteTaskRepository
    ITaskRepository ..> Task
    DependencyDAG ..> Task

    PriorityStrategy <|.. UrgencySlackPriorityStrategy
    Scheduler o-- ConstraintValidator : "shared_ptr"
    Scheduler o-- PriorityStrategy : "shared_ptr"

    IEnvironment <|.. NativeEnvironment
    IEnvironment <|.. SandboxEnvironment
    IEvaluator <|.. KeywordEvaluator
    IEvaluator <|.. FunctionalEvaluator
    IEvaluator <|.. VLMEvaluator
    HarnessRunner o-- IEnvironment : "shared_ptr"
    HarnessRunner o-- IEvaluator : "shared_ptr"
    HarnessRunner ..> AgentLoop : "attaches StepHook"
    HarnessRunner ..> Trajectory : "exports JSON"
```

---

## 2. Các bản Class Diagram phóng to (Zoom Views)

### 2.1. Zoom 1 — Agent Core, LLM Client & SkillLoader

```mermaid
classDiagram
    class LLMClient {
        <<interface>>
        +~LLMClient()
        +chat(messages : vector~ChatMessage~) LLMResult*
        +set_config(config : LLMConfig) void*
        +get_config() LLMConfig*
    }
    class OllamaClient {
        -config_ : LLMConfig
        -curl_ : CurlHandle
        +OllamaClient()
        +OllamaClient(config : LLMConfig)
        +chat(messages) LLMResult
    }
    class CurlGlobalGuard {
        +CurlGlobalGuard()
        +~CurlGlobalGuard()
    }
    class AgentLoop {
        #llm_client_ : shared_ptr~LLMClient~
        #max_steps_ : int
        #loop_detector_ : LoopDetector
        #history_ : vector~ChatMessage~
        #step_hook_ : StepHook
        #tool_registry_ : ToolRegistry*
        #last_result_ : AgentRunResult
        +setStepHook(hook : StepHook) void
        +setToolRegistry(registry : ToolRegistry&) void
        +run(user_goal : string_view) string
        #onStart(user_goal) void
        #observe(input) string
        #think(step, observation) optional~AgentDecision~
        #act(decision) ToolResult
        #isTerminal(decision, step) bool
        #onFinished(final_answer) void
        #parseDecision(raw_text) AgentDecision
    }
    class ToolRegistry {
        -tools_ : unordered_map~string, unique_ptr~ITool~~
        -allowedTools_ : unordered_set~string~
        -deniedTools_ : unordered_set~string~
        -taskRepository_ : shared_ptr~ITaskRepository~
        -autoSyncResults_ : bool
        -executionHook_ : ToolExecutionHook
        +registerTool(tool : unique_ptr~ITool~) void
        +findTool(name : string_view) ITool*
        +allowTool(name : string_view) void
        +denyTool(name : string_view) void
        +isToolAllowed(name : string_view) bool
        +execute(name, input) ToolResult
        +exportToolsSchemaJson() string
    }
    class ITool {
        <<interface>>
        +~ITool()
        +name() string_view*
        +description() string_view*
        +schema() string_view
        +execute(input : string_view) ToolResult*
    }
    class SkillLoader {
        -skillDirectory_ : path
        +SkillLoader(skillDirectory : path)
        +load(filename : string_view) optional~Skill~
        +loadAll() unordered_map~string, Skill~
        +selectSkills(query : string_view, maxResults : size_t) vector~Skill~
    }
    class LoopDetector {
        +recordAndCheck(signature : string_view) LoopCheckResult
        +reset() void
    }

    LLMClient <|.. OllamaClient
    OllamaClient ..> CurlGlobalGuard : "requires lifetime"
    AgentLoop o-- LLMClient
    AgentLoop --> ToolRegistry : "borrows"
    AgentLoop *-- LoopDetector
    ToolRegistry *-- ITool : "owns"
```

### 2.2. Zoom 2 — Hệ thống Tools (5 Core + 3 Nhóm mở rộng) & Repository

```mermaid
classDiagram
    class ITool {
        <<interface>>
        +name() string_view*
        +description() string_view*
        +schema() string_view
        +execute(input) ToolResult*
    }

    class FileToolBase {
        #workspaceRoot_ : path
        +isPathSafe(targetPath) bool
        +resolvePath(targetPath) path
    }
    class ReadFileTool
    class WriteFileTool

    class MemoryToolBase {
        #dbPath_ : path
        +initializeDatabase() bool
        +hasTable(tableName) bool
    }
    class MemorySaveTool
    class MemorySearchTool

    class ExecTool {
        -environment_ : shared_ptr~const IEnvironment~
    }
    class WebSearchTool {
        -mockJsonPath_ : path
        -endpointUrl_ : string
    }
    class CalculatorTool

    class TaskLookupTool {
        -fallbackTask_ : const Task*
        -repository_ : shared_ptr~const ITaskRepository~
    }
    class TaskManagementTool {
        -repository_ : shared_ptr~ITaskRepository~
    }
    class TaskDecomposerTool {
        -decomposer_ : TaskDecomposer
    }
    class TaskDecomposer {
        -repository_ : shared_ptr~ITaskRepository~
        -environment_ : shared_ptr~const IEnvironment~
        -bootstrapper_ : unique_ptr~WorkspaceBootstrapper~
        +decompose(request) DecompositionResult
    }
    class WorkspaceBootstrapper {
        -environment_ : shared_ptr~const IEnvironment~
        +bootstrap(config) BootstrapResult
    }
    class ICSExporterTool {
        -defaultOutputPath_ : path
        -webSearchTool_ : shared_ptr~ITool~
    }

    ITool <|.. ReadFileTool
    ITool <|.. WriteFileTool
    FileToolBase <|-- ReadFileTool
    FileToolBase <|-- WriteFileTool

    ITool <|.. MemorySaveTool
    ITool <|.. MemorySearchTool
    MemoryToolBase <|-- MemorySaveTool
    MemoryToolBase <|-- MemorySearchTool

    ITool <|.. ExecTool
    ITool <|.. WebSearchTool
    ITool <|.. CalculatorTool
    ITool <|.. TaskLookupTool
    ITool <|.. TaskManagementTool
    ITool <|.. TaskDecomposerTool
    ITool <|.. ICSExporterTool

    TaskDecomposerTool *-- TaskDecomposer
    TaskDecomposer *-- WorkspaceBootstrapper
    ICSExporterTool o-- ITool : "optional webSearchTool"
```

### 2.3. Zoom 3 — Scheduler, Scheduling Tools & Evaluation Harness

```mermaid
classDiagram
    class ScheduleProposalStore {
        +latestProposal : optional~SchedulingResult~
    }
    class ScheduleSolverTool {
        -scheduler_ : const Scheduler&
        -tasks_ : vector~Task~
        -currentSchedule_ : Schedule
        -proposalStore_ : shared_ptr~ScheduleProposalStore~
    }
    class ConflictCheckerTool {
        -validator_ : const ConstraintValidator&
        -tasks_ : vector~Task~
        -currentSchedule_ : Schedule
        -proposedSchedule_ : Schedule
        -proposalStore_ : shared_ptr~ScheduleProposalStore~
    }
    class Scheduler {
        -validator_ : shared_ptr~const ConstraintValidator~
        -priorityStrategy_ : shared_ptr~const PriorityStrategy~
        -config_ : SchedulerConfig
        +createProposal(req) SchedulingResult
        +createRecoveryProposal(req) SchedulingResult
    }
    class ConstraintValidator {
        +validateSchedule(proposed, current, tasks, now) ValidationResult
    }
    class PriorityStrategy {
        <<interface>>
        +name() string_view*
        +evaluate(task, now) PriorityScore*
    }
    class UrgencySlackPriorityStrategy

    class HarnessRunner {
        -environment_ : shared_ptr~IEnvironment~
        -evaluator_ : shared_ptr~IEvaluator~
        -outputDirectory_ : path
        +runTask(agent, task, modelName) BenchmarkResult
        +runBatch(agent, tasks, modelName) BatchSummary
    }
    class IEnvironment {
        <<interface>>
        +setup() void*
        +teardown() void*
        +getWorkingDir() path*
        +isSandbox() bool*
        +isPathAllowed(targetPath) bool*
    }
    class NativeEnvironment
    class SandboxEnvironment
    class IEvaluator {
        <<interface>>
        +name() string_view*
        +evaluate(trajectory, task) EvaluationResult*
    }
    class KeywordEvaluator
    class FunctionalEvaluator
    class VLMEvaluator

    ITool <|.. ScheduleSolverTool
    ITool <|.. ConflictCheckerTool
    ScheduleSolverTool --> Scheduler : "borrows const&"
    ConflictCheckerTool --> ConstraintValidator : "borrows const&"
    ScheduleSolverTool o-- ScheduleProposalStore : "shared_ptr"
    ConflictCheckerTool o-- ScheduleProposalStore : "shared_ptr"

    PriorityStrategy <|.. UrgencySlackPriorityStrategy
    Scheduler o-- ConstraintValidator
    Scheduler o-- PriorityStrategy

    IEnvironment <|.. NativeEnvironment
    IEnvironment <|.. SandboxEnvironment
    IEvaluator <|.. KeywordEvaluator
    IEvaluator <|.. FunctionalEvaluator
    IEvaluator <|.. VLMEvaluator
    HarnessRunner o-- IEnvironment
    HarnessRunner o-- IEvaluator
```

---

## 3. Giải trình Nguyên lý Thay thế Liskov (LSP)

Liskov Substitution Principle (LSP) yêu cầu mọi lớp dẫn xuất phải có thể thay thế hoàn toàn lớp cơ sở mà không làm sai lệch tính đúng đắn hay phá vỡ hợp đồng (preconditions / postconditions / invariants) của chương trình:

| Giao diện / Lớp cơ sở | Các lớp con thay thế được | Hợp đồng hành vi được bảo toàn |
| :--- | :--- | :--- |
| **`ITool`** | 13 tool (`ExecTool`, `ReadFileTool`, `WriteFileTool`, `WebSearchTool`, `MemorySaveTool`, `MemorySearchTool`, `CalculatorTool`, `TaskLookupTool`, `TaskManagementTool`, `ScheduleSolverTool`, `ConflictCheckerTool`, `TaskDecomposerTool`, `ICSExporterTool`) | Mọi tool đều nhận `std::string_view input`, không ném ngoại lệ ra ngoài luồng chính (trả `ToolResult{false, error}` khi lỗi nghiệp vụ), giữ `name()`/`description()` ổn định suốt vòng đời. |
| **`ITaskRepository`** | `InMemoryTaskRepository`, `SqliteTaskRepository` | Cả hai đều đảm bảo `add()` từ chối task trùng ID hoặc không hợp lệ, `findById()` trả `std::optional<Task>` (bản sao an toàn, không rò rỉ con trỏ nội bộ). `TaskLookupTool`, `TaskManagementTool`, `TaskDecomposer` và `ToolRegistry` dùng chung `ITaskRepository` mà không cần biết lưu ở RAM hay SQLite. |
| **`LLMClient`** | `OllamaClient`, `MockLLMClient` / `ScriptedLLMClient` | Đều nhận `const std::vector<ChatMessage>&` và trả `LLMResult` (`std::expected<LLMResponse, LLMError>`). `AgentLoop` chạy giống hệt nhau khi kiểm thử offline (mock) và khi gọi Ollama thật. |
| **`IEnvironment`** | `NativeEnvironment`, `SandboxEnvironment` | Cả hai đều cung cấp `setup()`, `teardown()`, `getWorkingDir()`, `isSandbox()`, `isPathAllowed()`. `HarnessRunner` và `ExecTool` làm việc qua `IEnvironment` mà không phụ thuộc môi trường cụ thể. |
| **`IEvaluator`** | `KeywordEvaluator`, `FunctionalEvaluator`, `VLMEvaluator` | Đều chấm điểm `Trajectory` + `BenchmarkTask` và trả về `EvaluationResult` chuẩn hóa (`passed`, `score` trong `[0.0, 1.0]`, `feedback`, `failure_reason`). |
| **`PriorityStrategy`** | `UrgencySlackPriorityStrategy` (và các chiến lược tùy biến khác) | Chỉ xếp hạng các `Task` hợp lệ thông qua `PriorityScore`; không bao giờ tự ý bỏ qua hard constraints của `ConstraintValidator`. |

---

## 4. Giải trình 4 Design Patterns bắt buộc (+ Repository Pattern)

1. **Template Method (`AgentLoop::run()`):**
   - `AgentLoop::run(user_goal)` chốt cứng khung vòng đời ReAct bất biến: `onStart()` $\rightarrow$ vòng lặp `observe()` $\rightarrow$ `think()` $\rightarrow$ kiểm tra `LoopDetector` $\rightarrow$ `isTerminal()` $\rightarrow$ `act()` $\rightarrow$ `reportStep()` $\rightarrow$ `onFinished()`.
   - Các lớp con (như `ScriptedAgent`, `DemoAgent`, hoặc agent tùy biến parser JSON) chỉ ghi đè các bước hook như `parseDecision()`, không ghi đè `run()`.
2. **Registry (`ToolRegistry`):**
   - Quản lý tập trung toàn bộ `ITool` theo tên duy nhất (`std::string`), kiểm tra tên rỗng/trùng lặp khi `registerTool()`.
   - Áp dụng chính sách bảo mật **Default-Deny** (`allowTool` / `denyTool` / `isToolAllowed`), bọc `try/catch` chuẩn hóa ngoại lệ và đồng bộ kết quả sang `ITaskRepository` khi bật `autoSyncResults_`.
3. **Strategy (`PriorityStrategy`, `IEvaluator`):**
   - `Scheduler` giữ `std::shared_ptr<const PriorityStrategy>` để thay đổi tiêu chí ưu tiên xếp lịch (ví dụ `UrgencySlackPriorityStrategy`) mà không sửa mã nguồn `Scheduler`.
   - `HarnessRunner` giữ `std::shared_ptr<IEvaluator>` để hoán đổi chiến lược chấm điểm (`KeywordEvaluator`, `FunctionalEvaluator`, `VLMEvaluator`) độc lập với Agent.
4. **Observer / Hook (`StepHook` & `ToolExecutionHook`):**
   - `AgentLoop` phát sự kiện `StepEvent` thông qua `StepHook` (`std::function<void(const StepEvent&)>`) sau mỗi bước. `HarnessRunner` đăng ký lambda để ghi nhận `Trajectory` và xuất JSON mà `AgentLoop` hoàn toàn không biết đến sự tồn tại của `HarnessRunner` (tách biệt Agent và Harness).
   - Tương tự, `ToolRegistry` hỗ trợ `ToolExecutionHook` để đo độ trễ (`durationMs`) và ghi log mỗi lần gọi tool.
5. **Repository (`ITaskRepository`):**
   - Tách biệt logic nghiệp vụ (`TaskDecomposer`, `TaskLookupTool`, `TaskManagementTool`) khỏi tầng lưu trữ (`InMemoryTaskRepository` dùng `std::unordered_map` và `SqliteTaskRepository` dùng `sqlite3`).

---

## 5. Phân tích Ownership & RAII trong C++

| Thành phần | Cơ chế sở hữu | Lý do thiết kế |
| :--- | :--- | :--- |
| **`ToolRegistry::tools_`** | `std::unique_ptr<ITool>` | Quyền sở hữu duy nhất: `ToolRegistry` toàn quyền tạo/hủy các Tool; `findTool()` chỉ trả về raw pointer mượn (`ITool*`). |
| **`AgentLoop::tool_registry_`** | `ToolRegistry*` (non-owning) | `AgentLoop` chỉ mượn `ToolRegistry` qua `setToolRegistry(ToolRegistry&)`; caller đảm bảo `ToolRegistry` sống lâu hơn `run()`. |
| **`AgentLoop::llm_client_`** | `std::shared_ptr<LLMClient>` | Cho phép chia sẻ cùng một kết nối client giữa nhiều lượt chạy hoặc nhiều thành phần điều phối. |
| **`ToolRegistry::taskRepository_`** | `std::shared_ptr<ITaskRepository>` | Kho Task dùng chung giữa `ToolRegistry`, `TaskLookupTool`, `TaskManagementTool` và `TaskDecomposer`. |
| **`ScheduleProposalStore`** | `std::shared_ptr<ScheduleProposalStore>` | Chia sẻ kết quả lịch đề xuất giữa `ScheduleSolverTool` và `ConflictCheckerTool` mà không phụ thuộc vòng. |
| **`OllamaClient` (`CurlHandle`, `CurlSlist`)** | `std::unique_ptr<CURL, CurlEasyDeleter>` | RAII với custom deleter đảm bảo `curl_easy_cleanup` và `curl_slist_free_all` luôn chạy kể cả khi có exception. |
| **`SqliteTaskRepository::db_`** | `std::unique_ptr<sqlite3, DbDeleter>` | RAII tự đóng kết nối `sqlite3_close` khi đối tượng bị hủy; các `sqlite3_stmt*` được quản lý giải phóng cục bộ an toàn. |
| **`HarnessRunner::runTask()` (`HookReset`)** | Struct RAII cục bộ `~HookReset()` | Đảm bảo `agent.setStepHook({})` luôn được gỡ bỏ khi rời hàm `runTask()` (kể cả khi có exception), tránh dangling reference tới `trajectory` cục bộ. |

---

## 6. Kiểm tra rò rỉ bộ nhớ (Leak) & Lỗi trên luồng chính

### 6.1. Kiểm tra Ownership / RAII tĩnh trên các điểm dễ rò rỉ
- **Không dùng `new` / `delete` thủ công** trong luồng chính `AgentLoop`, `ToolRegistry`, `TaskDecomposer`, `HarnessRunner`, `Scheduler`, `SqliteTaskRepository`.
- **Tài nguyên C (SQLite & libcurl):** Được bọc hoàn toàn bằng `std::unique_ptr` với custom deleter (`SqliteTaskRepository::DbDeleter`, `CurlEasyDeleter`, `CurlSlistDeleter`) và RAII guard (`CurlGlobalGuard`).
- **Con trỏ mượn & Callback:** `HarnessRunner::runTask()` dùng RAII struct `HookReset` để gỡ `StepHook` ngay khi thoát scope, ngăn dangling reference tới `Trajectory` cục bộ.

### 6.2. Kết quả biên dịch nghiêm ngặt (`-Wall -Wextra -Wpedantic`) & chạy kiểm thử luồng chính
Kiểm tra thực tế bằng `g++ (MSYS2 UCRT64) 15.2.0` với chuẩn `-std=c++23 -Wall -Wextra -Wpedantic`:

| Bộ kiểm thử luồng chính | Lệnh / Phạm vi | Kết quả |
| :--- | :--- | :--- |
| **`agent_contract_test`** | Luồng `AgentLoop -> ToolRegistry -> DummyTool -> StepHook`, kiểm tra giới hạn `max_steps`, `denyTool`, exception safety, `LoopDetector` | **PASS (0 warning, exit code 0)** |
| **`task30_file_repo_scheduler_integration_test`** | Luồng dữ liệu `ReadFileTool (Sandbox) -> TaskRepository -> Scheduler / ScheduleSolverTool` | **PASS (0 warning, exit code 0)** |
| **`r14_easy_benchmarks_and_tools_test`** | Luồng `HarnessRunner` + 4 benchmark dễ (oracle) + 13 tools (5 core + 3 nhóm mở rộng) trên `ToolRegistry` thật (`-lsqlite3`) | **PASS (exit code 0)** |

> **Lưu ý về Sanitizer & Xuất ảnh Zoom:** Máy phát triển Windows UCRT64 hiện tại không cài `mermaid-cli` (`mmdc`) nên sơ đồ được lưu chuẩn Mermaid trong tài liệu này (hỗ trợ xem trực tiếp trên GitHub/VS Code và xuất SVG/PNG zoom khi đóng gói PDF ở **R22**). Khi chạy trên môi trường Linux/CI hoặc WSL có ASan/LSan, có thể bật `-fsanitize=address,undefined` trong cấu hình CMake để kiểm chứng runtime heap leak.

---

## 7. Đối chiếu đóng góp Git theo người thật

Thống kê thực tế bằng `git log --no-merges --format="%an <%ae>"` trên nhánh hiện tại (`Tran-Hong-Anh`, tổng 36 commit không tính merge commit):

| Thành viên | Định danh Git quan sát được | Số commit (`HEAD`) | Số commit (toàn bộ nhánh `--all`) | Phân hệ đóng góp chính |
| :--- | :--- | :---: | :---: | :--- |
| **Võ Hoàng Nam** | `Vo Hoang Nam` (12) + `vhnam_HCMUS` (1) | **13** | **15** | `OllamaClient`, `AgentLoop`, `tool_parser`, `DeadlineExtractor`, `LoopDetector` |
| **Trần Hồng Anh** | `Ririlaa` (6) + `Tran-Hong-Anh` (5) | **11** | **12** | `Tool.h`, `ToolRegistry`, `SkillLoader`, `FileTool`, `ExecTool`, `DependencyDAG`, `TaskRepository`, `TaskDecomposer`, `TaskLookupTool`, `TaskManagementTool`, `R14`, `R20` |
| **Đỗ Hồng Ân** | `Do Hong An` (7) | **7** | **10** | `Trajectory`, `HarnessRunner`, `Evaluator`, `MemoryTool`, `SqliteTaskRepository`, `WebSearchTool`, `ICSExporterTool` |
| **Trương Hoàng Huy** | `Truong Huy` (5) | **5** | **8** | `CalculatorTool`, `Scheduler`, `ConstraintValidator`, `PriorityStrategy`, `ScheduleSolverTool`, `ConflictCheckerTool` |

> **Ghi chú đối chiếu:** Trần Hồng Anh có 2 tên hiển thị trên Git cùng một email (`tranhonganh22052007@gmail.com`: `Ririlaa` và `Tran-Hong-Anh`), Võ Hoàng Nam có 2 tên hiển thị cùng email (`vhnam1408@gmail.com`: `Vo Hoang Nam` và `vhnam_HCMUS`). Tổng hợp số liệu khi báo cáo PDF (R22) cần gộp theo email để phản ánh đúng đóng góp của từng thành viên thật.
