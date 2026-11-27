// Demo + kiểm thử khung Agent bằng dữ liệu giả; không gửi yêu cầu ra mạng.
#include "../src/client/llm_client.h"
#include "../src/agent/agent_loop.h"
#include "../src/agent/loop_detector.h"
#include "agent/ToolRegistry.h"

#include <iostream>
#include <stdexcept>
#include <utility>

using namespace edu_schedule;

void check(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

// Đóng vai LLM: lần đầu gọi Tool, lần sau trả đáp án hoặc tiếp tục gọi Tool.
class MockLLMClient : public LLMClient {
public:
    bool keep_calling = false;
    bool fail = false;
    int calls = 0;

    LLMResult chat(const std::vector<ChatMessage>& messages) override {
        ++calls;
        if (fail) return make_error(LLMErrorType::ConnectionRefused, "Mock connection error");
        if (calls == 2 && !keep_calling) {
            check(messages.back().content.find("Thong tin T1") != std::string::npos,
                  "Tool result must reach the next LLM step");
        }
        LLMResponse response;
        response.content = (calls == 1 || keep_calling) ? "mock_lookup" : "Da xong";
        return response;
    }

    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    LLMConfig config_;
};

class DummyTool : public ITool {
public:
    int calls = 0;
    bool fail = false;
    bool throw_error = false;

    std::string_view name() const noexcept override { return "task_lookup"; }
    std::string_view description() const noexcept override { return "Du lieu gia"; }
    ToolResult execute(std::string_view input) override {
        ++calls;
        check(input == "T1", "Agent must forward Tool arguments unchanged");
        if (throw_error) throw std::runtime_error("Dummy Tool exception");
        return {!fail, fail ? "Khong tim thay Task" : "Thong tin T1"};
    }
};

// Chỉ mock parser, không cài parser JSON của TASK-13 trong test này.
// Đây cũng là ví dụ lớp con tùy biến một bước của Template Method.
class DemoAgent : public AgentLoop {
public:
    using AgentLoop::AgentLoop;

protected:
    AgentDecision parseDecision(const std::string& text) override {
        if (text == "mock_lookup") return ToolCallAction{"task_lookup", "T1"};
        return FinalAnswerAction{text};
    }
};

void logEvent(const char* scenario, const StepEvent& event) {
    std::cout << "[EVENT] case=" << scenario << " step=" << event.step_index;
    if (event.decision) {
        if (const auto* call = std::get_if<ToolCallAction>(&*event.decision))
            std::cout << " decision=" << call->tool_name << '(' << call->arguments << ')';
        else
            std::cout << " final=" << std::get<FinalAnswerAction>(*event.decision).answer;
    }
    if (event.tool_result)
        std::cout << " tool_success=" << event.tool_result->success
                  << " tool_message=" << event.tool_result->message;
    else
        std::cout << " tool_result=none";
    std::cout << " duration_ms=" << event.duration_ms;
    if (event.terminal_status) std::cout << " terminal=" << to_string(*event.terminal_status);
    std::cout << '\n';
}

void logResult(const char* scenario, const AgentLoop& agent, int llm_calls,
               int tool_calls, std::size_t callbacks) {
    std::cout << "[RESULT] case=" << scenario
              << " status=" << to_string(agent.lastResult().status)
              << " steps=" << agent.lastResult().steps << " llm_calls=" << llm_calls
              << " tool_executions=" << tool_calls << " callbacks=" << callbacks << '\n';
}

int main() {
    try {
        ToolRegistry registry;
        auto tool = std::make_unique<DummyTool>();
        auto* dummy = tool.get(); // Registry sở hữu Tool, con trỏ này chỉ dùng để kiểm tra.
        registry.registerTool(std::move(tool));
        registry.allowTool("task_lookup");

        auto client = std::make_shared<MockLLMClient>();
        DemoAgent agent(client, 3);
        agent.setToolRegistry(registry);
        std::vector<StepEvent> events;
        agent.setStepHook([&](const StepEvent& event) {
            events.push_back(event);
            logEvent("success", event);
        });

        check(agent.run("Tra cuu T1") == "Da xong", "Agent did not finish");
        check(events.size() == 2 && dummy->calls == 1, "Unexpected steps or Tool calls");
        check(events[0].tool_result && events[0].tool_result->success,
              "Hook must receive the completed Tool result");
        check(events[0].tool_result->message == "Thong tin T1", "Wrong Tool result");
        check(!events[1].tool_result, "Final answer must not execute a Tool");
        check(events[0].duration_ms >= 0, "Step duration must be non-negative");
        check(client->calls == 2 && events[0].step_index == 1 && events[1].step_index == 2,
              "Wrong LLM count or callback order");
        check(events[0].decision && std::holds_alternative<ToolCallAction>(*events[0].decision),
              "Missing tool decision");
        check(events[1].decision && std::get<FinalAnswerAction>(*events[1].decision).answer == "Da xong",
              "Missing final answer decision");
        check(agent.lastResult().status == AgentStatus::Completed && agent.lastResult().steps == 2,
              "Success must finish with Completed");
        check(events[1].terminal_status == AgentStatus::Completed, "Missing completed event status");
        logResult("success", agent, client->calls, dummy->calls, events.size());
        std::cout << "[PASS] Mock LLM -> Registry -> DummyTool -> Hook -> Final answer\n";

        // Bước cuối vẫn chạy Tool; hết bước không được báo hoàn thành giả.
        client->keep_calling = true;
        DemoAgent limited(client, 1);
        limited.setToolRegistry(registry);
        events.clear();
        limited.setStepHook([&](const StepEvent& event) {
            events.push_back(event);
            logEvent("max_steps", event);
        });
        const int before = dummy->calls;
        const int llm_before = client->calls;
        check(limited.run("T1").find("gioi han") != std::string::npos, "Missing limit result");
        check(dummy->calls == before + 1 && events.size() == 1, "Last step was skipped");
        check(client->calls == llm_before + 1, "Budget must allow exactly one LLM call");
        check(limited.lastResult().status == AgentStatus::MaxStepsReached && limited.lastResult().steps == 1,
              "Wrong typed max_steps result");
        check(events[0].terminal_status == AgentStatus::MaxStepsReached && events[0].tool_result
              && events[0].tool_result->success, "Missing last-step tool result or status");
        logResult("max_steps", limited, client->calls - llm_before, dummy->calls - before, events.size());
        std::cout << "[PASS] max_steps executes the last Tool call and stops honestly\n";

        // Tool bị chặn, bị lỗi và chưa gắn Registry đều không được báo chạy thành công.
        registry.denyTool("task_lookup");
        events.clear();
        limited.setStepHook([&](const StepEvent& event) {
            events.push_back(event);
            logEvent("deny", event);
        });
        const int deny_tool_before = dummy->calls;
        const int deny_llm_before = client->calls;
        limited.run("T1");
        check(events.size() == 1 && events.back().tool_result && !events.back().tool_result->success
              && dummy->calls == deny_tool_before,
              "Agent bypassed Registry policy");
        check(client->calls == deny_llm_before + 1 && events[0].decision
              && std::holds_alternative<ToolCallAction>(*events[0].decision), "Denied decision missing");
        check(events[0].tool_result->message == "Tool execution denied by policy: task_lookup",
              "Missing Registry denial reason");
        check(events[0].terminal_status == AgentStatus::MaxStepsReached
              && limited.lastResult().status == AgentStatus::MaxStepsReached,
              "Tool denial and run termination must remain distinct");
        logResult("deny", limited, client->calls - deny_llm_before,
                  dummy->calls - deny_tool_before, events.size());
        limited.setStepHook([&](const StepEvent& event) { events.push_back(event); });
        registry.allowTool("task_lookup");

        auto no_hook_client = std::make_shared<MockLLMClient>();
        DemoAgent no_hook(no_hook_client, 3);
        no_hook.setToolRegistry(registry);
        const int no_hook_before = dummy->calls;
        check(no_hook.run("Tra cuu T1") == "Da xong"
              && no_hook.lastResult().status == AgentStatus::Completed
              && no_hook_client->calls == 2 && dummy->calls == no_hook_before + 1,
              "Agent must also run without a hook");
        std::cout << "[PASS] Agent completes without a hook\n";

        dummy->fail = true;
        limited.run("T1");
        check(!events.back().tool_result->success, "Tool failure was lost");
        dummy->fail = false;
        dummy->throw_error = true;
        limited.run("T1");
        check(!events.back().tool_result->success, "Tool exception was lost");
        dummy->throw_error = false;

        DemoAgent missing_registry(client, 1);
        missing_registry.setStepHook([&](const StepEvent& event) { events.push_back(event); });
        missing_registry.run("T1");
        check(!events.back().tool_result->success, "Missing Registry must fail");
        std::cout << "[PASS] Registry denial, Tool failures, exceptions and missing Registry\n";

        // Các bước dừng sớm cũng phải xuất hiện trong Hook.
        client->fail = true;
        limited.run("T1");
        check(!events.back().decision && !events.back().error_message.empty(),
              "LLM failure event is missing");
        check(events.back().error_message.find("Mock connection error") != std::string::npos,
              "LLM error detail must reach the hook");
        client->fail = false;
        DemoAgent repeated(client, 6);
        repeated.setToolRegistry(registry);
        events.clear();
        repeated.setStepHook([&](const StepEvent& event) { events.push_back(event); });
        const int repeat_before = dummy->calls;
        repeated.run("T1");
        check(events.size() == 4 && !events.back().error_message.empty(),
              "Critical loop event is missing");
        check(dummy->calls == repeat_before + 3 && !events.back().tool_result,
              "Critical loop must stop before executing the Tool");
        repeated.run("T1");
        check(events.size() == 8, "Loop history must reset between runs");
        std::cout << "[PASS] LLM error, critical loop events and reset between runs\n";

        bool rejected = false;
        try { DemoAgent invalid(client, 0); }
        catch (const std::invalid_argument&) { rejected = true; }
        check(rejected, "Invalid max_steps must be rejected");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }
}
