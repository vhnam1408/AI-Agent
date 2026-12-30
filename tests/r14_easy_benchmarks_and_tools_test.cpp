#include "agent/Tool.h"
#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "client/llm_client.h"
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
#include "tools/memory_tool.h"
#include "tools/task_decomposer.h"
#include "tools/task_management_tool.h"

#if __has_include(<curl/curl.h>)
#include "tools/web_search_tool.h"
#define EDU_HAS_CURL 1
#else
#define EDU_HAS_CURL 0
#endif

#include <nlohmann/json.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <queue>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace edu_schedule;
using json = nlohmann::json;

namespace {

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error("Assertion failed: " + message);
    }
}

std::string readTextFile(const std::filesystem::path& path) {
    std::ifstream in(path);
    check(in.is_open(), "Cannot open file: " + path.string());
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

void writeTextFile(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    check(out.is_open(), "Cannot write file: " + path.string());
    out << content;
}

std::set<std::string> listSandboxEntries(const std::filesystem::path& dir) {
    std::set<std::string> entries;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
        entries.insert(std::filesystem::relative(entry.path(), dir).generic_string());
    }
    return entries;
}

#if !EDU_HAS_CURL
// Fallback khi biên dịch đơn lẻ trên máy không cài libcurl; bản CMake đầy đủ dùng WebSearchTool thật.
class OfflineWebSearchStub final : public ITool {
public:
    explicit OfflineWebSearchStub(std::filesystem::path mockJsonPath)
        : mockJsonPath_(std::move(mockJsonPath)) {}

    [[nodiscard]] std::string_view name() const noexcept override { return "web_search"; }
    [[nodiscard]] std::string_view description() const noexcept override {
        return "Offline fallback stub for web_search when libcurl is unavailable.";
    }
    [[nodiscard]] ToolResult execute(std::string_view input) override {
        if (input.empty()) {
            return {false, "Empty web_search query"};
        }
        if (!std::filesystem::exists(mockJsonPath_)) {
            return {false, "Mock search file not found"};
        }
        return {true, readTextFile(mockJsonPath_)};
    }

private:
    std::filesystem::path mockJsonPath_;
};
#endif

// Mock LLM phát ra chuỗi quyết định tuần tự để AgentLoop gọi ToolRegistry thật.
class ScriptedLLMClient final : public LLMClient {
public:
    void setScript(std::vector<std::string> responses) {
        while (!responses_.empty()) responses_.pop();
        for (auto& r : responses) responses_.push(std::move(r));
    }

    LLMResult chat(const std::vector<ChatMessage>&) override {
        if (responses_.empty()) {
            return make_error(LLMErrorType::InvalidRequest, "ScriptedLLMClient ran out of scripted responses");
        }
        LLMResponse resp;
        resp.content = std::move(responses_.front());
        responses_.pop();
        return resp;
    }

    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    std::queue<std::string> responses_;
    LLMConfig config_;
};

// AgentLoop con đọc quyết định JSON {"tool": "...", "args": "..."} hoặc {"final": "..."}.
class ScriptedAgent final : public AgentLoop {
public:
    using AgentLoop::AgentLoop;

protected:
    AgentDecision parseDecision(const std::string& raw_text) override {
        const auto j = json::parse(raw_text);
        if (j.contains("tool")) {
            std::string args;
            if (j["args"].is_string()) {
                args = j["args"].get<std::string>();
            } else {
                args = j["args"].dump();
            }
            return ToolCallAction{j["tool"].get<std::string>(), args};
        }
        return FinalAnswerAction{j.at("final").get<std::string>()};
    }
};

struct EasyBenchmarkEntry {
    BenchmarkTask task;
    std::vector<std::string> requiredTools;
    std::string expectedFile;
    std::vector<std::string> expectedFileContains;
    std::vector<std::string> expectedAnswerContains;
};

std::vector<EasyBenchmarkEntry> loadEasyBenchmarks(const std::filesystem::path& tasksJsonPath) {
    const auto parsed = json::parse(readTextFile(tasksJsonPath));
    check(parsed.is_array() && parsed.size() >= 4, "benchmark/fixtures/r14.json must contain at least 4 easy tasks");

    std::vector<EasyBenchmarkEntry> entries;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& item = parsed[i];
        EasyBenchmarkEntry entry;
        entry.task.id = item.at("id").get<std::string>();
        entry.task.description = item.at("description").get<std::string>();
        entry.task.instruction = item.at("instruction").get<std::string>();
        entry.task.eval_type = item.at("eval_type").get<std::string>();
        entry.task.eval_script = item.value("eval_script", "");
        entry.task.max_steps = item.value("max_steps", 10);
        if (item.contains("expected_keywords")) {
            entry.task.expected_keywords = item["expected_keywords"].get<std::vector<std::string>>();
        }
        if (item.contains("oracle")) {
            const auto& oracle = item["oracle"];
            if (oracle.contains("required_tools")) {
                entry.requiredTools = oracle["required_tools"].get<std::vector<std::string>>();
            }
            entry.expectedFile = oracle.value("expected_file", "");
            if (oracle.contains("expected_file_contains")) {
                entry.expectedFileContains = oracle["expected_file_contains"].get<std::vector<std::string>>();
            }
            if (oracle.contains("expected_answer_contains")) {
                entry.expectedAnswerContains = oracle["expected_answer_contains"].get<std::vector<std::string>>();
            }
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

// Oracle độc lập kiểm chứng cả trajectory, file thật trên đĩa và đáp án cuối cùng.
bool verifyEasyOracle(const BenchmarkResult& result,
                      const EasyBenchmarkEntry& entry,
                      const std::filesystem::path& workspaceDir) {
    if (!result.passed || !result.trajectory.isSuccess()) {
        return false;
    }

    for (const auto& reqTool : entry.requiredTools) {
        bool usedAndSucceeded = false;
        for (const auto& step : result.trajectory.getSteps()) {
            if (step.action_type == "tool_call" && step.tool_name == reqTool && step.tool_success) {
                usedAndSucceeded = true;
                break;
            }
        }
        if (!usedAndSucceeded) {
            return false;
        }
    }

    const std::string& answer = result.trajectory.getFinalAnswer();
    for (const auto& expectedText : entry.expectedAnswerContains) {
        if (answer.find(expectedText) == std::string::npos) {
            return false;
        }
    }

    if (!entry.expectedFile.empty()) {
        const auto filePath = workspaceDir / entry.expectedFile;
        if (!std::filesystem::exists(filePath)) {
            return false;
        }
        const std::string content = readTextFile(filePath);
        for (const auto& expectedInFile : entry.expectedFileContains) {
            if (content.find(expectedInFile) == std::string::npos) {
                return false;
            }
        }
    }

    return true;
}

void testFourEasyBenchmarksWithOracle(const std::filesystem::path& tempRoot) {
    std::cout << "[Part 1] Running 4 Easy Benchmarks (Compute, Read, Write, Time) + Oracle & Failure Cases...\n";

    const auto tasksPath = std::filesystem::path("benchmark/fixtures/r14.json");
    const auto entries = loadEasyBenchmarks(tasksPath);
    check(entries[0].task.id == "task_001", "Expected task_001");
    check(entries[1].task.id == "task_002", "Expected task_002");
    check(entries[2].task.id == "task_003", "Expected task_003");
    check(entries[3].task.id == "task_004", "Expected task_004");

    const auto sandboxDir = tempRoot / "easy_benchmark_sandbox";
    const auto trajectoryDir = tempRoot / "trajectories";
    std::filesystem::create_directories(sandboxDir);
    std::filesystem::create_directories(trajectoryDir);

    // Seed file cho task_002 (đọc)
    writeTextFile(sandboxDir / "syllabus_oop.txt",
                  "Mon hoc: Lap trinh huong doi tuong\nMa mon: CSC10003\nSo tin chi: 4\n");

    ToolRegistry registry;
    registry.registerTool(std::make_unique<CalculatorTool>());
    registry.registerTool(std::make_unique<ReadFileTool>(sandboxDir));
    registry.registerTool(std::make_unique<WriteFileTool>(sandboxDir));
    registry.allowAllTools();

    auto llm = std::make_shared<ScriptedLLMClient>();
    ScriptedAgent agent(llm, 8);
    agent.setToolRegistry(registry);

    auto env = std::make_shared<SandboxEnvironment>(sandboxDir);
    auto keywordEval = std::make_shared<KeywordEvaluator>();
    auto functionalEval = std::make_shared<FunctionalEvaluator>();

    // 1. task_001 (Tính): calculator("15 * 17") -> write_file("result.txt", "255")
    llm->setScript({
        R"({"tool":"calculator","args":"15 * 17"})",
        R"({"tool":"write_file","args":{"path":"result.txt","content":"255"}})",
        R"({"final":"Ket qua 15 * 17 la 255, da luu vao result.txt"})"
    });
    HarnessRunner runner1(env, functionalEval, trajectoryDir);
    const auto res1 = runner1.runTask(agent, entries[0].task, "mock-r14");
    check(verifyEasyOracle(res1, entries[0], sandboxDir), "task_001 oracle failed");
    std::cout << "  ✓ S01 / task_001 (compute): PASSED + oracle verified (result.txt = 255)\n";

    // 2. task_002 (Đọc): read_file("syllabus_oop.txt")
    llm->setScript({
        R"({"tool":"read_file","args":"syllabus_oop.txt"})",
        R"({"final":"Ma mon hoc la CSC10003, so tin chi la 4."})"
    });
    HarnessRunner runner2(env, keywordEval, trajectoryDir);
    const auto res2 = runner2.runTask(agent, entries[1].task, "mock-r14");
    check(verifyEasyOracle(res2, entries[1], sandboxDir), "task_002 oracle failed");
    std::cout << "  ✓ S02 / task_002 (read): PASSED + oracle verified (CSC10003, 4)\n";

    // 3. task_003 (Ghi): write_file("study_plan.txt", ...)
    llm->setScript({
        R"({"tool":"write_file","args":{"path":"study_plan.txt","content":"Ke hoach on tap mon CSC10003: Hoan thanh lab OOP"}})",
        R"({"final":"Da tao file study_plan.txt cho mon CSC10003."})"
    });
    HarnessRunner runner3(env, functionalEval, trajectoryDir);
    const auto res3 = runner3.runTask(agent, entries[2].task, "mock-r14");
    check(verifyEasyOracle(res3, entries[2], sandboxDir), "task_003 oracle failed");
    std::cout << "  ✓ S03 / task_003 (write): PASSED + oracle verified (study_plan.txt)\n";

    // 4. task_004 (Thời gian): calculator("adjusted_minutes(240, 1.25)")
    llm->setScript({
        R"json({"tool":"calculator","args":"adjusted_minutes(240, 1.25)"})json",
        R"({"final":"Thoi luong hoc hieu chinh can thiet la 300 phut."})"
    });
    HarnessRunner runner4(env, keywordEval, trajectoryDir);
    const auto res4 = runner4.runTask(agent, entries[3].task, "mock-r14");
    check(verifyEasyOracle(res4, entries[3], sandboxDir), "task_004 oracle failed");
    std::cout << "  ✓ S04 / task_004 (time): PASSED + oracle verified (300 minutes)\n";

    // 5. Ca đối chứng lỗi A: Trả lời đúng chữ nhưng không tạo file -> Oracle phải trượt!
    std::filesystem::remove(sandboxDir / "study_plan.txt");
    llm->setScript({
        R"({"final":"Da tao file study_plan.txt cho mon CSC10003."})"
    });
    const auto fakeRes = runner3.runTask(agent, entries[2].task, "mock-r14");
    check(!verifyEasyOracle(fakeRes, entries[2], sandboxDir),
          "Oracle must reject text-only answer when expected file does not exist");
    std::cout << "  ✓ Failure case A: Text-only hallucination rejected by oracle\n";

    // 6. Ca đối chứng lỗi B: Tool bị deny bởi ToolRegistry policy -> không ghi được file -> Oracle trượt!
    registry.denyTool("write_file");
    llm->setScript({
        R"({"tool":"write_file","args":{"path":"study_plan.txt","content":"CSC10003"}})",
        R"({"final":"Khong the ghi file study_plan.txt vi bi chan quyen."})"
    });
    const auto deniedRes = runner3.runTask(agent, entries[2].task, "mock-r14");
    check(!verifyEasyOracle(deniedRes, entries[2], sandboxDir),
          "Oracle must fail when write_file is denied by ToolRegistry");
    registry.allowTool("write_file");
    std::cout << "  ✓ Failure case B: Denied write_file rejected by policy & oracle\n";

    // 7. Ca đối chứng lỗi C: Path traversal bị chặn trong ReadFileTool
    const auto traversalRes = registry.execute("read_file", "../secret.txt");
    check(!traversalRes.success, "read_file must reject path traversal");
    std::cout << "  ✓ Failure case C: Path traversal blocked on real ToolRegistry\n";
}

void testAll5CoreAnd3ExtensionToolsOnRealRegistry(const std::filesystem::path& tempRoot) {
    std::cout << "[Part 2] Testing 5 Core Tool Groups + 3 Extension Categories on Real ToolRegistry...\n";

    const auto sandboxDir = tempRoot / "registry_sandbox";
    std::filesystem::create_directories(sandboxDir);

    const auto dbPath = tempRoot / "r14_memory.db";
    const auto mockSearchPath = tempRoot / "mock_web_search.json";
    writeTextFile(mockSearchPath, R"({
      "Heading": "C++20 std::chrono",
      "AbstractText": "Chrono library documentation",
      "AbstractURL": "https://en.cppreference.com/w/cpp/chrono",
      "RelatedTopics": []
    })");

    auto env = std::make_shared<SandboxEnvironment>(sandboxDir);
    env->setup();

    auto repo = std::make_shared<InMemoryTaskRepository>();
    auto proposalStore = std::make_shared<ScheduleProposalStore>();

    // Chuẩn bị dữ liệu lịch mẫu cho ScheduleSolverTool & ConflictCheckerTool
    const auto baseNow = std::chrono::system_clock::now();
    const auto planningEnd = baseNow + std::chrono::hours(48);

    Task schedTask;
    schedTask.id = "R14_T1";
    schedTask.title = "On tap OOP";
    schedTask.courseId = "CSC10003";
    schedTask.estimatedMinutes = 60;
    schedTask.remainingMinutes = 60;
    schedTask.priority = Priority::High;
    schedTask.deadline = planningEnd;
    repo->add(schedTask);

    Schedule currentSchedule{};

    auto validator = std::make_shared<ConstraintValidator>();
    auto priorityStrategy = std::make_shared<UrgencySlackPriorityStrategy>();
    Scheduler scheduler(validator, priorityStrategy);

    ToolRegistry registry;
    registry.setTaskRepository(repo);
    registry.setAutoSyncResults(true);

    // --- Đăng ký 5 nhóm Core Tools ---
    registry.registerTool(std::make_unique<ExecTool>(env));
    registry.registerTool(std::make_unique<ReadFileTool>(sandboxDir));
    registry.registerTool(std::make_unique<WriteFileTool>(sandboxDir));
#if EDU_HAS_CURL
    registry.registerTool(std::make_unique<WebSearchTool>(mockSearchPath, "http://127.0.0.1:9/unreachable"));
#else
    registry.registerTool(std::make_unique<OfflineWebSearchStub>(mockSearchPath));
#endif
    registry.registerTool(std::make_unique<MemorySaveTool>(dbPath));
    registry.registerTool(std::make_unique<MemorySearchTool>(dbPath));
    registry.registerTool(std::make_unique<CalculatorTool>());

    // --- Đăng ký 3 loại Tool mở rộng ---
    // Loại 1: Domain State & Lookup
    registry.registerTool(std::make_unique<TaskLookupTool>(repo));
    registry.registerTool(std::make_unique<TaskManagementTool>(repo));
    // Loại 2: Domain Planning & Verification
    registry.registerTool(std::make_unique<ScheduleSolverTool>(
        scheduler, std::vector<Task>{schedTask}, currentSchedule, baseNow, planningEnd, proposalStore));
    registry.registerTool(std::make_unique<ConflictCheckerTool>(
        *validator, std::vector<Task>{schedTask}, currentSchedule, currentSchedule, baseNow, proposalStore));
    // Loại 3: Decomposition & Artifact Export
    registry.registerTool(std::make_unique<TaskDecomposerTool>(repo, env));
    registry.registerTool(std::make_unique<ICSExporterTool>(sandboxDir / "r14_out.ics"));

    // Kiểm tra Default-Deny trước khi cấp quyền
    check(!registry.execute("calculator", "2 + 2").success, "Default-deny must block before allowAllTools()");
    registry.allowAllTools();
    check(registry.size() == 13, "Expected 13 registered tools covering 5 core + 3 extension groups");

    // 1. Core 1: exec
    check(registry.execute("exec", R"({"command":"workspace_info"})").success, "exec workspace_info failed");
    const auto execEntriesBefore = listSandboxEntries(sandboxDir);
    const auto rmRes = registry.execute("exec", R"({"command":"rm","args":["-rf","/"]})");
    check(!rmRes.success, "exec must reject non-allowlisted command rm");
    const auto cmdRes = registry.execute("exec", R"({"command":"cmd","args":["/c","echo junk > junk.txt"]})");
    check(!cmdRes.success, "exec must reject non-allowlisted command cmd");
    const auto travExecRes = registry.execute("exec", R"({"command":"list_files","path":"../"})");
    check(!travExecRes.success, "exec must reject path traversal");
    const auto execEntriesAfter = listSandboxEntries(sandboxDir);
    check(execEntriesAfter == execEntriesBefore && !std::filesystem::exists(sandboxDir / "junk.txt"),
          "exec forbidden commands must not create any junk files in sandbox");
    std::cout << "  ✓ Core 1 (exec): pass + forbidden commands blocked (rm: " << rmRes.message
              << "; cmd: " << cmdRes.message
              << "; entries_before=" << execEntriesBefore.size()
              << ", entries_after=" << execEntriesAfter.size()
              << ", junk_files_created=0)\n";

    // 2. Core 2: write_file / read_file
    check(registry.execute("write_file", R"({"path":"hello.txt","content":"AI-Agent R14"})").success, "write_file failed");
    const auto readOk = registry.execute("read_file", "hello.txt");
    check(readOk.success && readOk.message == "AI-Agent R14", "read_file mismatch");
    check(!registry.execute("read_file", "../outside.txt").success, "read_file must block traversal");
    std::cout << "  ✓ Core 2 (read_file / write_file): pass + failure case\n";

    // 3. Core 3: web_search
    const auto searchOk = registry.execute("web_search", R"({"query":"chrono"})");
    check(searchOk.success && searchOk.message.find("cppreference") != std::string::npos, "web_search failed");
    check(!registry.execute("web_search", "").success, "web_search must reject empty query");
    std::cout << "  ✓ Core 3 (web_search" << (EDU_HAS_CURL ? "" : " [offline stub]") << "): pass + failure case\n";

    // 4. Core 4: memory_save / memory_search
    check(registry.execute("memory_save", "Deadline OOP R14 la ngay 10/12").success, "memory_save failed");
    const auto memOk = registry.execute("memory_search", "R14");
    check(memOk.success && memOk.message.find("R14") != std::string::npos, "memory_search failed");
    check(!registry.execute("memory_save", "").success, "memory_save must reject empty content");
    std::cout << "  ✓ Core 4 (memory_save / memory_search): pass + failure case\n";

    // 5. Core 5: calculator
    const auto calcOk = registry.execute("calculator", "15 * 17");
    check(calcOk.success && calcOk.message == "255", "calculator failed");
    check(!registry.execute("calculator", "10 / 0").success, "calculator must reject division by zero");
    std::cout << "  ✓ Core 5 (calculator): pass + failure case\n";

    // 6. Extension Type 1: Domain State & Lookup (task_manager, task_lookup)
    check(registry.execute("task_manager",
          R"({"action":"add","task":{"id":"R14_T2","title":"Lab 2","course_id":"CSC10003","estimated_minutes":45}})").success,
          "task_manager add failed");
    const auto lookupOk = registry.execute("task_lookup", R"({"action":"find_by_id","task_id":"R14_T2"})");
    check(lookupOk.success && lookupOk.message.find("Lab 2") != std::string::npos, "task_lookup failed");
    check(!registry.execute("task_lookup", "NON_EXISTENT").success, "task_lookup must fail on missing ID");
    std::cout << "  ✓ Extension 1 (task_lookup / task_manager): pass + failure case\n";

    // 7. Extension Type 2: Domain Planning & Verification (schedule_solver, conflict_checker)
    // Ca lỗi: conflict_checker trước khi chạy schedule_solver
    check(!registry.execute("conflict_checker", "check").success, "conflict_checker must fail before schedule_solver");
    const auto solveOk = registry.execute("schedule_solver", "preview");
    check(solveOk.success, "schedule_solver preview failed");
    const auto checkOk = registry.execute("conflict_checker", "check");
    check(checkOk.success && checkOk.message.find("Burnout score") != std::string::npos, "conflict_checker check failed");
    std::cout << "  ✓ Extension 2 (schedule_solver / conflict_checker): pass + failure case\n";

    // 8. Extension Type 3: Decomposition & Artifact Export (task_decomposer, ics_exporter)
    const auto decompOk = registry.execute("task_decomposer",
          R"({"task_id":"R14_PROJ","title":"Do an R14","course_id":"CSC10003","pattern":"lab","estimated_minutes":120,"bootstrap_workspace":true})");
    check(decompOk.success, "task_decomposer failed");
    check(repo->exists("R14_PROJ_prep") && repo->exists("R14_PROJ_impl"), "AutoSync to TaskRepository failed");
    check(!registry.execute("task_decomposer", R"({"title":"missing id"})").success, "task_decomposer must reject missing id");

    const std::string icsPath = (sandboxDir / "r14_out.ics").string();
    json icsReq = {
        {"output_path", icsPath},
        {"events", {{
            {"uid", "r14-01@eduschedule.agent"},
            {"summary", "Hoc OOP R14"},
            {"description", "Kiem thu xuat lich"},
            {"start_utc", "2026-12-08T01:00:00Z"},
            {"end_utc", "2026-12-08T02:00:00Z"}
        }}}
    };
    const auto icsOk = registry.execute("ics_exporter", icsReq.dump());
    check(icsOk.success, "ics_exporter failed: " + icsOk.message);
    const std::string icsContent = readTextFile(sandboxDir / "r14_out.ics");
    check(icsContent.find("BEGIN:VCALENDAR") != std::string::npos &&
          icsContent.find("BEGIN:VEVENT") != std::string::npos,
          "Generated .ics missing VCALENDAR/VEVENT");
    check(!registry.execute("ics_exporter", R"({"events":[]})").success, "ics_exporter must reject empty events");
    std::cout << "  ✓ Extension 3 (task_decomposer / ics_exporter): pass + failure case\n";
}

} // namespace

int main() {
    const auto tempRoot = std::filesystem::temp_directory_path() / "eduschedule_r14_test";
    std::filesystem::remove_all(tempRoot);
    std::filesystem::create_directories(tempRoot);

    try {
        testFourEasyBenchmarksWithOracle(tempRoot);
        testAll5CoreAnd3ExtensionToolsOnRealRegistry(tempRoot);
        std::filesystem::remove_all(tempRoot);
        std::cout << "\n>>> ALL TASK-R14 BENCHMARK & TOOL REGISTRY TESTS PASSED! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[FAIL] " << e.what() << '\n';
        std::filesystem::remove_all(tempRoot);
        return 1;
    }
}
