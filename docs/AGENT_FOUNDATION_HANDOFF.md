# Bàn giao Agent nền tảng cho Ân

Ngày bàn giao kỹ thuật: 24/11/2026. Các mốc dưới đây theo giờ Việt Nam (UTC+7):

| Mốc | Nội dung |
|---|---|
| 26/11/2026 19:00 | StepEvent và chữ ký step_hook sẵn sàng dùng; giữ API đang có. |
| 27/11/2026 19:00 | Mốc dự kiến nhận Registry/Repo mẫu CORE-02; cần đối chiếu bản mẫu khi được cung cấp. |
| 29/11/2026 17:00 | AgentLoop chạy với FakeLLM/FakeTool và log callback đã được kiểm thử. |

Đây là nội dung để gửi Ân; chưa gửi qua dịch vụ nhắn tin và chưa tạo lịch tự động.

## Interface dùng ngay

Định nghĩa chính: [StepEvent, StepHook, AgentLoop](../include/agent/agent_loop.h).
Header [src/agent/agent_loop.h](../src/agent/agent_loop.h) chuyển tiếp đến định nghĩa này.
Không tạo thêm kiểu trùng tên và không thay ABI/API hiện có.

```cpp
namespace edu_schedule {
using StepHook = std::function<void(const StepEvent&)>;
// Hàm public của AgentLoop:
// void setStepHook(StepHook hook);
}
```

`step_hook_` là thành viên protected hiện có; phía tích hợp đăng ký bằng `setStepHook()`.
Tái sử dụng quy ước callback `std::function` đồng bộ của `ToolExecutionHook`.
StepEvent không phụ thuộc định nghĩa Registry hay Repository: có thể tích hợp Harness
ngay, không chờ CORE-02. `ToolResult` dùng trực tiếp kiểu của `src/agent/Tool.h`.

| Trường | Kiểu C++ | Ý nghĩa |
|---|---|---|
| `step_index` | `int` | Bắt đầu từ 1, tăng theo bước, reset ở mỗi `run()`. |
| `thought` | `std::string` | Nhãn hành động; rỗng nếu không có decision, không phải suy luận nội bộ model. |
| `observation` | `std::string` | Đầu vào bước hiện tại, không phải kết quả tool vừa chạy. |
| `decision` | `std::optional<AgentDecision>` | `std::variant<ToolCallAction, FinalAnswerAction>`; rỗng khi lỗi LLM/parser. |
| `duration_ms` | `long long` | Thời gian cả bước trước hook, bao gồm act nếu có; không tính callback. |
| `is_loop_warning` | `bool` | Cảnh báo lặp ở bước này. |
| `loop_message` | `std::string` | Mô tả kiểm tra lặp; rỗng nếu không có. |
| `tool_result` | `std::optional<ToolResult>` | Kết quả thử `act()`, gồm cả deny/lỗi; rỗng khi final hoặc dừng trước act. |
| `error_message` | `std::string` | Lỗi dừng loop; lỗi tool có thể phục hồi nằm trong `tool_result`. |
| `terminal_status` | `std::optional<AgentStatus>` | Có ở bước kết thúc; không phát event kết thúc riêng. |
| `model_response` | `std::optional<LLMResponse>` | Bản sao response và metadata; rỗng nếu không nhận được response. |

## Thứ tự và lỗi hook

Mỗi bước đã bắt đầu phát một event theo thứ tự:

```text
Observe -> Think -> parse/kiểm tra lặp
  tool:  Registry.execute -> lưu observation vào history -> StepHook
  final: StepHook(Completed) -> finish
  lỗi LLM/parser hoặc lặp nghiêm trọng: StepHook(terminal_status + error_message) -> finish
```

Hook chạy đồng bộ trên cùng thread gọi `run()`, hoàn thành trước khi bước kế tiếp bắt đầu.
Không có event start/end phụ. Khi hook không ném exception, step_index liên tục 1..N.
Một bước thông thường tối đa một lần gọi LLM, một decision và một lần thử act.
`max_steps` là ngân sách số bước Observe/Think, không phải số lần tool thực thi.
Tool ở bước cuối vẫn chạy; nếu chưa final thì event cuối có `MaxStepsReached`.
Final ở đúng bước cuối là `Completed`; không bắt đầu LLM/tool của bước N+1.
Constructor từ chối `max_steps < 1` bằng `std::invalid_argument`.

Deny trả `tool_result = {false, "Tool execution denied by policy: lookup"}` trong ví dụ,
FakeTool không được chạy. Đây là lỗi có thể phục hồi: observation kế tiếp có tiền tố
`Loi Tool: `; `error_message` rỗng, không tự kết thúc loop nếu còn budget.
`AgentRunResult.tool_calls` đếm lần thử act, bao gồm deny; số lần tool thực thi là số khác.

Hook là observer đồng bộ: reference chỉ hợp lệ trong callback, muốn giữ phải copy.
Hook rỗng không được gọi; `setStepHook({})` gỡ hook, đăng ký mới thay hook cũ.
Không dùng chung một AgentLoop đồng thời giữa các thread, không tái nhập `run()` hoặc
đổi hook trong callback. Hook cần đọc trạng thái kết thúc từ event; `finish()` và
cập nhật `lastResult().status` diễn ra sau hook cuối.

Giữ nguyên chính sách exception hiện có: exception chuẩn hoặc không chuẩn từ hook
truyền nguyên ra `run()`, không retry, không tạo event bổ sung, không gọi `onFinished()`
và không bắt đầu bước sau. Tool đã chạy trước hook không được rollback.
`lastResult().status` vẫn là `Running` ở lượt bị ngắt này; caller phải catch exception,
không coi đó là run đã hoàn tất. Hook ghi log nên tự xử lý lỗi I/O để loop tiếp tục.
Test xác nhận cả `std::runtime_error` và exception không chuẩn, và khả năng gỡ hook/chạy lại.

## Ví dụ đăng ký cho Harness

Hàm dưới nhận AgentLoop đã cấu hình LLM và Registry. `received` sở hữu bản sao event;
gỡ hook cả khi `run()` ném exception, trước khi vector hết lifetime.

```cpp
#include "agent/agent_loop.h"
#include <vector>

std::vector<edu_schedule::StepEvent> collect(edu_schedule::AgentLoop& agent) {
    std::vector<edu_schedule::StepEvent> received;
    agent.setStepHook([&](const edu_schedule::StepEvent& event) {
        received.push_back(event);
    });
    struct ResetHook {
        edu_schedule::AgentLoop& agent;
        ~ResetHook() { agent.setStepHook({}); }
    } reset{agent};
    agent.run("Tra cuu T1");
    return received;
}
```

Với kịch bản FakeLLM `lookup({"id":"T1"}) -> final_answer("Da xong")`, callback nhận:

```text
1: observation="Muc tieu: Tra cuu T1", decision=ToolCallAction{"lookup", "{\"id\":\"T1\"}"},
   tool_result=ToolResult{true, "Thong tin T1"}, terminal_status=nullopt
2: observation="Thong tin T1", decision=FinalAnswerAction{"Da xong"},
   tool_result=nullopt, terminal_status=AgentStatus::Completed
```

Các trường còn lại và metadata thực tế có trong [log callback](logs/agent-foundation/callback-tests.log).
Ví dụ chạy được với toàn bộ fake ở [agent_foundation_test.cpp](../tests/agent_foundation_test.cpp).

## CORE-02: phần đã ghép và giả định cần xác nhận

Repo có [ToolRegistry](../src/agent/ToolRegistry.h), [implementation](../src/agent/tool_registry.cpp),
[ITaskRepository/InMemoryTaskRepository](../src/models/TaskRepository.h) và implementation.
Chưa thấy tài liệu/contract gắn tên CORE-02 trong source/docs tại revision `8d4d618`.
Vì vậy đã ghép theo contract đang có, chưa tuyên bố đây là bản mẫu CORE-02 chính thức.

Test dùng Registry thật, gọi `registerTool(unique_ptr<ITool>)`, `allowTool/denyTool`,
`AgentLoop::setToolRegistry(ToolRegistry&)`. Registry sở hữu tool; Agent chỉ mượn Registry,
Registry phải sống trong suốt `run()`. Repository thật trong RAM được seed Task T1,
gắn bằng `setTaskRepository(shared_ptr<ITaskRepository>)`; FakeTool đọc T1 từ cùng Repo
để trả observation. FakeLLM kế thừa `LLMClient`, trả `LLMResult` theo kịch bản cố định.
Không cần adapter tạm cho API hiện có, không dùng Ollama hoặc dữ liệu thật.

Điểm ghép thay CORE-02 được đánh dấu ngay trong constructor `Fixture` của test.
Cần xác nhận khi có bản mẫu ngày 27/11: tên/API Registry và Repo có giữ nguyên không;
quyền default-deny và ownership có giữ không; có yêu cầu auto-sync kết quả tool vào Repo
hay không (test này không bật auto-sync và không xác nhận luồng đó).
AgentLoop hiện chỉ đi qua Registry; không truy cập Repo trực tiếp. Nếu CORE-02 đổi
contract thì thay wiring/adapter tại điểm đánh dấu, giữ nguyên StepEvent/StepHook cho Ân.

## Lệnh chạy và bằng chứng

PowerShell tại thư mục gốc repo, MSYS2 UCRT64 đã cài C++23, Ninja, libcurl, SQLite và Python:
Các lệnh dưới dùng `build/` làm thư mục build chính. Bản build cũ đã chuyển
vào `build/archive/agent-foundation/` theo yêu cầu gom thư mục của Nam;
log cũ giữ nguyên nội dung. Không sử dụng cache trong archive vì còn đường dẫn cũ.

```powershell
$env:PATH = 'C:/msys64/ucrt64/bin;' + $env:PATH
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build -j 4
ctest --test-dir build -V -R '^(agent_contract|agent_foundation|task025_unit)$' --output-log build/core-01a-tests.log
ctest --test-dir build --output-on-failure --output-log build/full-suite.log
```

Test mới có 7 ca: callback payload/count/order; max_steps không gọi thừa; deny không
thực thi; default-deny; final ở biên budget; lỗi LLM; exception từ hook.
Log verbose in StepEvent JSON theo đúng lúc callback nhận, trace LLM/tool/hook,
counters và PASS/FAIL từng ca. Kết quả lần chạy thực tế được ghi trong các log,
không phải nội dung mô phỏng viết tay. Các test HTTP có sẵn dùng server giả trên
127.0.0.1; không gọi Ollama thật. Test web search dùng endpoint lỗi cục bộ và fixture.

Lần chạy đầu full suite phát hiện test TASK-025 cũ chờ nguyên văn `tool exception`,
không khớp Registry chuẩn hóa thành `Tool exception: tool exception`. Giữ nguyên
production Registry, sửa kỳ vọng test theo contract đang có. Lưu bằng chứng thất bại
ở [full-suite-before.log](logs/agent-foundation/full-suite-before.log).

Kết quả chạy thực tế: **7/7 ca Agent nền tảng đạt**, **16/16 test CTest đăng ký tại
CMake gốc đạt**, exit code 0. Build Debug bằng GCC 16.1.0, CMake/Ninja; không đổi
logic production AgentLoop/Registry, chỉ làm rõ contract và bổ sung kiểm thử.
Xem [callback-tests.log](logs/agent-foundation/callback-tests.log)
và [full-suite.log](logs/agent-foundation/full-suite.log). Cả ba hành vi yêu cầu nằm
ở ba CASE đầu của log callback; phần SUMMARY cho biết tổng số ca đạt/thất bại.

## Các file bàn giao và kiểm tra đường dẫn

| File | Thay đổi so với Git HEAD |
|---|---|
| `include/agent/agent_loop.h` | Làm rõ dữ liệu, thời điểm hook, thứ tự, lifetime và exception; giữ kiểu/chữ ký hiện có. |
| `CMakeLists.txt` | Đăng ký executable/test `agent_foundation`, dùng thư mục `tests/` có sẵn. |
| `tests/agent_foundation_test.cpp` | File mới: FakeLLM/FakeTool theo mẫu test hiện có, ghép Registry/Repo trong RAM, 7 ca offline. |
| `tests/task025/agent_loop_test.cpp` | Sửa kỳ vọng thông báo exception theo Registry. |
| `docs/agent_contract.md` | Đồng bộ default-deny và contract lỗi hook. |
| `.gitignore` | Bỏ qua `build/`, bao gồm các bản lưu trong `build/archive/`. |
| `docs/AGENT_FOUNDATION_HANDOFF.md` | File mới: nội dung gửi Ân, interface, ví dụ, mốc giờ, lệnh và kết quả. |
| `docs/logs/agent-foundation/callback-tests.log` | File log từ lần chạy test thực tế; thư mục đã có khi bắt đầu lượt rà soát. |
| `docs/logs/agent-foundation/full-suite.log` | Log CTest toàn bộ sau khi sửa kỳ vọng test. |
| `docs/logs/agent-foundation/full-suite-before.log` | Giữ bằng chứng lỗi kỳ vọng test ở lần chạy trước. |
| `docs/agent-foundation-review.log` | Bằng chứng so sánh cây thư mục đầu/cuối lượt rà soát, đường dẫn file tracked, diff và status gồm file mới. |

Bản `build-agent-foundation/` trước đây hiện nằm tại `build/archive/agent-foundation/`.
Log bàn giao: `build/archive/agent-foundation/core-01a-verification.log`.
`docs/logs/agent-foundation/` giữ nguyên. Các đường dẫn cũ trong log là bằng chứng
của lần chạy trước, không phải lệnh cần dùng hiện tại. Log mới nằm tại
`build/core-01a-tests.log` và `build/full-suite.log`.
Đối chiếu cây thư mục theo hiện trạng đầu lượt rà soát, và đường dẫn file tracked theo
Git HEAD. `.kagglex/` và `kaggle/` là nội dung untracked có sẵn, không thuộc phần bàn giao
Agent nền tảng; giữ nguyên các file đó.
