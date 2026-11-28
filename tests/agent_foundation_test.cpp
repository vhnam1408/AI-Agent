// AgentLoop, parser, Registry và Repo thật; chỉ LLM/Tool dùng dữ liệu giả.
#include "agent/agent_loop.h"
#include "agent/ToolRegistry.h"
#include <nlohmann/json.hpp>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace edu_schedule;
using Json = nlohmann::json;

namespace {
void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
const std::string call = R"({"tool_name":"lookup","arguments":{"id":"T1"}})";
const std::string final = R"({"final_answer":"Da xong"})";

class FakeLLM final : public LLMClient {
public:
    std::vector<std::string> script;
    std::vector<std::vector<ChatMessage>> requests;
    std::vector<std::string>& trace;
    bool fail = false;
    explicit FakeLLM(std::vector<std::string>& trace) : trace(trace) {}
    LLMResult chat(const std::vector<ChatMessage>& messages) override {
        requests.push_back(messages);
        trace.push_back("llm:" + std::to_string(requests.size()));
        if (fail) return make_error(LLMErrorType::Timeout, "fake timeout");
        // Đếm cả yêu cầu vượt kịch bản để test phát hiện bước vượt budget.
        check(requests.size() <= script.size(), "LLM exceeded fixed script");
        LLMResponse response;
        response.content = script.at(requests.size() - 1);
        response.model_used = "fake-foundation";
        response.prompt_tokens = 3;
        response.completion_tokens = 2;
        response.total_tokens = 5;
        return response;
    }
    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }
private:
    LLMConfig config_;
};

class FakeTool final : public ITool {
public:
    int calls = 0;
    std::string last_input;
    std::shared_ptr<ITaskRepository> repository;
    std::vector<std::string>& trace;
    FakeTool(std::shared_ptr<ITaskRepository> repository, std::vector<std::string>& trace)
        : repository(std::move(repository)), trace(trace) {}
    std::string_view name() const noexcept override { return "lookup"; }
    std::string_view description() const noexcept override { return "Fake lookup for T1"; }
    ToolResult execute(std::string_view input) override {
        ++calls;
        last_input = input;
        trace.push_back("tool:" + std::to_string(calls));
        const auto task = repository->findById(Json::parse(input).at("id").get<std::string>());
        return task ? ToolResult{true, task->title} : ToolResult{false, "Task not found"};
    }
};

Json event_json(const StepEvent& event) {
    Json result = {{"step_index", event.step_index}, {"thought", event.thought},
        {"observation", event.observation}, {"duration_ms", event.duration_ms},
        {"is_loop_warning", event.is_loop_warning}, {"loop_message", event.loop_message},
        {"error_message", event.error_message}, {"decision", nullptr},
        {"tool_result", nullptr}, {"terminal_status", nullptr}, {"model_response", nullptr}};
    if (event.decision) {
        if (const auto* action = std::get_if<ToolCallAction>(&*event.decision))
            result["decision"] = {{"tool_name", action->tool_name}, {"arguments", action->arguments}};
        else result["decision"] = {{"final_answer", std::get<FinalAnswerAction>(*event.decision).answer}};
    }
    if (event.tool_result) result["tool_result"] = {
        {"success", event.tool_result->success}, {"message", event.tool_result->message}};
    if (event.terminal_status) result["terminal_status"] = to_string(*event.terminal_status);
    if (event.model_response) result["model_response"] = {
        {"content", event.model_response->content}, {"model_used", event.model_response->model_used},
        {"total_tokens", event.model_response->total_tokens}};
    return result;
}

struct Fixture {
    std::vector<std::string> trace;
    std::shared_ptr<FakeLLM> llm = std::make_shared<FakeLLM>(trace);
    ToolRegistry registry;
    AgentLoop agent;
    FakeTool* tool;
    std::vector<StepEvent> events;
    std::thread::id caller = std::this_thread::get_id();
    Fixture(std::vector<std::string> script, int budget = 3) : agent(llm, budget) {
        llm->script = std::move(script);
        // CORE-02 integration point: thay implementation qua ITaskRepository nếu contract mới yêu cầu.
        auto repository = std::make_shared<InMemoryTaskRepository>();
        Task task;
        task.id = "T1";
        task.title = "Thong tin T1";
        check(repository->add(task), "Cannot seed repository");
        registry.setTaskRepository(repository);
        auto owned = std::make_unique<FakeTool>(registry.getTaskRepository(), trace);
        tool = owned.get();
        registry.registerTool(std::move(owned));
        registry.allowTool("lookup");
        agent.setToolRegistry(registry);
        agent.setStepHook([this](const StepEvent& event) {
            check(std::this_thread::get_id() == caller, "Hook must be synchronous on caller thread");
            trace.push_back("hook:" + std::to_string(event.step_index));
            events.push_back(event); // Copy: không giữ reference tới event cục bộ.
            std::cout << "StepEvent " << event_json(event).dump() << '\n';
        });
    }
    void run() {
        agent.run("Tra cuu T1");
        std::cout << "Trace " << Json(trace).dump() << '\n';
        std::cout << "Counts " << Json({{"llm", llm->requests.size()}, {"tool", tool->calls},
            {"events", events.size()}, {"steps", agent.lastResult().steps},
            {"tool_attempts", agent.lastResult().tool_calls},
            {"status", to_string(agent.lastResult().status)}}).dump() << '\n';
    }
};
} // namespace

int main() {
    int passed = 0, failed = 0;
    const auto test = [&](const char* name, auto body) {
        std::cout << "CASE " << name << '\n';
        try { body(); ++passed; std::cout << "[PASS] " << name << '\n'; }
        catch (const std::exception& error) {
            ++failed;
            std::cout << "[FAIL] " << name << ": " << error.what() << '\n';
        }
        catch (...) { ++failed; std::cout << "[FAIL] " << name << ": unknown exception\n"; }
    };
    // Bắt regression: báo trước act(), mất field, phát trùng hoặc đảo thứ tự.
    test("callback_payload_count_order", [] {
        Fixture f({call, final});
        f.run();
        check(f.trace == std::vector<std::string>{"llm:1", "tool:1", "hook:1", "llm:2", "hook:2"}, "Wrong synchronous order");
        check(f.events.size() == 2 && f.tool->calls == 1 && f.llm->requests.size() == 2, "Wrong counts");
        const auto& first = f.events.at(0);
        const auto& last = f.events.at(1);
        check(first.step_index == 1 && last.step_index == 2, "Wrong step index");
        check(first.observation == "Muc tieu: Tra cuu T1" && last.observation == "Thong tin T1", "Wrong observations");
        check(first.decision && std::holds_alternative<ToolCallAction>(*first.decision), "Missing tool decision");
        const auto& action = std::get<ToolCallAction>(*first.decision);
        check(action.tool_name == "lookup" && Json::parse(action.arguments) == Json({{"id", "T1"}}), "Lost arguments");
        check(first.tool_result && first.tool_result->success && first.tool_result->message == "Thong tin T1", "Missing completed tool result");
        check(!first.terminal_status && first.error_message.empty() && !first.is_loop_warning && first.loop_message.empty(), "Unexpected first-step error");
        check(first.thought == "Goi cong cu" && last.thought == "Dua ra dap an", "Wrong action labels");
        check(first.model_response && first.model_response->content == call && first.model_response->total_tokens == 5 && first.model_response->model_used == "fake-foundation", "Lost model metadata");
        check(last.decision && std::get<FinalAnswerAction>(*last.decision).answer == "Da xong", "Wrong final decision");
        check(last.terminal_status == AgentStatus::Completed && !last.tool_result && last.error_message.empty(), "Wrong terminal event");
        check(first.duration_ms >= 0 && last.duration_ms >= 0, "Negative duration");
        check(f.agent.lastResult().success() && f.agent.lastResult().answer == "Da xong", "Wrong run result");
        check(f.llm->requests.at(1).back().content == "Observation: Thong tin T1", "Tool observation not forwarded");
        check(f.registry.getTaskRepository()->findById("T1")->title == "Thong tin T1", "Repository integration lost");
    });
    // Kịch bản dư một tool call: nếu bắt đầu bước 3 thì test vẫn phát hiện qua counters.
    test("max_steps_no_extra_llm_or_tool", [] {
        Fixture f({call, call, call}, 2);
        f.run();
        check(f.llm->requests.size() == 2 && f.tool->calls == 2 && f.events.size() == 2, "Budget exceeded or last tool skipped");
        check(f.trace == std::vector<std::string>{"llm:1", "tool:1", "hook:1", "llm:2", "tool:2", "hook:2"}, "Extra or missing step");
        check(f.events[0].step_index == 1 && !f.events[0].terminal_status && f.events[1].step_index == 2, "Wrong budget event sequence");
        check(f.events[1].terminal_status == AgentStatus::MaxStepsReached && f.events[1].tool_result->success, "Missing budget terminal event");
        check(f.agent.lastResult().status == AgentStatus::MaxStepsReached && f.agent.lastResult().steps == 2 && f.agent.lastResult().tool_calls == 2, "Wrong budget result");
    });
    test("deny_never_executes_tool", [] {
        Fixture f({call, final});
        f.registry.denyTool("lookup");
        f.run();
        check(f.tool->calls == 0 && f.llm->requests.size() == 2 && f.events.size() == 2, "Denied tool executed or event lost");
        check(f.trace == std::vector<std::string>{"llm:1", "hook:1", "llm:2", "hook:2"}, "Denied execution order");
        check(f.events[0].tool_result && !f.events[0].tool_result->success && f.events[0].tool_result->message == "Tool execution denied by policy: lookup", "Denied result missing");
        check(f.events[0].error_message.empty() && !f.events[0].terminal_status, "Denial must be recoverable");
        check(f.llm->requests[1].back().content == "Observation: Loi Tool: Tool execution denied by policy: lookup", "Denied observation lost");
        check(f.agent.lastResult().success() && f.agent.lastResult().tool_calls == 1, "Tool attempts must include denial");
    });
    test("default_deny_without_allowlist", [] {
        Fixture f({call}, 1);
        f.registry.clearToolPolicy();
        f.run();
        check(f.tool->calls == 0 && !f.events.at(0).tool_result->success, "Default deny bypassed");
    });
    test("final_at_budget_boundary", [] {
        Fixture f({final}, 1);
        f.run();
        check(f.llm->requests.size() == 1 && f.tool->calls == 0 && f.events.size() == 1, "Unexpected boundary calls");
        check(f.events[0].terminal_status == AgentStatus::Completed && f.agent.lastResult().success(), "Final incorrectly marked as max_steps");
    });
    test("llm_error_emits_one_terminal_event", [] {
        Fixture f({final});
        f.llm->fail = true;
        f.run();
        check(f.llm->requests.size() == 1 && f.tool->calls == 0 && f.events.size() == 1, "Error started another step");
        const auto& event = f.events[0];
        check(!event.decision && !event.tool_result && !event.model_response && event.error_message == "Timeout: fake timeout", "Wrong error payload");
        check(event.terminal_status == AgentStatus::LLMError && f.agent.lastResult().status == AgentStatus::LLMError, "Wrong error status");
    });
    test("hook_exception_propagates_without_retry", [] {
        for (bool standard : {true, false}) {
            Fixture f({call, final});
            int hooks = 0;
            f.agent.setStepHook([&](const StepEvent& event) {
                ++hooks;
                check(event.tool_result && event.tool_result->success, "Hook invoked before action");
                std::cout << "StepEvent " << event_json(event).dump() << '\n';
                if (standard) throw std::runtime_error("hook failed");
                throw 42;
            });
            bool caught = false;
            try { f.agent.run("Tra cuu T1"); }
            catch (const std::runtime_error& error) { caught = standard && std::string(error.what()) == "hook failed"; }
            catch (int value) { caught = !standard && value == 42; }
            check(caught && hooks == 1 && f.llm->requests.size() == 1 && f.tool->calls == 1, "Hook exception swallowed or retried");
            check(f.agent.lastResult().status == AgentStatus::Running, "Unexpected result after exceptional abort");
            f.agent.setStepHook({});
            f.llm->requests.clear();
            f.agent.run("Tra cuu T1");
            check(f.agent.lastResult().success() && hooks == 1, "Cannot clear hook or reuse agent");
        }
    });
    std::cout << "SUMMARY " << Json({{"mode", "fake-only"}, {"passed", passed}, {"failed", failed}}).dump() << '\n';
    return failed ? 1 : 0;
}
