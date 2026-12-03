#include "agent/agent_loop.h"
#include "agent/ToolRegistry.h"
#include "models/TaskRepository.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleSolverTool.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace edu_schedule;
using namespace std::chrono;
using namespace std::chrono_literals;
using Json = nlohmann::json;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

class ScriptedClient final : public LLMClient {
public:
    std::vector<std::string> replies;
    std::vector<std::vector<ChatMessage>> requests;

    LLMResult chat(const std::vector<ChatMessage>& messages) override {
        const auto index = requests.size();
        requests.push_back(messages);
        require(index < replies.size(), "Agent made an unexpected LLM call");
        LLMResponse response;
        response.content = replies.at(index);
        response.model_used = "core03-integration-mock";
        return response;
    }
    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    LLMConfig config_;
};

std::string call(const char* tool, const Json& arguments) {
    return Json{{"tool_name", tool}, {"arguments", arguments}}.dump();
}

void scenario(const Scheduler& scheduler, const ConstraintValidator& validator,
              const std::vector<Task>& tasks, const Schedule& current,
              TimePoint now, TimePoint end, const Json& command,
              const char* expectedStatus, bool validCommand, bool solverSuccess,
              bool runChecker, int expectedMissing) {
    InMemoryTaskRepository repository;
    for (const auto& task : tasks) {
        require(repository.add(task), "Repository rejected integration input");
    }
    auto snapshot = repository.findAll();
    std::sort(snapshot.begin(), snapshot.end(), [](const Task& a, const Task& b) {
        return a.id < b.id;
    });
    auto store = std::make_shared<ScheduleProposalStore>();
    ToolRegistry registry;
    registry.registerTool(std::make_unique<ScheduleSolverTool>(
        scheduler, snapshot, current, now, end, store));
    registry.registerTool(std::make_unique<ConflictCheckerTool>(
        validator, snapshot, current, Schedule{}, now, store));
    registry.allowTool("schedule_solver");
    registry.allowTool("conflict_checker");

    auto client = std::make_shared<ScriptedClient>();
    client->replies.push_back(call("schedule_solver", command));
    if (runChecker) {
        client->replies.push_back(call("conflict_checker", Json::object()));
    }
    client->replies.push_back(Json{{"final_answer", "Preview only; awaiting confirmation"}}.dump());

    AgentLoop agent(client, 4);
    agent.setToolRegistry(registry);
    std::vector<StepEvent> events;
    agent.setStepHook([&](const StepEvent& event) { events.push_back(event); });
    require(agent.run("Prepare a schedule preview") == "Preview only; awaiting confirmation",
            "Agent did not finish the scripted preview flow");
    require(agent.lastResult().success()
                && agent.lastResult().tool_calls == (runChecker ? 2 : 1),
            "Real AgentLoop or parser failed to execute the expected tools");
    require(events.size() == client->replies.size() && events.front().tool_result.has_value(),
            "Agent hook did not receive tool results");
    const auto& solved = *events.front().tool_result;
    require(solved.success == solverSuccess, "Agent observed the wrong solver success flag");
    const Json output = Json::parse(solved.message);
    require(output.at("status") == expectedStatus, "Agent observed the wrong scheduling status");
    require(output.at("committed") == false && output.at("preview_only") == true
                && output.at("requires_confirmation") == true,
            "Agent integration must keep the result as an uncommitted preview");
    require(client->requests.at(1).back().content ==
                std::string("Observation: ") + (solverSuccess ? "" : "Loi Tool: ") + solved.message,
            "Tool JSON was lost or altered before the next LLM call");
    require(store->latestProposal.has_value() == validCommand,
            "Proposal store did not reflect the command result");
    if (runChecker) {
        require(events.at(1).tool_result.has_value()
                    && events.at(1).tool_result->success == solverSuccess,
                "Tool 7 accepted an invalid result or rejected a valid preview");
    }
    if (expectedMissing >= 0) {
        require(output.at("unscheduled_tasks").size() == 1
                    && output.at("unscheduled_tasks")[0].at("missing_minutes") == expectedMissing,
                "Agent lost the exact amount of unscheduled work");
    }
    if (solverSuccess) {
        require(validator.validateSchedule(store->latestProposal->proposedSchedule,
                    current, snapshot, now).isValid(),
                "Successful Agent preview violates hard constraints");
    }
    require(repository.findAll().size() == tasks.size(), "Preview changed repository size");
    for (const auto& task : repository.findAll()) {
        const auto original = std::find_if(tasks.begin(), tasks.end(), [&](const Task& value) {
            return value.id == task.id;
        });
        require(original != tasks.end() && task.remainingMinutes == original->remainingMinutes
                    && task.deadline == original->deadline && task.status == original->status,
                "Preview changed stored task progress, deadline or status");
    }
}
} // namespace

int main() {
    try {
        const TimePoint now = sys_days{2026y/November/27} + 1h;
        auto validator = std::make_shared<ConstraintValidator>();
        auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
        Scheduler scheduler(validator, strategy);
        std::vector<Task> tasks{
            {"A", "Prerequisite", "OOP", now + 4h, 60, 60,
             Priority::Low, TaskStatus::Todo, {}},
            {"B", "Dependent", "OOP", now + 4h, 60, 60,
             Priority::High, TaskStatus::Todo, {"A"}}
        };
        const Json preview{{"operation", "preview"}};
        scenario(scheduler, *validator, tasks, Schedule{}, now, now + 4h,
                 preview, "Scheduled", true, true, true, -1);

        const std::vector<Task> shortTasks{
            {"SHORT", "Two hours of work", "OOP", now + 1h, 120, 120,
             Priority::High, TaskStatus::Todo, {}}
        };
        scenario(scheduler, *validator, shortTasks, Schedule{}, now, now + 1h,
                 preview, "PartiallyScheduled", true, true, true, 60);

        Schedule busy;
        busy.fixedEvents.push_back({"class", "Class", {now, now + 1h}});
        scenario(scheduler, *validator, shortTasks, busy, now, now + 1h,
                 preview, "Infeasible", true, false, false, 120);

        Schedule missed;
        missed.studySessions.push_back({"missed-b", "B", {now - 1h, now},
            false, SessionStatus::Missed});
        missed.studySessions.push_back({"locked-a", "A", {now, now + 1h},
            true, SessionStatus::Planned});
        scenario(scheduler, *validator, tasks, missed, now, now + 4h,
                 {{"operation", "recovery_preview"}, {"missed_session_id", "missed-b"}},
                 "Scheduled", true, true, true, -1);

        scenario(scheduler, *validator, tasks, Schedule{}, now, now + 4h,
                 {{"operation", "commit"}}, "NeedsConfirmation", false, false, true, -1);
        std::cout << "PASS: real AgentLoop/parser -> Repository/Registry -> Tool 6 -> Tool 7; "
                     "full, partial, infeasible, Recovery and invalid-command scenarios\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
