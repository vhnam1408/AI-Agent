# Hợp đồng R02: ToolResult, TaskId, Múi giờ & Danh sách Tool đối chiếu OpenClaw/Hermes

> **Phụ trách:** Anh (`R02`)  
> **Mục đích:** Chốt giao diện dữ liệu và danh mục Tool dùng chung cho các nhánh phát triển song song (`R05`, `R06` – Nam; `R07`, `R08`, `R14` – Anh; `R10` – Huy; `R11`, `R12`, `R16` – Ân).

---

## 1. Schema & Payload mẫu `ToolResult`

Theo `src/agent/Tool.h` và `docs/agent_contract.md`:

```cpp
struct ToolResult {
    bool success = false;
    std::string message;
};
```

### Quy ước bắt buộc
- Caller luôn kiểm tra `success` trước khi đọc `message`.
- `message` sở hữu dữ liệu chuỗi trả về (không dùng con trỏ/view trỏ tới dữ liệu cục bộ đã hủy).
- Lỗi nghiệp vụ, sai tham số, hoặc bị chặn bởi `ToolRegistry` đều trả `ToolResult{false, "<mô tả lỗi>"}` để `AgentLoop` chuyển tiếp cho LLM tự phục hồi ở bước sau (không ném exception ra ngoài làm sập vòng lặp).
- Quyền chạy Tool (`allowTool`/`denyTool`) không thay thế bước xác nhận (`Preview -> Confirm -> Commit`) khi ghi/thay đổi lịch.

### Payload JSON mẫu (dùng cho log `StepEvent` / `Trajectory` / CLI)

**1. Thành công (`success = true`):**
```json
{
  "tool_name": "schedule_solver",
  "arguments": "{\"max_hours_per_day\": 6}",
  "tool_result": {
    "success": true,
    "message": "{\"status\":\"valid\",\"scheduled_count\":4,\"total_minutes\":240}"
  }
}
```

**2. Lỗi nghiệp vụ / đường dẫn không hợp lệ (`success = false`):**
```json
{
  "tool_name": "read_file",
  "arguments": "{\"path\": \"../secret.txt\"}",
  "tool_result": {
    "success": false,
    "message": "Access denied: path escapes workspace directory."
  }
}
```

**3. Bị chặn bởi chính sách `ToolRegistry` (`success = false`):**
```json
{
  "tool_name": "exec",
  "arguments": "{\"command\": \"rm -rf /\"}",
  "tool_result": {
    "success": false,
    "message": "Tool 'exec' is denied by ToolRegistry policy."
  }
}
```

---

## 2. Quy ước `TaskId` và Múi giờ (`TimePoint`)

Theo `src/models/domain_types.h` và `docs/PERSISTENCE_SQLITE_VECTOR_ICS_TRAJECTORY.md`:

### 2.1. Quy ước `TaskId`
- Kiểu C++ thống nhất: `using TaskId = std::string;` (chỉ định nghĩa tại `src/models/domain_types.h`).
- Chuỗi ASCII không rỗng, không chứa khoảng trắng:
  - **Task người dùng / SQLite / Lịch:** `T001`, `T002` hoặc `<MA_MON>_<STT>` (ví dụ `CS101_01`).
  - **Task benchmark (`benchmark/tasks.json`):** `task_001` … `task_010`.

### 2.2. Quy ước Múi giờ & Thời gian
- **Trong C++ nội bộ:** dùng `TimePoint` (`std::chrono::system_clock::time_point` – mốc thời gian tuyệt đối theo UTC).
- **Trong JSON / SQLite:** thống nhất định dạng **ISO 8601 UTC có hậu tố `Z`**, ví dụ `2026-12-06T16:59:00Z`.
- **Múi giờ người dùng (Việt Nam):** mặc định `Asia/Ho_Chi_Minh` (`UTC+07:00`). Khi người dùng nhập giờ địa phương không kèm offset, tầng nhập/xuất (`CLI`, `DeadlineExtractor`, `ICSExporter`) chịu trách nhiệm quy đổi sang UTC trước khi tạo `TimePoint` hoặc lưu DB.
- **Xuất lịch `.ics` (RFC 5545):** dùng định dạng UTC (`20261206T165900Z`), tuyệt đối **không** gắn `Z` vào giờ địa phương chưa quy đổi. Nếu cần hiển thị giờ địa phương, phải khai báo `TZID=Asia/Ho_Chi_Minh` kèm khối `VTIMEZONE` hợp lệ.

---

## 3. Danh sách 5 nhóm Core Tools & 3 loại mở rộng (Đối chiếu OpenClaw / Hermes)

### 3.1. 5 nhóm Core Tools (Bắt buộc theo đề bài)

| STT | Nhóm Core Tool | Tên đăng ký (`ITool::name()`) | File triển khai | Tương đương trong OpenClaw / Hermes |
| :-: | :--- | :--- | :--- | :--- |
| 1 | `exec` | `exec` | `src/tools/exec_tool.cpp` | Shell / Bash Execution tool (có sandbox / allowlist) |
| 2 | `read_file` / `write_file` | `read_file`, `write_file` | `src/tools/file_tool.cpp` | Filesystem Read/Write tools (giới hạn trong workspace) |
| 3 | `web_search` | `web_search` | `src/tools/web_search_tool.cpp` | Web Search tool (DuckDuckGo / SearXNG) |
| 4 | `memory_save` / `memory_search` | `memory_save`, `memory_search` | `src/tools/memory_tool.cpp` | Persistent Memory tools (lưu & truy vấn SQLite) |
| 5 | `calculator` | `calculator` | `src/tools/calculator_tool.cpp` | Math / Arithmetic Evaluator tool |

### 3.2. 3 loại Tool mở rộng (Miền EduSchedule, tham khảo OpenClaw / Hermes)

| Loại mở rộng | Nhóm chức năng theo OpenClaw / Hermes | Tên đăng ký (`ITool::name()`) | File triển khai |
| :--- | :--- | :--- | :--- |
| **Loại 1: Domain State & Lookup** | Truy vấn & quản lý trạng thái thực thể nghiệp vụ (Structured State / CRUD) | `task_lookup`, `task_manager` | `src/tools/TaskLookupTool.cpp`, `src/tools/task_management_tool.cpp` |
| **Loại 2: Domain Planning & Verification** | Bộ giải thuật lập lịch & kiểm tra ràng buộc/xung đột (Domain Solver & Checker) | `schedule_solver`, `conflict_checker` | `src/tools/ScheduleSolverTool.cpp`, `src/tools/ConflictCheckerTool.cpp` |
| **Loại 3: Decomposition & Artifact Export** | Phân rã mục tiêu theo DAG & xuất định dạng ngoài chuẩn công nghiệp (Workflow & Export) | `task_decomposer`, `ics_exporter` | `src/tools/task_decomposer.cpp`, `src/tools/ics_exporter_tool.cpp` |
