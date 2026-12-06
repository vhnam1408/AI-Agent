#pragma once

#include "client/llm_client.h"
#include "agent/loop_detector.h"
#include "agent/Tool.h"

#include <chrono>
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

    void setStepHook(StepHook hook); // Thay hook cũ; truyền {} để gỡ trước khi dữ liệu capture hết sống.

    // Mượn Registry, không sở hữu nó. Registry phải sống lâu hơn lượt run().
    void setToolRegistry(ToolRegistry& registry);

    // Mượn SkillLoader, không sở hữu nó. Chọn và inject skill mới ở đầu mỗi run().
    void setSkillLoader(const SkillLoader& loader);

    // CLI dùng JSON chặt; mặc định giữ plain-text final cho caller TASK-025 cũ.
    void setStrictJsonProtocol(bool enabled) noexcept { strict_json_protocol_ = enabled; }

    // Template Method: giữ thứ tự Observe -> Think -> Act -> báo sự kiện.
    // Lớp con thay đổi từng bước bên dưới, không ghi đè run().
    // max_steps đếm lượt Observe/Think, tối đa một quyết định và một act mỗi lượt.
    // Tool ở lượt cuối vẫn chạy; không bắt đầu lượt max_steps + 1.
    std::string run(std::string_view user_goal);

    [[nodiscard]] const AgentRunResult& lastResult() const noexcept { return last_result_; }
    [[nodiscard]] const std::vector<ChatMessage>& history() const noexcept { return history_; }

protected:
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
    std::string llm_error_message_;
    AgentStatus failure_status_ = AgentStatus::LLMError;
    AgentRunResult last_result_;
    std::optional<LLMResponse> model_response_;
    std::string finish(AgentStatus status, std::string answer);
    void reportStep(StepEvent& event, std::chrono::steady_clock::time_point started_at);
};

} // namespace edu_schedule
