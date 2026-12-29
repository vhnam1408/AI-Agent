// Batch CLI đánh giá benchmark chính thức (hợp nhất REM-502 & R15):
// Nạp tasks.json (bộ 11 ca chuẩn) hoặc fixtures/r15.json (BM-05..08), thiết lập môi trường cô lập
// & ToolRegistry production / R15Agent tương ứng, chạy qua HarnessRunner (--mode offline|mock|ollama),
// chấm điểm bằng DispatchingEvaluator (Strategy Pattern), xuất trajectory_<id>.json + eval_summary.json.
#include "agent/SkillLoader.h"
#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "bm05_agent.h"
#include "client/llm_client.h"
#include "client/ollama_client.h"
#include "harness/environment.h"
#include "harness/evaluator.h"
#include "harness/harness_runner.h"
#include "models/TaskRepository.h"
#include "scheduler/constraint_validator.h"
#include "scheduler/priority_strategy.h"
#include "scheduler/scheduler.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleProposalStore.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/TaskLookupTool.h"
#include "tools/calculator_tool.h"
#include "tools/exec_tool.h"
#include "tools/file_tool.h"
#include "tools/ics_exporter_tool.h"
#include "tools/task_decomposer.h"
#include "tools/task_management_tool.h"
#include "tools/web_search_tool.h"
#ifdef EDUSCHEDULE_HAS_SQLITE
#include "models/sqlite_task_repository.h"
#include "tools/memory_tool.h"
#endif

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

using namespace edu_schedule;
using Json = nlohmann::json;

namespace {

std::filesystem::path pathFromUtf8(std::string_view text) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

std::string pathToUtf8(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

constexpr int kExitOk = 0;
constexpr int kExitInputError = 1;
constexpr int kExitTaskFailed = 2;
constexpr int kExitWriteError = 3;

bool isR15Id(std::string_view id) {
    return id == "BM-05" || id == "BM-06" || id == "BM-07" || id == "BM-08";
}

bool isR15Task(const BenchmarkTask& task) {
    return isR15Id(task.id) && !task.functional.hasAnyCheck();
}

struct CliOptions {
    std::filesystem::path tasksPath = "benchmark/tasks.json";
    std::filesystem::path outputDir = "output/benchmark";
    std::filesystem::path skillsDir;
    std::string mode = "offline"; // "offline" | "mock" | "ollama"
    std::string model;
    std::string url;
    std::string taskFilter;
    std::optional<ToolCallingMode> toolMode;
    bool hasExplicitUrl = false;
    bool hasExplicitTimeout = false;
    float temperature = 0.0f;
    int maxTokens = 2048;
    long timeoutMs = 120000;
    bool verifySsl = true;
    bool showHelp = false;
};

// Adapter JSON cho CalculatorTool (khớp schema dùng trong agent_cli.cpp)
class JsonCalculator final : public ITool {
public:
    std::string_view name() const noexcept override { return "calculator"; }
    std::string_view description() const noexcept override {
        return "Calculate arithmetic. Arguments: {\"expression\":\"(127 * 36) + (485 / 5)\"}. "
               "Use this tool for arithmetic instead of computing manually.";
    }
    std::string_view schema() const noexcept override {
        return R"({"type":"object","properties":{"expression":{"type":"string","description":"Arithmetic expression to evaluate"}},"required":["expression"]})";
    }
    ToolResult execute(std::string_view input) override {
        const auto value = Json::parse(input, nullptr, false);
        if (value.is_discarded() || !value.is_object() || !value.contains("expression")
            || !value["expression"].is_string()) {
            return {false, "Expected JSON object with string field 'expression'."};
        }
        return calculator_.execute(value["expression"].get<std::string>());
    }
private:
    CalculatorTool calculator_;
};

class SchemaAnnotatedTool final : public ITool {
public:
    SchemaAnnotatedTool(std::unique_ptr<ITool> inner, std::string schemaJson)
        : inner_(std::move(inner)), schema_(std::move(schemaJson)) {}
    std::string_view name() const noexcept override { return inner_->name(); }
    std::string_view description() const noexcept override { return inner_->description(); }
    std::string_view schema() const noexcept override {
        const auto base = inner_->schema();
        return (base.empty() || base == "{}") ? std::string_view(schema_) : base;
    }
    ToolResult execute(std::string_view input) override { return inner_->execute(input); }
private:
    std::unique_ptr<ITool> inner_;
    std::string schema_;
};

std::unique_ptr<ITool> withSchema(std::unique_ptr<ITool> tool, std::string schemaJson) {
    return std::make_unique<SchemaAnnotatedTool>(std::move(tool), std::move(schemaJson));
}

// LLM giả cho --mode offline / --mode mock (chỉ dùng fake_script, không bao giờ dùng cho --mode ollama)
class ScriptedLLM final : public LLMClient {
public:
    ScriptedLLM(std::vector<std::string> script, std::string modelName)
        : script_(std::move(script)), modelName_(std::move(modelName)) {}

    LLMResult chat(const std::vector<ChatMessage>&) override {
        if (next_ >= script_.size()) {
            return make_error(LLMErrorType::InvalidRequest, "fake_script het cau tra loi");
        }
        LLMResponse response;
        response.content = script_[next_++];
        response.model_used = modelName_;
        return response;
    }
    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    std::vector<std::string> script_;
    std::string modelName_;
    std::size_t next_ = 0;
    LLMConfig config_;
};

struct SeedFile {
    std::string path;
    std::string content;
};

struct SeedMemory {
    std::string memoryId;
    std::string content;
    std::string sourceType = "note";
    std::string sourceId;
};

struct TaskSetupSpec {
    std::vector<SeedFile> files;
    std::vector<SeedMemory> memories;
    std::vector<Task> tasks;
    std::optional<DailyStudyWindow> studyWindow;
    std::optional<std::filesystem::path> imageFile;
    Schedule schedule;
    std::optional<TimePoint> now;
    std::optional<TimePoint> planningEnd;
    std::string fixtureFile;
    bool hasScheduling = false;
};

struct LoadedTask {
    BenchmarkTask task;
    TaskSetupSpec setup;
    std::vector<std::string> fakeScript;
};

TimePoint utcSecondsToTimePoint(long long sec) {
    return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::seconds{sec})};
}

Priority parsePriority(std::string_view s) {
    if (s == "High" || s == "high") return Priority::High;
    if (s == "Low" || s == "low") return Priority::Low;
    return Priority::Mid;
}

TaskStatus parseTaskStatus(std::string_view s) {
    if (s == "InProgress" || s == "in_progress") return TaskStatus::InProgress;
    if (s == "Done" || s == "done") return TaskStatus::Done;
    if (s == "Blocked" || s == "blocked") return TaskStatus::Blocked;
    if (s == "Cancelled" || s == "cancelled") return TaskStatus::Cancelled;
    return TaskStatus::Todo;
}

SessionStatus parseSessionStatus(std::string_view s) {
    if (s == "Completed") return SessionStatus::Completed;
    if (s == "Missed") return SessionStatus::Missed;
    if (s == "Cancelled") return SessionStatus::Cancelled;
    return SessionStatus::Planned;
}

const auto kRepoRoot = std::filesystem::absolute(__FILE__).parent_path().parent_path();

std::filesystem::path findRepoPath(const char* executable, const std::filesystem::path& relative, bool wantDir) {
    std::error_code ec;
    const auto matches = [&](const std::filesystem::path& candidate) {
        ec.clear();
        return wantDir ? std::filesystem::is_directory(candidate, ec)
                       : std::filesystem::is_regular_file(candidate, ec);
    };
    const auto searchUp = [&](std::filesystem::path dir) -> std::optional<std::filesystem::path> {
        while (!dir.empty()) {
            const auto candidate = dir / relative;
            if (matches(candidate)) return candidate;
            const auto parent = dir.parent_path();
            if (parent == dir) break;
            dir = parent;
        }
        return std::nullopt;
    };
    if (const char* envRoot = std::getenv("EDUSCHEDULE_REPO_ROOT"); envRoot && *envRoot) {
        const auto candidate = std::filesystem::path(envRoot) / relative;
        if (matches(candidate)) return candidate;
    }
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec) {
        if (auto found = searchUp(cwd)) return *found;
    }
    if (executable && *executable) {
        const auto exeDir = std::filesystem::absolute(executable, ec).parent_path();
        if (!ec) {
            if (auto found = searchUp(exeDir)) return *found;
        }
    }
    const auto srcDir = std::filesystem::path(__FILE__).parent_path();
    if (!srcDir.empty()) {
        if (auto found = searchUp(srcDir)) return *found;
    }
    return relative;
}

// Parse một schedule JSON (dùng cho cả inline setup.schedule và benchmark/r13/*.json)
Schedule parseScheduleJson(const Json& schedObj) {
    Schedule schedule;
    if (schedObj.contains("fixed_events") && schedObj["fixed_events"].is_array()) {
        for (const auto& fe : schedObj["fixed_events"]) {
            schedule.fixedEvents.push_back({
                fe.at("id").get<std::string>(),
                fe.value("title", fe.at("id").get<std::string>()),
                {utcSecondsToTimePoint(fe.at("start_utc_seconds").get<long long>()),
                 utcSecondsToTimePoint(fe.at("end_utc_seconds").get<long long>())}
            });
        }
    }
    if (schedObj.contains("study_sessions") && schedObj["study_sessions"].is_array()) {
        for (const auto& ss : schedObj["study_sessions"]) {
            schedule.studySessions.push_back({
                ss.at("id").get<std::string>(),
                ss.at("task_id").get<std::string>(),
                {utcSecondsToTimePoint(ss.at("start_utc_seconds").get<long long>()),
                 utcSecondsToTimePoint(ss.at("end_utc_seconds").get<long long>())},
                ss.value("is_locked", false),
                parseSessionStatus(ss.value("status", "Planned"))
            });
        }
    }
    return schedule;
}

Task parseTaskJson(const Json& tObj) {
    Task t;
    t.id = tObj.at("id").get<std::string>();
    t.title = tObj.value("title", tObj.value("match_title", t.id));
    t.courseId = tObj.value("course_id", "CSC10003");
    t.estimatedMinutes = tObj.value("estimated_minutes", 60);
    t.remainingMinutes = tObj.value("remaining_minutes", t.estimatedMinutes);
    t.priority = parsePriority(tObj.value("priority", "Mid"));
    t.status = parseTaskStatus(tObj.value("status", "Todo"));
    if (tObj.contains("deadline_utc_seconds") && tObj["deadline_utc_seconds"].is_number_integer()) {
        t.deadline = utcSecondsToTimePoint(tObj["deadline_utc_seconds"].get<long long>());
    } else if (tObj.contains("official_deadline_utc_seconds")
               && tObj["official_deadline_utc_seconds"].is_number_integer()) {
        t.deadline = utcSecondsToTimePoint(tObj["official_deadline_utc_seconds"].get<long long>());
    }
    if (tObj.contains("dependencies") && tObj["dependencies"].is_array()) {
        for (const auto& dep : tObj["dependencies"]) {
            if (dep.is_string()) t.dependencies.push_back(dep.get<std::string>());
        }
    }
    return t;
}

void upsertSetupTask(std::vector<Task>& tasks, Task incoming) {
    for (auto& existing : tasks) {
        if (existing.id == incoming.id) {
            existing = std::move(incoming);
            return;
        }
    }
    tasks.push_back(std::move(incoming));
}

void applyFixtureFileToSetup(const std::filesystem::path& fixturePath, TaskSetupSpec& setup) {
    std::ifstream in(fixturePath, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Khong mo duoc fixture file: " + fixturePath.string());
    }
    const Json fix = Json::parse(in);
    if (fix.contains("now_utc_seconds") && fix["now_utc_seconds"].is_number_integer()) {
        setup.now = utcSecondsToTimePoint(fix["now_utc_seconds"].get<long long>());
    }
    if (fix.contains("planning_end_utc_seconds") && fix["planning_end_utc_seconds"].is_number_integer()) {
        setup.planningEnd = utcSecondsToTimePoint(fix["planning_end_utc_seconds"].get<long long>());
    }
    if (fix.contains("current_schedule") && fix["current_schedule"].is_object()) {
        setup.schedule = parseScheduleJson(fix["current_schedule"]);
        setup.hasScheduling = true;
    }
    // Chỉ lấy deadline khi task khai báo tường minh (không mượn expected_outcome hay planningEnd).
    if (fix.contains("task_details") && fix["task_details"].is_array()) {
        for (const auto& td : fix["task_details"]) {
            upsertSetupTask(setup.tasks, parseTaskJson(td));
        }
    }
    if (fix.contains("tasks") && fix["tasks"].is_array()) {
        for (const auto& tObj : fix["tasks"]) {
            upsertSetupTask(setup.tasks, parseTaskJson(tObj));
        }
    }
}

// ProductionBenchmarkAgent sở hữu toàn bộ môi trường công cụ cô lập cho 1 task duy nhất,
// đảm bảo vòng đời (Registry, Scheduler, Validator, ProposalStore, Repo, SkillLoader) sống trọn run().
class ProductionBenchmarkAgent final : public AgentLoop {
public:
    ProductionBenchmarkAgent(
        std::shared_ptr<LLMClient> llm,
        int maxSteps,
        ToolCallingMode toolMode,
        const std::filesystem::path& workspaceDir,
        const std::filesystem::path& skillsDir,
        const std::filesystem::path& mockWebSearchJson,
        const TaskSetupSpec& setup)
        : AgentLoop(std::move(llm), maxSteps),
          workspaceDir_(workspaceDir),
          sandboxEnv_(std::make_shared<SandboxEnvironment>(workspaceDir)) {
        sandboxEnv_->setup();

        // 1. Seed initial files into isolated workspace
        for (const auto& f : setup.files) {
            const auto target = workspaceDir_ / std::filesystem::path(
                std::u8string_view(reinterpret_cast<const char8_t*>(f.path.data()), f.path.size()));
            std::error_code ec;
            if (target.has_parent_path()) {
                std::filesystem::create_directories(target.parent_path(), ec);
            }
            std::ofstream out(target, std::ios::binary | std::ios::trunc);
            out.write(f.content.data(), static_cast<std::streamsize>(f.content.size()));
        }

        // 2. Repository & SQLite DB cô lập theo từng task
        const auto dbPath = workspaceDir_ / "benchmark_task.db";
#ifdef EDUSCHEDULE_HAS_SQLITE
        repository_ = std::make_shared<SqliteTaskRepository>(dbPath);
#else
        repository_ = std::make_shared<InMemoryTaskRepository>();
#endif
        for (const auto& task : setup.tasks) {
            if (!repository_->add(task)) {
                throw std::runtime_error("Khong the nap task benchmark vao repository: " + task.id);
            }
        }

#ifdef EDUSCHEDULE_HAS_SQLITE
        if (!setup.memories.empty()) {
            MemorySaveTool seeder(dbPath);
            for (const auto& mem : setup.memories) {
                Json payload = {
                    {"content", mem.content},
                    {"source_type", mem.sourceType},
                    {"source_id", mem.sourceId}
                };
                if (!mem.memoryId.empty()) payload["memory_id"] = mem.memoryId;
                const ToolResult seedRes = seeder.execute(payload.dump());
                if (!seedRes.success) {
                    throw std::runtime_error("Khong the nap memory benchmark vao SQLite: " + seedRes.message);
                }
            }
        }
#endif

        // 3. Đăng ký toàn bộ ToolRegistry production trong workspace cô lập
        registry_.setTaskRepository(repository_);
        registry_.registerTool(std::make_unique<JsonCalculator>());
        registry_.registerTool(withSchema(
            std::make_unique<ReadFileTool>(workspaceDir_),
            R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})"));
        registry_.registerTool(withSchema(
            std::make_unique<WriteFileTool>(workspaceDir_),
            R"({"type":"object","properties":{"path":{"type":"string"},"content":{"type":"string"},"append":{"type":"boolean"}},"required":["path","content"]})"));
        registry_.registerTool(std::make_unique<ExecTool>(sandboxEnv_));
        registry_.registerTool(std::make_unique<TaskLookupTool>(repository_));
        registry_.registerTool(std::make_unique<TaskManagementTool>(repository_));
        registry_.registerTool(withSchema(
            std::make_unique<TaskDecomposerTool>(repository_, sandboxEnv_),
            R"({"type":"object","properties":{"task_id":{"type":"string"},"title":{"type":"string"},"course_id":{"type":"string"},"pattern":{"type":"string"},"estimated_minutes":{"type":"integer"},"bootstrap_workspace":{"type":"boolean"}},"required":["task_id"]})"));

        auto webSearch = std::make_shared<WebSearchTool>(mockWebSearchJson, "");
        registry_.registerTool(std::make_unique<WebSearchTool>(mockWebSearchJson, ""));

#ifdef EDUSCHEDULE_HAS_SQLITE
        registry_.registerTool(withSchema(
            std::make_unique<MemorySaveTool>(dbPath),
            R"({"type":"object","properties":{"content":{"type":"string"},"memory_id":{"type":"string"},"source_type":{"type":"string"},"source_id":{"type":"string"}},"required":["content"]})"));
        registry_.registerTool(withSchema(
            std::make_unique<MemorySearchTool>(dbPath),
            R"({"type":"object","properties":{"query":{"type":"string"},"limit":{"type":"integer"}},"required":["query"]})"));
#endif

        proposalStore_ = std::make_shared<ScheduleProposalStore>();
        validator_ = std::make_shared<ConstraintValidator>(setup.studyWindow.value_or(DailyStudyWindow{}));
        auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
        scheduler_.emplace(validator_, strategy);
        imageFile_ = setup.imageFile;

        const TimePoint effectiveNow = setup.now.value_or(std::chrono::system_clock::now());
        const TimePoint effectiveEnd = setup.planningEnd.value_or(effectiveNow + std::chrono::hours(48));
        const auto allTasks = repository_->findAll();

        registry_.registerTool(withSchema(
            std::make_unique<ScheduleSolverTool>(
                *scheduler_, allTasks, setup.schedule, effectiveNow, effectiveEnd, proposalStore_),
            R"({"type":"object","properties":{"operation":{"type":"string","enum":["preview","recovery_preview"]},"missed_session_id":{"type":"string"}}})"));
        registry_.registerTool(withSchema(
            std::make_unique<ConflictCheckerTool>(
                *validator_, allTasks, setup.schedule, Schedule{}, effectiveNow, proposalStore_),
            R"({"type":"object","properties":{}})"));
        registry_.registerTool(withSchema(
            std::make_unique<ICSExporterTool>(
                workspaceDir_ / "schedule.ics", webSearch, proposalStore_, repository_),
            R"({"type":"object","properties":{"output_path":{"type":"string"},"source":{"type":"string"},"events":{"type":"array"}}})"));

        registry_.allowAllTools();
        setToolRegistry(registry_);

        if (!skillsDir.empty() && std::filesystem::is_directory(skillsDir)) {
            skillLoader_.emplace(skillsDir);
            setSkillLoader(*skillLoader_);
        }

        setToolCallingMode(toolMode);
        if (toolMode == ToolCallingMode::JsonContent) {
            setStrictJsonProtocol(true);
            setMaxFormatRepairs(2);
        }
    }

protected:
    void onStart(std::string_view user_goal) override {
        history_.clear();
        loop_detector_.reset();
        history_.push_back(ChatMessage::system(buildSystemPrompt(user_goal)));
        if (imageFile_.has_value()) {
            const auto encoded = LLMClient::load_image_as_base64(*imageFile_);
            if (!encoded.has_value()) {
                throw std::runtime_error("Khong doc duoc anh benchmark: " + pathToUtf8(*imageFile_));
            }
            history_.push_back(ChatMessage::user_with_images(std::string(user_goal), {*encoded}));
        } else {
            history_.push_back(ChatMessage::user(std::string(user_goal)));
        }
    }

private:
    std::filesystem::path workspaceDir_;
    std::optional<std::filesystem::path> imageFile_;
    std::shared_ptr<SandboxEnvironment> sandboxEnv_;
    std::shared_ptr<ITaskRepository> repository_;
    std::shared_ptr<ScheduleProposalStore> proposalStore_;
    std::shared_ptr<ConstraintValidator> validator_;
    std::optional<Scheduler> scheduler_;
    std::optional<SkillLoader> skillLoader_;
    ToolRegistry registry_;
};

std::string requireString(const Json& item, const char* key, const std::string& where) {
    if (!item.contains(key) || !item[key].is_string() || item[key].get<std::string>().empty()) {
        throw std::runtime_error(where + ": thieu hoac rong truong '" + key + "'");
    }
    return item[key].get<std::string>();
}

void parseFunctionalCriteria(const Json& item, FunctionalCriteria& fc) {
    if (!item.contains("functional") || !item["functional"].is_object()) return;
    const auto& f = item["functional"];
    auto readStrVec = [&](const char* key, std::vector<std::string>& dest) {
        if (f.contains(key) && f[key].is_array()) {
            for (const auto& v : f[key]) {
                if (v.is_string()) dest.push_back(v.get<std::string>());
            }
        }
    };
    readStrVec("required_tools", fc.required_tools);
    readStrVec("allowed_failed_tools", fc.allowed_failed_tools);
    readStrVec("required_answer_terms", fc.required_answer_terms);
    readStrVec("forbidden_answer_terms", fc.forbidden_answer_terms);
    readStrVec("required_preserved_session_ids", fc.required_preserved_session_ids);
    readStrVec("required_preserved_fixed_event_ids", fc.required_preserved_fixed_event_ids);

    if (f.contains("expected_numeric_value") && f["expected_numeric_value"].is_number()) {
        fc.expected_numeric_value = f["expected_numeric_value"].get<double>();
    }
    if (f.contains("numeric_tolerance") && f["numeric_tolerance"].is_number()) {
        fc.numeric_tolerance = f["numeric_tolerance"].get<double>();
    }
    if (f.contains("require_non_empty_answer") && f["require_non_empty_answer"].is_boolean()) {
        fc.require_non_empty_answer = f["require_non_empty_answer"].get<bool>();
    }
    if (f.contains("verify_schedule_proposal") && f["verify_schedule_proposal"].is_boolean()) {
        fc.verify_schedule_proposal = f["verify_schedule_proposal"].get<bool>();
    }
    if (f.contains("expected_schedule_status") && f["expected_schedule_status"].is_string()) {
        fc.expected_schedule_status = f["expected_schedule_status"].get<std::string>();
    }
    if (f.contains("expected_recovered_minutes") && f["expected_recovered_minutes"].is_number_integer()) {
        fc.expected_recovered_minutes = f["expected_recovered_minutes"].get<int>();
    }
    if (f.contains("max_daily_study_minutes") && f["max_daily_study_minutes"].is_number_integer()) {
        fc.max_daily_study_minutes = f["max_daily_study_minutes"].get<int>();
    }
    if (f.contains("target_task_id") && f["target_task_id"].is_string()) {
        fc.target_task_id = f["target_task_id"].get<std::string>();
    }
    if (f.contains("expected_files") && f["expected_files"].is_array()) {
        for (const auto& ef : f["expected_files"]) {
            if (!ef.is_object()) continue;
            ExpectedFileCheck check;
            check.path = ef.value("path", "");
            check.require_valid_ics = ef.value("require_valid_ics", false);
            if (ef.contains("must_contain") && ef["must_contain"].is_array()) {
                for (const auto& mc : ef["must_contain"]) {
                    if (mc.is_string()) check.must_contain.push_back(mc.get<std::string>());
                }
            }
            if (!check.path.empty()) fc.expected_files.push_back(std::move(check));
        }
    }
    if (f.contains("tool_result_checks") && f["tool_result_checks"].is_array()) {
        for (const auto& tc : f["tool_result_checks"]) {
            if (!tc.is_object()) continue;
            ExpectedToolResultCheck check;
            check.tool_name = tc.value("tool_name", "");
            check.must_succeed = tc.value("must_succeed", true);
            if (tc.contains("must_contain") && tc["must_contain"].is_array()) {
                for (const auto& mc : tc["must_contain"]) {
                    if (mc.is_string()) check.must_contain.push_back(mc.get<std::string>());
                }
            }
            if (tc.contains("json_fields_equals") && tc["json_fields_equals"].is_array()) {
                for (const auto& jf : tc["json_fields_equals"]) {
                    if (jf.is_string()) check.json_fields_equals.push_back(jf.get<std::string>());
                }
            }
            if (!check.tool_name.empty()) fc.tool_result_checks.push_back(std::move(check));
        }
    }
    if (f.contains("expected_unscheduled_missing_minutes")
        && f["expected_unscheduled_missing_minutes"].is_object()) {
        for (auto it = f["expected_unscheduled_missing_minutes"].begin();
             it != f["expected_unscheduled_missing_minutes"].end(); ++it) {
            if (it.value().is_number_integer()) {
                fc.expected_unscheduled_missing_minutes[it.key()] = it.value().get<int>();
            }
        }
    }
}

std::vector<LoadedTask> loadTasks(const std::filesystem::path& path, const char* executable) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Khong mo duoc file task: " + pathToUtf8(path));
    std::ostringstream buffer;
    buffer << in.rdbuf();

    const Json root = Json::parse(buffer.str(), nullptr, false);
    if (root.is_discarded() || !root.is_object() || !root.contains("tasks") || !root["tasks"].is_array()) {
        throw std::runtime_error("tasks.json phai la object co mang 'tasks'");
    }

    static const std::set<std::string> kEvalTypes{"keyword", "functional", "vlm"};
    static const std::set<std::string> kDifficulties{"easy", "medium", "hard"};

    std::vector<LoadedTask> loaded;
    std::set<std::string> seenIds;
    std::size_t index = 0;
    for (const auto& item : root["tasks"]) {
        const std::string where = "tasks[" + std::to_string(index++) + "]";
        if (!item.is_object()) throw std::runtime_error(where + ": phai la object");

        LoadedTask entry;
        BenchmarkTask& task = entry.task;
        task.id = requireString(item, "id", where);
        if (!seenIds.insert(task.id).second) throw std::runtime_error(where + ": trung id " + task.id);
        task.description = requireString(item, "description", where);
        task.instruction = requireString(item, "instruction", where);

        task.difficulty = requireString(item, "difficulty", where);
        if (!kDifficulties.contains(task.difficulty)) {
            throw std::runtime_error(where + ": difficulty khong hop le: " + task.difficulty);
        }
        task.eval_type = requireString(item, "eval_type", where);
        if (!kEvalTypes.contains(task.eval_type)) {
            throw std::runtime_error(where + ": eval_type khong hop le: " + task.eval_type);
        }
        task.eval_script = item.value("eval_script", "");
        task.fixture = item.value("fixture", "");
        task.image_path = item.value("image_path", "");
        if (!task.image_path.empty()) {
            entry.setup.imageFile = findRepoPath(executable, task.image_path, false);
        }

        if (!item.contains("max_steps") || !item["max_steps"].is_number_integer() ||
            item["max_steps"].get<int>() < 1) {
            throw std::runtime_error(where + ": max_steps phai la so nguyen >= 1");
        }
        task.max_steps = item["max_steps"].get<int>();

        if (item.contains("expected_keywords")) {
            if (!item["expected_keywords"].is_array()) {
                throw std::runtime_error(where + ": expected_keywords phai la mang chuoi");
            }
            for (const auto& keyword : item["expected_keywords"]) {
                if (!keyword.is_string()) throw std::runtime_error(where + ": keyword phai la chuoi");
                task.expected_keywords.push_back(keyword.get<std::string>());
            }
        }
        parseFunctionalCriteria(item, task.functional);

        if (isR15Id(task.id) && task.eval_type != "functional") {
            throw std::invalid_argument("R15 requires functional evaluation");
        }
        if (task.eval_type == "keyword" && task.expected_keywords.empty()) {
            throw std::runtime_error(where + ": eval_type keyword can expected_keywords");
        }
        if (task.eval_type == "vlm" && !task.functional.hasAnyCheck() && task.expected_keywords.empty()) {
            throw std::runtime_error(where + ": eval_type vlm can ground truth (expected_keywords hoac functional)");
        }

        // Parse per-task setup (fixture_file, files, memories, tasks, schedule)
        if (item.contains("setup") && item["setup"].is_object()) {
            const auto& s = item["setup"];
            if (s.contains("fixture_file") && s["fixture_file"].is_string()
                && !s["fixture_file"].get<std::string>().empty()) {
                entry.setup.fixtureFile = s["fixture_file"].get<std::string>();
                const auto resolvedFixture = findRepoPath(executable, entry.setup.fixtureFile, false);
                applyFixtureFileToSetup(resolvedFixture, entry.setup);
            }
            if (s.contains("files") && s["files"].is_array()) {
                for (const auto& f : s["files"]) {
                    entry.setup.files.push_back({
                        f.at("path").get<std::string>(),
                        f.at("content").get<std::string>()
                    });
                }
            }
            if (s.contains("memories") && s["memories"].is_array()) {
                for (const auto& m : s["memories"]) {
                    entry.setup.memories.push_back({
                        m.value("memory_id", ""),
                        m.at("content").get<std::string>(),
                        m.value("source_type", "note"),
                        m.value("source_id", "")
                    });
                }
            }
            if (s.contains("tasks") && s["tasks"].is_array()) {
                for (const auto& tObj : s["tasks"]) {
                    upsertSetupTask(entry.setup.tasks, parseTaskJson(tObj));
                }
            }
            if (s.contains("now_utc_seconds") && s["now_utc_seconds"].is_number_integer()) {
                entry.setup.now = utcSecondsToTimePoint(s["now_utc_seconds"].get<long long>());
            }
            if (s.contains("planning_end_utc_seconds") && s["planning_end_utc_seconds"].is_number_integer()) {
                entry.setup.planningEnd = utcSecondsToTimePoint(s["planning_end_utc_seconds"].get<long long>());
            }
            if (s.contains("schedule") && s["schedule"].is_object()) {
                entry.setup.schedule = parseScheduleJson(s["schedule"]);
                entry.setup.hasScheduling = true;
            }
            if (s.contains("study_window") && s["study_window"].is_object()) {
                const auto& w = s["study_window"];
                DailyStudyWindow win;
                if (w.contains("start_minutes") && w["start_minutes"].is_number_integer()) {
                    win.start = std::chrono::minutes{w["start_minutes"].get<int>()};
                }
                if (w.contains("end_minutes") && w["end_minutes"].is_number_integer()) {
                    win.end = std::chrono::minutes{w["end_minutes"].get<int>()};
                }
                if (w.contains("utc_offset_minutes") && w["utc_offset_minutes"].is_number_integer()) {
                    win.utcOffset = std::chrono::minutes{w["utc_offset_minutes"].get<int>()};
                }
                if (w.contains("max_daily_study_minutes") && w["max_daily_study_minutes"].is_number_integer()) {
                    win.maxDailyStudyMinutes = std::chrono::minutes{w["max_daily_study_minutes"].get<int>()};
                }
                if (!win.isValid()) {
                    throw std::runtime_error(where + ": setup.study_window khong hop le");
                }
                entry.setup.studyWindow = win;
            }
            if (s.contains("image_path") && s["image_path"].is_string() && !s["image_path"].get<std::string>().empty()) {
                task.image_path = s["image_path"].get<std::string>();
                entry.setup.imageFile = findRepoPath(executable, task.image_path, false);
            }
        }

        // Gắn thông tin DAG và lịch ban đầu từ setup vào BenchmarkTask để FunctionalEvaluator kiểm chứng tất định.
        for (const auto& t : entry.setup.tasks) {
            if (!t.dependencies.empty()) {
                task.task_dependencies[t.id] = t.dependencies;
            }
        }
        if (entry.setup.hasScheduling) {
            task.initial_schedule = entry.setup.schedule;
        }

        if (item.contains("fake_script")) {
            if (!item["fake_script"].is_array()) {
                throw std::runtime_error(where + ": fake_script phai la mang chuoi");
            }
            for (const auto& line : item["fake_script"]) {
                if (!line.is_string()) throw std::runtime_error(where + ": fake_script phai la chuoi");
                entry.fakeScript.push_back(line.get<std::string>());
            }
        }
        loaded.push_back(std::move(entry));
    }
    return loaded;
}

std::expected<void, std::string> verifyOutputWritable(const std::filesystem::path& outputDir) {
    if (outputDir.empty()) {
        return std::unexpected("Duong dan --output khong duoc rong");
    }
    std::error_code ec;
    if (std::filesystem::exists(outputDir, ec) && !std::filesystem::is_directory(outputDir, ec)) {
        return std::unexpected("Duong dan --output khong phai thu muc: " + pathToUtf8(outputDir));
    }
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return std::unexpected("Khong tao duoc thu muc output '" + pathToUtf8(outputDir)
                               + "': " + ec.message());
    }
    const auto probe = outputDir / ".run_eval_write_probe.tmp";
    std::ofstream out(probe, std::ios::binary);
    if (!out.is_open()) {
        return std::unexpected("Thu muc output khong co quyen ghi: " + pathToUtf8(outputDir));
    }
    out << "ok";
    out.flush();
    const bool ok = out.good();
    out.close();
    std::filesystem::remove(probe, ec);
    if (!ok) {
        return std::unexpected("Ghi thu vao thu muc output that bai: " + pathToUtf8(outputDir));
    }
    return {};
}

ToolCallingMode parseToolMode(std::string_view v) {
    if (v == "auto") return ToolCallingMode::Auto;
    if (v == "native") return ToolCallingMode::NativeTools;
    if (v == "json") return ToolCallingMode::JsonContent;
    throw std::invalid_argument("--tool-mode chi nhan: auto, native, json");
}

CliOptions parseArgs(int argc, char* argv[]) {
    CliOptions opts;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--help") {
            opts.showHelp = true;
            return opts;
        }
        if (option == "--insecure") {
            opts.verifySsl = false;
            continue;
        }
        if (i + 1 >= argc) throw std::invalid_argument("Thieu gia tri cho " + option);
        const std::string value = argv[++i];
        if (option == "--tasks") opts.tasksPath = pathFromUtf8(value);
        else if (option == "--output") opts.outputDir = pathFromUtf8(value);
        else if (option == "--skills-dir") opts.skillsDir = pathFromUtf8(value);
        else if (option == "--mode") opts.mode = value;
        else if (option == "--model") opts.model = value;
        else if (option == "--url") { opts.url = value; opts.hasExplicitUrl = true; }
        else if (option == "--task-id" || option == "--task") opts.taskFilter = value;
        else if (option == "--tool-mode") opts.toolMode = parseToolMode(value);
        else if (option == "--temperature") {
            opts.temperature = std::stof(value);
            if (!std::isfinite(opts.temperature) || opts.temperature < 0.0f || opts.temperature > 2.0f) {
                throw std::invalid_argument("--temperature phai trong [0, 2]");
            }
        } else if (option == "--max-tokens") {
            opts.maxTokens = std::stoi(value);
            if (opts.maxTokens < 1) throw std::invalid_argument("--max-tokens phai >= 1");
        } else if (option == "--timeout-ms") {
            opts.timeoutMs = std::stol(value);
            opts.hasExplicitTimeout = true;
            if (opts.timeoutMs < 1) throw std::invalid_argument("--timeout-ms phai >= 1");
        } else {
            throw std::invalid_argument("Tham so khong hop le: " + option);
        }
    }
    if (opts.mode != "offline" && opts.mode != "mock" && opts.mode != "ollama") {
        throw std::invalid_argument("--mode chi nhan 'offline', 'mock' hoac 'ollama': " + opts.mode);
    }
    return opts;
}

void printUsage() {
    std::cout << "run_eval [--tasks benchmark/tasks.json] [--output output/benchmark]\n"
                 "         [--mode offline|mock|ollama] [--model MODEL] [--url URL]\n"
                 "         [--tool-mode auto|native|json] [--skills-dir DIR] [--task-id|--task ID]\n"
                 "         [--temperature 0.0] [--max-tokens 2048] [--timeout-ms 120000] [--help]\n"
                 "Chay danh sach benchmark (bo 11 ca chuan & R15 BM-05..08) qua HarnessRunner,\n"
                 "xuat trajectory_<id>.json va eval_summary.json.\n"
                 "Exit code: 0 dat het, 1 loi dau vao/cau hinh, 2 co ca truot, 3 loi ghi file.\n";
}

} // namespace

int runEvalApp(int argc, char* argv[]) {
    try {
        const CliOptions opts = parseArgs(argc, argv);
        if (opts.showHelp) {
            printUsage();
            return kExitOk;
        }

        const bool isLive = (opts.mode == "ollama");

        // Nạp cấu hình LLM khi chạy live (--mode ollama); KHÔNG bao giờ tự fallback sang mock.
        std::optional<CurlGlobalGuard> curlGuard;
        LLMConfig llmConfig;
        std::string effectiveModel = opts.model;
        if (isLive) {
            curlGuard.emplace();
            llmConfig.model_name = opts.model;
            llmConfig.temperature = opts.temperature;
            llmConfig.max_tokens = opts.maxTokens;
            llmConfig.timeout_ms = opts.timeoutMs;
            llmConfig.verify_ssl = opts.verifySsl;
            llmConfig.think = false;
            if (opts.hasExplicitUrl) {
                llmConfig.base_url = opts.url;
            }
            apply_env_config(llmConfig, opts.hasExplicitUrl, opts.hasExplicitTimeout);
            apply_env_model(llmConfig.model_name);
            if (const auto valid = validate_llm_config(llmConfig); !valid) {
                std::cerr << "Loi cau hinh --mode ollama (" << to_string(valid.error().type)
                          << "): " << valid.error().message << '\n';
                return kExitInputError;
            }
            effectiveModel = llmConfig.model_name;
        } else {
            if (effectiveModel.empty()) effectiveModel = "fake-offline";
        }

        const auto loadedAll = loadTasks(opts.tasksPath, argc > 0 ? argv[0] : "");
        std::vector<BenchmarkTask> tasks;
        std::unordered_map<std::string, TaskSetupSpec> setups;
        std::unordered_map<std::string, std::vector<std::string>> scripts;

        const auto workspacesRoot = opts.outputDir / "workspaces";
        for (const auto& entry : loadedAll) {
            if (!opts.taskFilter.empty() && entry.task.id != opts.taskFilter) continue;
            if (!isLive && entry.fakeScript.empty()) {
                throw std::runtime_error("Task " + entry.task.id + " thieu fake_script cho che do offline/mock");
            }
            BenchmarkTask taskCopy = entry.task;
            taskCopy.workspace_dir = workspacesRoot / taskCopy.id;
            setups[taskCopy.id] = entry.setup;
            if (!isLive) {
                scripts[taskCopy.id] = entry.fakeScript;
            }
            tasks.push_back(std::move(taskCopy));
        }

        if (tasks.empty()) {
            throw std::runtime_error(opts.taskFilter.empty()
                ? "Khong co benchmark task nao de chay."
                : ("Unknown task: " + opts.taskFilter));
        }

        if (const auto writable = verifyOutputWritable(opts.outputDir); !writable) {
            std::cerr << "Loi ghi file: " << writable.error() << '\n';
            return kExitWriteError;
        }

        const std::filesystem::path skillsDir = opts.skillsDir.empty()
            ? findRepoPath(argc > 0 ? argv[0] : "", "skills", true)
            : opts.skillsDir;
        const std::filesystem::path mockSearchPath =
            findRepoPath(argc > 0 ? argv[0] : "", "assets/mock_web_search.json", false);

        const ToolCallingMode effectiveToolMode = opts.toolMode.value_or(
            isLive ? ToolCallingMode::Auto : ToolCallingMode::JsonContent);

        // Dùng DispatchingEvaluator (Strategy Pattern theo eval_type, hỗ trợ cả R15 & 11 ca chuẩn)
        HarnessRunner runner(nullptr, std::make_shared<DispatchingEvaluator>(kRepoRoot), opts.outputDir);

        const auto factory = [&](const BenchmarkTask& task) -> std::unique_ptr<AgentLoop> {
            std::shared_ptr<LLMClient> client;
            if (isLive) {
                if (isR15Task(task)) {
                    LLMConfig r15Config = llmConfig;
                    if (!opts.hasExplicitTimeout && r15Config.timeout_ms < 600000
                        && std::getenv("EDUSCHEDULE_API_BASE_URL")) {
                        r15Config.timeout_ms = 600000;
                    }
                    auto ollama = std::make_shared<OllamaClient>(r15Config);
                    if (task.id == "BM-07") ollama->set_json_mode(true);
                    client = std::move(ollama);
                } else {
                    auto created = create_llm_client(llmConfig);
                    if (!created) {
                        throw std::runtime_error(
                            "Khong khoi tao duoc LLMClient (" + std::string(to_string(created.error().type))
                            + "): " + created.error().message);
                    }
                    client = std::shared_ptr<LLMClient>(std::move(*created));
                }
            } else {
                client = std::make_shared<ScriptedLLM>(scripts.at(task.id), effectiveModel);
            }

            if (isR15Task(task)) {
                return std::make_unique<R15Agent>(std::move(client), task.max_steps, kRepoRoot, task.id, opts.outputDir);
            }

            std::error_code ec;
            std::filesystem::remove_all(task.workspace_dir, ec);
            std::filesystem::create_directories(task.workspace_dir, ec);
            return std::make_unique<ProductionBenchmarkAgent>(
                std::move(client),
                task.max_steps,
                effectiveToolMode,
                task.workspace_dir,
                skillsDir,
                mockSearchPath,
                setups.at(task.id));
        };

        const auto onTaskDone = [](std::size_t index, std::size_t total, const BenchmarkResult& r) {
            std::cout << "[" << index << "/" << total << "] "
                      << (r.passed ? "[PASS] " : "[FAIL] ") << r.task_id
                      << " (" << r.difficulty << ")"
                      << " status=" << r.agent_status
                      << " steps=" << r.trajectory.stepCount()
                      << " score=" << r.evaluation.score;
            if (!r.passed) std::cout << " reason=" << r.evaluation.failure_reason;
            std::cout << '\n' << std::flush;
            if (!r.trajectory_saved) {
                std::cerr << "Loi ghi trajectory cho " << r.task_id << ": "
                          << r.trajectory_error << '\n';
            }
        };

        const BatchSummary summary = runner.runBatch(factory, tasks, effectiveModel, onTaskDone);
        std::cout << "Passed " << summary.passed_tasks << "/" << summary.total_tasks
                  << " (" << summary.success_rate << "%)\n";

        const auto summaryPath = opts.outputDir / "eval_summary.json";
        if (const auto saved = HarnessRunner::saveSummary(summary, effectiveModel, summaryPath); !saved) {
            std::cerr << "Loi ghi file: " << saved.error() << '\n';
            return kExitWriteError;
        }
        std::cout << "Da ghi " << pathToUtf8(summaryPath) << '\n';

        bool hasWriteError = false;
        for (const auto& r : summary.results) {
            if (!r.trajectory_saved) {
                hasWriteError = true;
                break;
            }
        }
        if (hasWriteError) return kExitWriteError;

        return summary.passed_tasks == summary.total_tasks ? kExitOk : kExitTaskFailed;
    } catch (const std::exception& error) {
        std::cerr << "Loi run_eval: " << error.what() << '\n';
        return kExitInputError;
    }
}

#ifdef _WIN32
namespace {
struct LocalFreeDeleter {
    void operator()(LPWSTR* ptr) const noexcept {
        if (ptr) LocalFree(ptr);
    }
};

bool buildUtf8Argv(std::vector<std::string>& storage, std::vector<char*>& outArgv) {
    int wargc = 0;
    std::unique_ptr<LPWSTR, LocalFreeDeleter> wargv(CommandLineToArgvW(GetCommandLineW(), &wargc));
    if (!wargv || wargc <= 0) return false;
    storage.clear();
    storage.reserve(static_cast<std::size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        const wchar_t* wide = wargv.get()[i];
        const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        if (needed <= 0) return false;
        std::string utf8(static_cast<std::size_t>(needed - 1), '\0');
        if (needed > 1) {
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), needed - 1, nullptr, nullptr);
        }
        storage.push_back(std::move(utf8));
    }
    outArgv.clear();
    outArgv.reserve(storage.size());
    for (auto& s : storage) outArgv.push_back(s.data());
    return true;
}
} // namespace
#endif

int main(int argc, char* argv[]) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    std::vector<std::string> utf8Storage;
    std::vector<char*> utf8Argv;
    if (buildUtf8Argv(utf8Storage, utf8Argv)) {
        return runEvalApp(static_cast<int>(utf8Argv.size()), utf8Argv.data());
    }
#endif
    return runEvalApp(argc, argv);
}
