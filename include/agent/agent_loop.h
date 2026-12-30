#pragma once

#include "client/llm_client.h"
#include "agent/loop_detector.h"
#include "agent/Tool.h"

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace edu_schedule {

// Chỉ khai báo tên lớp. Agent không cần biết cách Registry lưu các Tool.
class ToolRegistry;
class SkillLoader;

struct ToolCallAction {
    std::string tool_name;
    std::string arguments;
};

struct FinalAnswerAction {
    std::string answer;
};

// Mỗi quyết định là một trong hai loại: gọi Tool hoặc trả lời cuối cùng.
using AgentDecision = std::variant<ToolCallAction, FinalAnswerAction>;

// Kết quả có kiểu để CLI/Harness không đoán từ nội dung đáp án.
enum class AgentStatus {
    NotStarted, Running, Completed, MaxStepsReached, LoopDetected,
    LLMError, InvalidDecision
};
[[nodiscard]] std::string_view to_string(AgentStatus status) noexcept;

// Chế độ gọi tool của AgentLoop:
// - JsonContent: giao thức JSON trong message.content (mặc định, tương thích ngược toàn bộ test/caller cũ).
// - NativeTools: sử dụng native tool_calls + role="tool" thông qua LLMClient::chat_with_native_tools().
// - Auto: truy vấn LLMClient::query_capabilities(); nếu hỗ trợ "tools" dùng NativeTools, ngược lại JsonContent.
enum class ToolCallingMode {
    JsonContent,
    NativeTools,
    Auto
};
[[nodiscard]] std::string_view to_string(ToolCallingMode mode) noexcept;

struct AgentRunResult {
    AgentStatus status = AgentStatus::NotStarted;
    std::string answer;
    int steps = 0;
    int tool_calls = 0;
    [[nodiscard]] bool success() const noexcept { return status == AgentStatus::Completed; }
};

// Một event cho mỗi bước đã bắt đầu, theo step_index tăng từ 1 trong mỗi run().
// Phát sau Observe -> Think -> kiểm tra lặp -> Act (nếu có), trước bước tiếp theo.
// Bước lỗi LLM/parser, final answer và dừng do lặp cũng phát đúng một event.
// observation là đầu vào của bước; tool_result là kết quả act(), kể cả bị deny.
// Bước cuối dùng terminal_status, không phát thêm event riêng khi kết thúc run().
struct StepEvent {
    int step_index = 0;
    std::string thought;
    std::string observation;
    std::optional<AgentDecision> decision; // Rỗng nếu LLM không trả được quyết định.
    long long duration_ms = 0;
    bool is_loop_warning = false;
    std::string loop_message;
    std::optional<ToolResult> tool_result; // Có khi thử act(), kể cả Registry deny; rỗng nếu dừng trước act().
    std::string error_message;            // Lỗi khiến Agent phải dừng.
    std::optional<AgentStatus> terminal_status;
    std::optional<LLMResponse> model_response; // Giữ content và metadata để đối chiếu.
};

// Harness nhận sự kiện qua hàm này; Agent không include file Harness.
// Đồng bộ trên thread gọi run(); duration_ms không tính thời gian hook.
// Tham chiếu chỉ dùng trong callback. Muốn giữ sự kiện thì bên nhận phải copy.
// Hook ném exception: truyền nguyên ra run(), không retry và không bắt đầu bước sau.
// Lượt run() đó chưa finish: lastResult().status vẫn Running, không coi là kết quả hoàn tất.
// Hook nên tự xử lý lỗi logging. Không gọi run()/đổi hook từ callback hoặc thread khác.
using StepHook = std::function<void(const StepEvent&)>;

class AgentLoop {
public:
    AgentLoop(std::shared_ptr<LLMClient> llm_client,
              int max_steps = 10,
              LoopDetector loop_detector = LoopDetector{});
    virtual ~AgentLoop() = default;

    // Non-copyable: tránh object slicing và sao chép con trỏ mượn/StepHook capture.
    AgentLoop(const AgentLoop&) = delete;
    AgentLoop& operator=(const AgentLoop&) = delete;

    void setStepHook(StepHook hook); // Thay hook cũ; truyền {} để gỡ trước khi dữ liệu capture hết sống.

    // Mượn Registry, không sở hữu nó. Registry phải sống lâu hơn lượt run().
    void setToolRegistry(ToolRegistry& registry);
    void clearToolRegistry() noexcept { tool_registry_ = nullptr; }

    // Mượn SkillLoader, không sở hữu nó. Chọn và inject skill mới ở đầu mỗi run().
    void setSkillLoader(const SkillLoader& loader);
    void clearSkillLoader() noexcept { skill_loader_ = nullptr; }

    // CLI dùng JSON chặt; mặc định giữ plain-text final cho caller TASK-025 cũ.
    void setStrictJsonProtocol(bool enabled) noexcept { strict_json_protocol_ = enabled; }

    // Cho phép tối đa N lượt nhắc sửa định dạng JSON (tính vào max_steps, chỉ trước khi chạy tool).
    void setMaxFormatRepairs(int count) noexcept { max_format_repairs_ = count < 0 ? 0 : count; }

    // Chọn giao thức gọi tool (mặc định JsonContent để giữ tương thích ngược).
    void setToolCallingMode(ToolCallingMode mode) noexcept { tool_calling_mode_ = mode; }
    [[nodiscard]] ToolCallingMode toolCallingMode() const noexcept { return tool_calling_mode_; }
    [[nodiscard]] ToolCallingMode activeToolCallingMode() const noexcept { return active_tool_mode_; }

    // Template Method: giữ thứ tự Observe -> Think -> Act -> báo sự kiện.
    // Lớp con thay đổi từng bước bên dưới, không ghi đè run().
    // max_steps đếm lượt Observe/Think, tối đa một quyết định và một act mỗi lượt.
    // Tool ở lượt cuối vẫn chạy; không bắt đầu lượt max_steps + 1.
    std::string run(std::string_view user_goal);
    std::string runWithImages(std::string_view user_goal, std::vector<std::string> images);

    [[nodiscard]] const AgentRunResult& lastResult() const noexcept { return last_result_; }
    [[nodiscard]] const std::vector<ChatMessage>& history() const noexcept { return history_; }

protected:
    [[nodiscard]] virtual std::string buildSystemPrompt(std::string_view user_goal) const;
    virtual void onStart(std::string_view user_goal);
    virtual std::string observe(const std::string& input);
    virtual std::optional<AgentDecision> think(int step, const std::string& observation);
    virtual ToolResult act(const AgentDecision& decision);
    virtual bool isTerminal(const AgentDecision& decision, int current_step);
    virtual void onFinished(const std::string& final_answer);

    // Dùng parser TASK-013; mỗi bước chỉ cho phép một tool call.
    virtual AgentDecision parseDecision(const std::string& raw_text);

    std::shared_ptr<LLMClient> llm_client_;
    int max_steps_ = 10;
    LoopDetector loop_detector_;
    std::vector<ChatMessage> history_;
    StepHook step_hook_;
    ToolRegistry* tool_registry_ = nullptr;
    const SkillLoader* skill_loader_ = nullptr;

private:
    bool strict_json_protocol_ = false;
    int max_format_repairs_ = 0;
    bool format_repairable_ = false;
    ToolCallingMode tool_calling_mode_ = ToolCallingMode::JsonContent;
    ToolCallingMode active_tool_mode_ = ToolCallingMode::JsonContent;
    std::deque<ToolCallRecord> pending_native_calls_;
    std::string current_tool_call_id_;
    std::string current_tool_name_;
    std::size_t native_call_seq_ = 0;
    std::string llm_error_message_;
    AgentStatus failure_status_ = AgentStatus::LLMError;
    AgentRunResult last_result_;
    std::optional<LLMResponse> model_response_;
    [[nodiscard]] ToolCallingMode resolveToolCallingMode() const;
    [[nodiscard]] std::vector<NativeToolSpec> collectNativeToolSpecs() const;
    std::string finish(AgentStatus status, std::string answer);
    void reportStep(StepEvent& event, std::chrono::steady_clock::time_point started_at);
};

} // namespace edu_schedule
