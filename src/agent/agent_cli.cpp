#include "agent/agent_cli.h"
#include "agent/agent_loop.h"
#include "agent/ToolRegistry.h"
#include "agent/SkillLoader.h"
#include "client/ollama_client.h"
#include "tools/calculator_tool.h"
#if defined(EDUSCHEDULE_HAS_SQLITE)
#include "models/sqlite_task_repository.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/TaskLookupTool.h"
#include "tools/ics_exporter_tool.h"
#endif
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>

namespace edu_schedule {
namespace {
using Json = nlohmann::json;

// Adapter chỉ đổi JSON arguments thành input của CalculatorTool TASK-11.
class JsonCalculator final : public ITool {
public:
    std::string_view name() const noexcept override { return "calculator"; }
    std::string_view description() const noexcept override {
        return "Calculate arithmetic. Arguments: {\"expression\":\"15 + 17\"}. "
               "Use this tool for arithmetic instead of computing by yourself.";
    }
    ToolResult execute(std::string_view input) override {
        const auto value = Json::parse(input);
        if (!value.is_object() || value.size() != 1 || !value.contains("expression") ||
            !value["expression"].is_string()) return {false, "Expected a string expression."};
        return calculator_.execute(value["expression"].get<std::string>());
    }
private:
    CalculatorTool calculator_;
};

long positive(const std::string& value) {
    std::size_t end = 0;
    const auto result = std::stol(value, &end);
    if (end != value.size() || result < 1 || result > 2147483647L) {
        throw std::invalid_argument("Can so nguyen duong: " + value);
    }
    return result;
}

struct DomainOptions {
    std::optional<std::filesystem::path> database;
    std::optional<std::filesystem::path> schedule;
    std::optional<std::string> planningEnd;
    std::optional<std::string> now;

    bool requested() const {
        return database || schedule || planningEnd || now;
    }
};

#if defined(EDUSCHEDULE_HAS_SQLITE)
TimePoint utcTime(std::string_view text) {
    using namespace std::chrono;
    long long value = 0;
    const auto end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end
        || value < ceil<seconds>(TimePoint::duration::min()).count()
        || value > floor<seconds>(TimePoint::duration::max()).count()) {
        throw std::invalid_argument("Expected a representable Unix UTC timestamp in seconds.");
    }
    return TimePoint{duration_cast<TimePoint::duration>(seconds{value})};
}

TimeSlot readTimeSlot(const Json& item) {
    const auto& start = item.at("start_utc_seconds");
    const auto& end = item.at("end_utc_seconds");
    if (!start.is_number_integer() || !end.is_number_integer()) {
        throw std::invalid_argument("Schedule timestamps must be integer UTC seconds.");
    }
    const TimeSlot slot{utcTime(start.dump()), utcTime(end.dump())};
    if (!slot.isValid()) {
        throw std::invalid_argument("Schedule slot start must precede end.");
    }
    return slot;
}

SessionStatus readSessionStatus(const std::string& status) {
    if (status == "Planned") return SessionStatus::Planned;
    if (status == "Completed") return SessionStatus::Completed;
    if (status == "Missed") return SessionStatus::Missed;
    if (status == "Cancelled") return SessionStatus::Cancelled;
    throw std::invalid_argument("Unknown study session status: " + status);
}

Schedule readCurrentSchedule(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open schedule: " + path.string());

    const auto input = Json::parse(file);
    const auto& events = input.at("fixed_events");
    const auto& sessions = input.at("study_sessions");
    if (!events.is_array() || !sessions.is_array()) {
        throw std::invalid_argument("Schedule needs fixed_events and study_sessions arrays.");
    }

    Schedule schedule;
    for (const auto& item : events) {
        schedule.fixedEvents.push_back({
            item.at("id").get<std::string>(), item.at("title").get<std::string>(),
            readTimeSlot(item)
        });
    }
    for (const auto& item : sessions) {
        schedule.studySessions.push_back({
            item.at("id").get<std::string>(), item.at("task_id").get<std::string>(),
            readTimeSlot(item), item.at("is_locked").get<bool>(),
            readSessionStatus(item.at("status").get<std::string>())
        });
    }
    return schedule;
}

void registerDomainTools(const DomainOptions& options, std::optional<Scheduler>& scheduler,
                         ToolRegistry& registry, const std::filesystem::path& calendar) {
    const auto now = options.now ? utcTime(*options.now) : std::chrono::system_clock::now();
    const auto planningEnd = utcTime(*options.planningEnd);
    if (planningEnd <= now) {
        throw std::invalid_argument("--planning-end-utc-seconds must be after now.");
    }
    const auto currentSchedule = readCurrentSchedule(*options.schedule);
    if (!std::filesystem::is_regular_file(*options.database)
        || std::filesystem::file_size(*options.database) == 0) {
        throw std::invalid_argument("--db must point to an existing nonempty SQLite file.");
    }
    const auto repo = std::make_shared<SqliteTaskRepository>(*options.database);
    const auto tasks = repo->findAll();

    const auto validator = std::make_shared<ConstraintValidator>();
    const auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
    scheduler.emplace(validator, strategy);
    const auto proposalStore = std::make_shared<ScheduleProposalStore>();

    registry.setTaskRepository(repo);
    registry.setAutoSyncResults(false); // Preview must never rewrite the source tasks.
    registry.registerTool(std::make_unique<TaskLookupTool>(repo));
    registry.registerTool(std::make_unique<ScheduleSolverTool>(
        *scheduler, tasks, currentSchedule, now, planningEnd, proposalStore));
    registry.registerTool(std::make_unique<ConflictCheckerTool>(
        *validator, tasks, currentSchedule, Schedule{}, now, proposalStore));
    registry.registerTool(std::make_unique<ICSExporterTool>(calendar, nullptr, proposalStore, repo));
    registry.allowTool("ics_exporter");
    registry.allowTool("task_lookup");
    registry.allowTool("schedule_solver");
    registry.allowTool("conflict_checker");
}

// Restrict the CLI exporter to a checked preview and a caller-controlled directory.
class DomainAgent final : public AgentLoop {
    std::filesystem::path calendar_;
    bool complete_ = false;
    bool checked_ = false;
public:
    DomainAgent(std::shared_ptr<LLMClient> client, int steps, std::filesystem::path calendar)
        : AgentLoop(std::move(client), steps), calendar_(std::move(calendar)) {}

    ToolResult act(const AgentDecision& decision) override {
        if (calendar_.empty()) return AgentLoop::act(decision);
        const auto& call = std::get<ToolCallAction>(decision);
        if (call.tool_name == "ics_exporter") {
            if (!checked_ || !complete_) return {false, "Check a complete proposal before export"};
            const auto args = Json::parse(call.arguments, nullptr, false);
            if (args != Json{{"source","proposal"}} &&
                args != Json{{"source","proposal"},{"output_path","study.ics"}})
                return {false, "Expected source=proposal and no custom output path"};
            if (std::filesystem::exists(std::filesystem::symlink_status(calendar_)))
                return {false, "Refusing to overwrite study.ics"};
            auto result = AgentLoop::act(ToolCallAction{"ics_exporter", R"({"source":"proposal"})"});
            if (result.success) {
                std::ifstream file(calendar_, std::ios::binary);
                std::string bytes{std::istreambuf_iterator<char>(file), {}};
                if (file.bad() || bytes.empty()) return {false, "Cannot read exported calendar"};
                result.evidence_json = Json{{"path",calendar_.string()},{"ics",bytes}}.dump();
            }
            return result;
        }
        auto result = AgentLoop::act(decision);
        if (call.tool_name == "schedule_solver") {
            checked_ = false;
            complete_ = result.success && Json::parse(result.message).at("status") == "Scheduled";
        } else if (call.tool_name == "conflict_checker") {
            checked_ = result.success;
            if (checked_) {
                const auto& checker = dynamic_cast<const ConflictCheckerTool&>(*tool_registry_->findTool(call.tool_name));
                result.checked_schedule_json = ScheduleSolverTool::scheduleJson(checker.checkedSchedule());
            }
        }
        return result;
    }
};
#endif

// Tìm skills/ cạnh source root hoặc cạnh executable, không dựa vào cwd của demo.
std::filesystem::path find_skills_directory(const char* executable) {
    std::error_code error;
    auto directory = std::filesystem::absolute(executable, error).parent_path();
    if (error) directory = std::filesystem::current_path();
    const auto fallback = directory / "skills";
    while (!directory.empty()) {
        if (std::filesystem::is_directory(directory / "skills", error)) {
            return directory / "skills";
        }
        const auto parent = directory.parent_path();
        if (parent == directory) break;
        directory = parent;
    }
    return fallback; // R08 trả tập rỗng khi thư mục không tồn tại.
}

} // namespace

Json step_event_to_json(const StepEvent& event) {
    Json data = {{"step_index", event.step_index}, {"thought", event.thought},
        {"observation", event.observation}, {"duration_ms", event.duration_ms},
        {"is_loop_warning", event.is_loop_warning}, {"loop_message", event.loop_message},
        {"error_message", event.error_message}, {"decision", nullptr},
        {"tool_result", nullptr}, {"terminal_status", nullptr}, {"model_response", nullptr}};
    if (event.decision) {
        if (const auto* call = std::get_if<ToolCallAction>(&*event.decision)) {
            data["decision"] = {{"tool_name", call->tool_name}, {"arguments", call->arguments}};
        } else data["decision"] = {{"final_answer", std::get<FinalAnswerAction>(*event.decision).answer}};
    }
    if (event.tool_result) data["tool_result"] = {
        {"success", event.tool_result->success}, {"message", event.tool_result->message}};
    if (event.tool_result && !event.tool_result->checked_schedule_json.empty())
        data["checked_schedule"] = Json::parse(event.tool_result->checked_schedule_json);
    if (event.tool_result && !event.tool_result->evidence_json.empty())
        data["evidence"] = Json::parse(event.tool_result->evidence_json);
    if (event.terminal_status) data["terminal_status"] = to_string(*event.terminal_status);
    if (event.model_response) {
        const auto& response = *event.model_response;
        data["model_response"] = {{"content", response.content}, {"model_used", response.model_used},
            {"truncated", response.truncated}, {"total_tokens", response.total_tokens},
            {"latency_ms", response.latency_ms}};
    }
    return data;
}
int run_agent_application(int argc, char* argv[]) {
    try {
        LLMConfig config;
        config.model_name.clear();
        config.temperature = 0.0f;
        std::string goal, output = "output/agent_result.json";
        std::filesystem::path skills_directory;
        int max_steps = 8;
        bool kaggle = false, explicit_url = false;
        DomainOptions domain;
        for (int i = 2; i < argc; ++i) {
            const std::string option = argv[i];
            if (option == "--help") {
                std::cout << "ai_agent --agent --model MODEL --goal TEXT [--url URL | --kaggle] "
                             "[--max-steps 8] [--output output/agent_result.json]\n"
                             "Options: --temperature --max-tokens --timeout-ms --connect-timeout-ms --skills-dir\n"
                             "Domain tools (all three options required, SQLite build): "
                             "--db PATH --schedule PATH --planning-end-utc-seconds N [--now-utc-seconds N]\n"
                             "ICS: checked proposal only, study.ics beside --output (no overwrite).\n";
                return 0;
            }
            if (option == "--kaggle") { kaggle = true; continue; }
            if (i + 1 == argc) throw std::invalid_argument("Thieu gia tri cho " + option);
            const std::string value = argv[++i];
            if (option == "--model") config.model_name = value;
            else if (option == "--url") { explicit_url = true; config.base_url = value; }
            else if (option == "--goal") goal = value;
            else if (option == "--output") output = value;
            else if (option == "--db") domain.database = std::filesystem::path(value);
            else if (option == "--schedule") domain.schedule = std::filesystem::path(value);
            else if (option == "--planning-end-utc-seconds") domain.planningEnd = value;
            else if (option == "--now-utc-seconds") domain.now = value;
            else if (option == "--skills-dir") skills_directory = value;
            else if (option == "--max-steps") max_steps = static_cast<int>(positive(value));
            else if (option == "--max-tokens") config.max_tokens = static_cast<int>(positive(value));
            else if (option == "--timeout-ms") config.timeout_ms = positive(value);
            else if (option == "--connect-timeout-ms") config.connect_timeout_ms = positive(value);
            else if (option == "--temperature") {
                std::size_t end = 0;
                const auto temperature = std::stod(value, &end);
                if (end != value.size() || !std::isfinite(temperature) || temperature < 0 || temperature > 2) {
                    throw std::invalid_argument("temperature: tu 0 den 2.");
                }
                config.temperature = static_cast<float>(temperature);
            } else throw std::invalid_argument("Tham so khong hop le: " + option);
        }
        if (kaggle && explicit_url) throw std::invalid_argument("Cannot combine --kaggle and --url");
        if (config.model_name.find_first_not_of(" \t\r\n") == std::string::npos ||
            goal.find_first_not_of(" \t\r\n") == std::string::npos) {
            throw std::invalid_argument("Can --model va --goal.");
        }
#if defined(EDUSCHEDULE_HAS_SQLITE)
        // Registry owns tools borrowing the Scheduler. Destroy Registry first.
        std::optional<Scheduler> scheduler;
        std::filesystem::path calendar;
#endif
        ToolRegistry registry;
        if (domain.requested()) {
            if (!domain.database || !domain.schedule || !domain.planningEnd) {
                throw std::invalid_argument(
                    "Supply --db, --schedule and --planning-end-utc-seconds together.");
            }
#if defined(EDUSCHEDULE_HAS_SQLITE)
            calendar = std::filesystem::path(output).parent_path() / "study.ics";
            if (std::filesystem::path(output).filename() == "study.ics")
                throw std::invalid_argument("Use a separate JSON output path");
            registerDomainTools(domain, scheduler, registry, calendar);
#else
            throw std::runtime_error("Domain tools require a build with SQLite3.");
#endif
        }
        CurlGlobalGuard guard;
        auto client = std::make_shared<OllamaClient>(config);
        if (kaggle) client->use_kaggle_environment();
        registry.registerTool(std::make_unique<JsonCalculator>());
        registry.allowTool("calculator");
        const SkillLoader skills(skills_directory.empty()
            ? find_skills_directory(argv[0]) : skills_directory);
#if defined(EDUSCHEDULE_HAS_SQLITE)
        DomainAgent agent(client, max_steps, calendar);
#else
        AgentLoop agent(client, max_steps);
#endif
        agent.setStrictJsonProtocol(true);
        agent.setToolRegistry(registry);
        agent.setSkillLoader(skills); // skills sống đến sau khi agent bị hủy.
        Json events = Json::array();
        agent.setStepHook([&](const StepEvent& event) { events.push_back(step_event_to_json(event)); });
        agent.run(goal);
        const auto& result = agent.lastResult();
        Json history = Json::array();
        for (const auto& message : agent.history()) {
            history.push_back({{"role", message.role}, {"content", message.content}});
        }
        Json data = {{"task", domain.requested() ? "R10" : "TASK-025"}, {"source", "ollama"},
            {"model_requested", config.model_name}, {"status", to_string(result.status)},
            {"success", result.success()}, {"answer", result.answer}, {"steps", result.steps},
            {"tool_calls", result.tool_calls}, {"events", events}, {"history", history}};
        const std::filesystem::path path(output);
        if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary);
        if (!file) throw std::runtime_error("Khong tao duoc file: " + output);
        file << data.dump(2) << '\n';
        file.close();
        if (!file) throw std::runtime_error("Khong ghi duoc file: " + output);
        std::cout << data.dump(2) << '\n';
        return result.success() ? 0 : 2;
    } catch (const std::exception& error) {
        std::cerr << "Loi Agent: " << error.what() << '\n';
        return 1;
    }
}
} // namespace edu_schedule
