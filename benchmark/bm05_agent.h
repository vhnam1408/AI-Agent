#pragma once
#include "r15_setup.h"

#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "client/tool_parser.h"
#include "models/TaskRepository.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/file_tool.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>

namespace edu_schedule {

// One instance per run. Only BM-05 grants file access, restricted to CORE-03.
class R15Agent final : public AgentLoop {
    using Json = nlohmann::json;
    std::filesystem::path directory_;
    std::shared_ptr<ConstraintValidator> validator_ = std::make_shared<ConstraintValidator>();
    Scheduler scheduler_{validator_, std::make_shared<UrgencySlackPriorityStrategy>()};
    std::string id_, seeded_;
    std::filesystem::path fixtures_, workspace_;
    Json evidence_;
    bool ready_ = false;
    ToolRegistry registry_; // destroyed before the scheduler and validator it borrows

    void resetTools() {
        registry_ = ToolRegistry{};
        ready_ = false;
        if (id_ != "BM-05") return;
        registry_.registerTool(std::make_unique<ReadFileTool>(directory_));
        registry_.allowTool("read_file");
    }

    static TimePoint timestamp(const Json& value) {
        using namespace std::chrono;
        if (!value.is_number_integer() || value < 946684800 || value >= 4102444800LL)
            throw std::invalid_argument("Invalid UTC seconds in BM-05 input");
        return TimePoint{seconds{value.get<long long>()}};
    }

    void bindSnapshot(const Json& input) {
        const auto now = timestamp(input.at("now_utc_seconds"));
        const auto end = timestamp(input.at("planning_end_utc_seconds"));
        const auto& current = input.at("current_schedule");
        if (input.at("time_format") != "unix_seconds_utc" || input.at("display_timezone") != "UTC+07:00"
            || end <= now || !current.at("fixed_events").is_array()
            || current.at("study_sessions") != Json::array() || !input.at("tasks").is_array()
            || input.at("tasks").empty())
            throw std::invalid_argument("Unsupported BM-05 snapshot");
        Schedule schedule;
        for (const auto& event : current.at("fixed_events")) {
            TimeSlot slot{timestamp(event.at("start_utc_seconds")), timestamp(event.at("end_utc_seconds"))};
            if (!slot.isValid()) throw std::invalid_argument("Invalid fixed event");
            schedule.fixedEvents.push_back({event.at("id"), event.at("title"), slot});
        }
        // Registry auto-sync expects id and discards deadlines. Import CORE-03 explicitly.
        auto repo = std::make_shared<InMemoryTaskRepository>();
        for (const auto& row : input.at("tasks")) {
            Task task;
            task.id = row.at("task_id").get<std::string>();
            task.title = row.at("title").get<std::string>();
            task.courseId = row.at("course_id").get<std::string>();
            task.deadline = timestamp(row.at("official_deadline_utc_seconds"));
            task.dependencies = row.at("dependencies").get<std::vector<std::string>>();
            const auto& priority = row.at("priority");
            if (priority == "High") task.priority = Priority::High;
            else if (priority == "Mid") task.priority = Priority::Mid;
            else if (priority == "Low") task.priority = Priority::Low;
            else throw std::invalid_argument("Invalid task priority");
            const auto minutes = [](const Json& n) {
                if (!n.is_number_integer() || n <= 0 || n > std::numeric_limits<int>::max())
                    throw std::invalid_argument("Invalid task duration");
                return n.get<int>();
            };
            task.estimatedMinutes = minutes(row.at("estimated_minutes"));
            task.remainingMinutes = minutes(row.at("remaining_minutes"));
            if (row.at("status") != "Todo" || !repo->add(task))
                throw std::invalid_argument("Invalid or duplicate BM-05 task");
        }
        auto tasks = repo->findAll();
        std::ranges::sort(tasks, {}, &Task::id);
        auto store = std::make_shared<ScheduleProposalStore>();
        registry_.setTaskRepository(repo);
        registry_.setAutoSyncResults(false); // preview output must not overwrite imported tasks
        registry_.registerTool(std::make_unique<ScheduleSolverTool>(
            scheduler_, tasks, schedule, now, end, store));
        registry_.allowTool("schedule_solver");
        if (id_ == "BM-06") {
            registry_.registerTool(std::make_unique<ICSExporterTool>(workspace_ / "study.ics", nullptr, store, repo));
            registry_.allowTool("ics_exporter");
            return;
        }
        registry_.registerTool(std::make_unique<ConflictCheckerTool>(
            *validator_, tasks, schedule, Schedule{}, now, store));
        registry_.allowTool("conflict_checker");
    }

    void onStart(std::string_view goal) override {
        resetTools();
        if (id_ == "BM-06") bindSnapshot(Json::parse(r15::read(directory_ / "valid_request.json")));
        if (id_ == "BM-07") {
            auto db = workspace_ / "memory.db";
            auto memory = std::make_unique<MemorySearchTool>(db);
            if (!memory->initializeDatabase()) throw std::runtime_error("Memory initialization failed");
            r15::seed(db, fixtures_ / "bm07_memory.sql");
            seeded_ = r15::read(db);
            registry_.registerTool(std::move(memory));
            registry_.registerTool(std::make_unique<CalculatorTool>());
            registry_.allowTool("memory_search");
            registry_.allowTool("calculator");
        }
        if (id_ == "BM-08") {
            try {
                bindSnapshot(r15::vision(*llm_client_, fixtures_, evidence_));
            } catch (const std::exception& error) {
                // No StepEvent exists yet. Preserve the validated snapshot without HTTP or image bytes.
                std::ofstream file(workspace_ / "vision_BM-08.json", std::ios::binary);
                file << evidence_.dump(2) << '\n';
                file.close();
                if (!file) throw std::runtime_error(std::string(error.what()) + " (cannot save Vision evidence)");
                throw;
            }
        }
        AgentLoop::onStart(goal);
        if (id_ == "BM-06")
            history_.front().content +=
                " In final_answer encode a JSON string with file (the exact relative output_path, "
                "no workspace prefix) and events (integer from the successful export).";
        if (id_ == "BM-07")
            history_.front().content +=
                R"( Return exactly {"tool_name":"NAME","arguments":{...}} or {"final_answer":"..."}. )"
                "No other keys or Markdown. memory_search takes query (string) and limit (integer). "
                "calculator takes expression (string). Encode the final report as a JSON string "
                "with memory_id (string), compensation_factor (number), adjusted_minutes (integer).";
        if (id_ == "BM-08")
            history_.push_back(ChatMessage::user("Vision already verified. Confirmed interval in UTC seconds, "
                "display timezone UTC+07:00. Use a single integer for planned_minutes. " + evidence_.at("resume").dump()));
        if (id_ != "BM-05") return;
        history_.front().content +=
            "After loading the file, schedule_solver accepts {} for preview and "
            "conflict_checker accepts {} for the latest preview. Encode the report as a JSON string inside final_answer.";
    }

    AgentDecision parseDecision(const std::string& raw) override {
        if (id_ != "BM-07") return AgentLoop::parseDecision(raw);
        const auto obj = parse_json_object(raw);
        auto decision = AgentLoop::parseDecision(obj.dump());
        if (const auto* call = std::get_if<ToolCallAction>(&decision)) {
            if (obj.size() != 2 || !obj.contains("tool_name") || !obj.contains("arguments") ||
                !obj.at("arguments").is_object())
                throw std::invalid_argument("BM-07 expects tool_name and object arguments only");
            const auto& args = obj.at("arguments");
            if (call->tool_name == "memory_search") {
                if (args.size() != 2 || !args.contains("query") || !args.at("query").is_string() ||
                    args.at("query") != "CS202-UML" || !args.contains("limit") ||
                    !args.at("limit").is_number_integer() || args.at("limit") != 1)
                    throw std::invalid_argument("BM-07 requires the requested query and integer limit 1");
            } else if (call->tool_name != "calculator" || args.size() != 1 ||
                       !args.contains("expression") || !args.at("expression").is_string() ||
                       args.at("expression").get_ref<const std::string&>().find_first_not_of(" \t\r\n") == std::string::npos)
                throw std::invalid_argument("BM-07 requires a nonempty calculator expression");
        } else {
            const auto report = parse_json_object(std::get<FinalAnswerAction>(decision).answer);
            if (report.size() != 3 || !report.contains("memory_id") || !report.at("memory_id").is_string() ||
                !report.contains("compensation_factor") || !report.at("compensation_factor").is_number() ||
                !report.contains("adjusted_minutes") || !report.at("adjusted_minutes").is_number_integer())
                throw std::invalid_argument("BM-07 invalid duration report schema");
        }
        return decision;
    }

    ToolResult act(const AgentDecision& decision) override {
        const auto& call = std::get<ToolCallAction>(decision);
        if (call.tool_name == "ics_exporter") {
            const auto args = Json::parse(call.arguments);
            if (!ready_ || args != Json{{"source","proposal"},{"output_path","study.ics"}} ||
                std::filesystem::exists(workspace_ / "study.ics"))
                return {false, "Expected complete fresh proposal and study.ics"};
            auto result = registry_.execute(call.tool_name, R"({"source":"proposal"})");
            if (result.success) {
                const auto path = workspace_ / "study.ics";
                const auto actual = path.string();
                if (!result.message.ends_with(actual)) return {false, "Unexpected exporter destination"};
                result.evidence_json = Json{{"ics",r15::read(path)},{"export_message",result.message}}.dump();
                // Expose the same logical path as the tool argument, keeping the physical path in evidence.
                result.message.replace(result.message.size()-actual.size(), actual.size(), path.filename().string());
            }
            return result;
        }
        if (call.tool_name == "calculator") {
            const auto args = Json::parse(call.arguments);
            if (!ready_ || args.size()!=1 || !args.contains("expression") || !args.at("expression").is_string())
                return {false,"Expected memory and expression"};
            auto result = registry_.execute(call.tool_name, args.at("expression").get<std::string>());
            result.evidence_json = Json{{"unchanged",seeded_ == r15::read(workspace_ / "memory.db")}}.dump();
            return result;
        }
        if (call.tool_name == "read_file") {
            resetTools(); // a failed reread must invalidate the previous proposal too
            if (Json::parse(call.arguments, nullptr, false) != Json{{"path", "valid_request.json"}})
                return {false, "Expected path valid_request.json"};
            auto result = AgentLoop::act(decision);
            if (!result.success) return result;
            try {
                bindSnapshot(Json::parse(result.message));
            } catch (const std::exception& error) {
                resetTools();
                return {false, std::string("Invalid BM-05 input: ") + error.what()};
            }
            return result;
        }
        if (id_ == "BM-08" && call.tool_name == "conflict_checker" && !ready_)
            return {false, "No complete preview"};
        auto result = AgentLoop::act(decision);
        if (call.tool_name == "schedule_solver") {
            ready_ = false;
            if (result.success) {
                const auto p = Json::parse(result.message);
                ready_ = p.at("status") == "Scheduled" && p.at("unscheduled_tasks").empty()
                    && !p.at("proposed_schedule").at("study_sessions").empty();
            }
            if (id_ == "BM-08") result.evidence_json = evidence_.dump();
        }
        if (call.tool_name == "memory_search") {
            ready_ = false;
            if (result.success) {
                const auto rows = Json::parse(result.message).at("results");
                if (!rows.empty()) {
                    int estimated = 0, actual = 0;
                    ready_ = rows.at(0).at("source_id") == "CS202-UML" &&
                        std::sscanf(rows.at(0).at("content").get<std::string>().c_str(),
                            "CS202-UML estimated_minutes=%d actual_minutes=%d", &estimated, &actual) == 2 &&
                        estimated > 0 && actual > 0;
                }
            }
        }
        if (call.tool_name == "conflict_checker" && result.success) {
            const auto& checker = dynamic_cast<const ConflictCheckerTool&>(*registry_.findTool(call.tool_name));
            result.checked_schedule_json = ScheduleSolverTool::scheduleJson(checker.checkedSchedule());
        }
        return result;
    }

public:
    ~R15Agent() override {
        if (id_ == "BM-07") {
            std::error_code ec;
            std::filesystem::remove(workspace_ / "memory.db", ec);
            std::filesystem::remove(workspace_, ec);
        }
    }
    R15Agent(std::shared_ptr<LLMClient> client, int budget, const std::filesystem::path& root,
             const std::string& id, const std::filesystem::path& output)
        : AgentLoop(std::move(client), budget), directory_(root / "tests/fixtures/core03") {
        id_ = id;
        fixtures_ = root / "benchmark/fixtures";
        if (id == "BM-08") workspace_ = output;
        if (id == "BM-06" || id == "BM-07") {
            workspace_ = output / (id + "-" + std::to_string(std::random_device{}()));
            if (!std::filesystem::create_directory(workspace_)) throw std::runtime_error("Workspace collision");
        }
        setToolRegistry(registry_);
        setStrictJsonProtocol(true);
    }
};

} // namespace edu_schedule
