// Kiem thu tich hop R11: SQLite (2 phien) -> Scheduler (lich that) -> ICS RFC 5545 -> Trajectory JSON.
#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "harness/harness_runner.h"
#include "models/sqlite_task_repository.h"
#include "scheduler/scheduler.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/ics_exporter_tool.h"
#include "tools/memory_tool.h"
#include "tools/web_search_tool.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace edu_schedule;
using namespace std::chrono;
using namespace std::chrono_literals;
using Json = nlohmann::json;

namespace {

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

class ScriptedLLM final : public LLMClient {
public:
    explicit ScriptedLLM(std::vector<std::string> script) : script_(std::move(script)) {}

    LLMResult chat(const std::vector<ChatMessage>&) override {
        if (next_ >= script_.size()) {
            return make_error(LLMErrorType::InvalidRequest, "script exhausted");
        }
        LLMResponse response;
        response.content = script_[next_++];
        response.model_used = "r11-scripted";
        response.total_tokens = 5;
        return response;
    }
    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    std::vector<std::string> script_;
    std::size_t next_ = 0;
    LLMConfig config_;
};

std::string readBinaryFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    check(in.is_open(), "Khong mo duoc file de kiem chung: " + path.string());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::filesystem::path findMockSearchJson() {
    if (std::filesystem::exists("assets/mock_web_search.json")) {
        return "assets/mock_web_search.json";
    }
    if (std::filesystem::exists("../assets/mock_web_search.json")) {
        return "../assets/mock_web_search.json";
    }
    return "assets/mock_web_search.json";
}

} // namespace

int main(int argc, char* argv[]) {
    std::filesystem::path demoIcsPath;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--export-demo" && i + 1 < argc) {
            demoIcsPath = argv[++i];
        }
    }

    std::error_code ec;
    const auto workDir = std::filesystem::temp_directory_path() / "eduschedule_r11_e2e";
    std::filesystem::remove_all(workDir, ec);
    std::filesystem::create_directories(workDir, ec);

    const auto dbPath = workDir / "eduschedule_r11.db";
    const auto icsPath = workDir / "r11_schedule.ics";
    const auto trajDir = workDir / "trajectories";

    // 01:00 UTC = 08:00 ICT (gio Viet Nam) ngay 04/12/2026.
    const TimePoint now = sys_days{2026y / December / 4} + 1h;
    const TimePoint planningEnd = now + 36h;

    // 1. Phien 1: Ghi Task va Memory vao SQLite roi dong ket noi.
    {
        SqliteTaskRepository repo(dbPath);
        const Task t1{
            "T1", "Thiet ke UML & CSDL SQLite", "CS202",
            now + 12h, 90, 90, Priority::High, TaskStatus::Todo, {}
        };
        const Task t2{
            "T2", "Tich hop ICS & Trajectory", "CS202",
            now + 28h, 60, 60, Priority::Mid, TaskStatus::Todo, {"T1"}
        };
        check(repo.add(t1) && repo.add(t2), "Phien 1: Khong the ghi 2 Task vao SQLite");
        check(repo.count() == 2, "Phien 1: So luong Task trong SQLite sai");

        MemorySaveTool memSave(dbPath);
        const ToolResult saved = memSave.execute(R"({
            "memory_id": "mem_r11_01",
            "content": "Uu tien hoan thanh T1 truoc T2 cho mon CS202",
            "source_type": "course",
            "source_id": "CS202"
        })");
        check(saved.success, "Phien 1: MemorySaveTool that bai");
    }
    std::cout << "[PASS] 1. Phien 1 ghi Task va Memory vao SQLite thanh cong.\n";

    // 2. Phien 2: Mo lai DB -> xac minh persistence -> chay full luong qua AgentLoop + HarnessRunner.
    {
        auto repo = std::make_shared<SqliteTaskRepository>(dbPath);
        const std::vector<Task> persistedTasks = repo->findAll();
        check(persistedTasks.size() == 2, "Phien 2: Du lieu Task khong ben vung qua 2 lan mo DB");
        const auto t2Opt = repo->findById("T2");
        check(t2Opt.has_value() && t2Opt->dependencies == std::vector<std::string>{"T1"},
              "Phien 2: Quan he phu thuoc T2 -> T1 bi mat sau khi mo lai DB");

        auto validator = std::make_shared<ConstraintValidator>();
        auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
        Scheduler scheduler(validator, strategy);
        Schedule currentSchedule;
        auto proposalStore = std::make_shared<ScheduleProposalStore>();
        auto webSearch = std::make_shared<WebSearchTool>(findMockSearchJson(), "");

        ToolRegistry registry;
        registry.setTaskRepository(repo);
        registry.registerTool(std::make_unique<MemorySaveTool>(dbPath));
        registry.registerTool(std::make_unique<MemorySearchTool>(dbPath));
        registry.registerTool(std::make_unique<ScheduleSolverTool>(
            scheduler, persistedTasks, currentSchedule, now, planningEnd, proposalStore));
        registry.registerTool(std::make_unique<ConflictCheckerTool>(
            *validator, persistedTasks, currentSchedule, Schedule{}, now, proposalStore));
        registry.registerTool(std::make_unique<ICSExporterTool>(
            icsPath, webSearch, proposalStore, repo));

        registry.allowTool("memory_save");
        registry.allowTool("memory_search");
        registry.allowTool("schedule_solver");
        registry.allowTool("conflict_checker");
        registry.allowTool("ics_exporter");

        const std::string exportCall = Json({
            {"tool_name", "ics_exporter"},
            {"arguments", {
                {"output_path", icsPath.string()},
                {"source", "proposal"},
                {"search_query", "SQLite"}
            }}
        }).dump();

        auto llm = std::make_shared<ScriptedLLM>(std::vector<std::string>{
            R"({"tool_name":"memory_save","arguments":{"memory_id":"mem_r11_02","content":"Da kiem tra du lieu CS202 o phien 2","source_type":"note","source_id":"CS202"}})",
            R"({"tool_name":"memory_search","arguments":{"query":"CS202","limit":5}})",
            R"({"tool_name":"schedule_solver","arguments":{}})",
            R"({"tool_name":"conflict_checker","arguments":{}})",
            exportCall,
            R"({"final_answer":"Hoan tat R11: da luu/tim SQLite, xep lich that va xuat file .ics."})"
        });

        AgentLoop agent(llm, 8);
        agent.setToolRegistry(registry);

        HarnessRunner runner(
            std::make_shared<NativeEnvironment>(workDir),
            std::make_shared<KeywordEvaluator>(),
            trajDir
        );

        BenchmarkTask task;
        task.id = "R11-E2E";
        task.difficulty = "medium";
        task.description = "Tich hop SQLite + Scheduler + ICS + Trajectory";
        task.instruction = "Luu/tim ky uc CS202, xep lich tu SQLite, kiem tra xung dot va xuat .ics";
        task.eval_type = "keyword";
        task.expected_keywords = {"SQLite", ".ics"};
        task.max_steps = 8;

        const BenchmarkResult benchRes = runner.runTask(agent, task, "r11-scripted");
        check(benchRes.passed, "HarnessRunner cham truot ca tich hop R11: " + benchRes.evaluation.failure_reason);
        check(benchRes.trajectory_saved && benchRes.trajectory_error.empty(),
              "Khong luu duoc trajectory R11: " + benchRes.trajectory_error);

        // 3. Kiem chung file .ics khop tung StudySession cua Scheduler va ten Task tu SQLite.
        check(proposalStore->latestProposal.has_value(), "ScheduleProposalStore khong co proposal");
        const auto& sessions = proposalStore->latestProposal->proposedSchedule.studySessions;
        check(sessions.size() >= 2, "Scheduler phai xep duoc it nhat 2 phien cho T1 va T2");

        const std::string icsContent = readBinaryFile(icsPath);
        check(icsContent.starts_with("BEGIN:VCALENDAR\r\n"), "File .ics thieu BEGIN:VCALENDAR CRLF");
        check(icsContent.ends_with("END:VCALENDAR\r\n"), "File .ics thieu END:VCALENDAR CRLF");
        check(icsContent.find("\r\r\n") == std::string::npos, "File .ics bi lap CR (\\r\\r\\n)");
        check(icsContent.find("SUMMARY:[CS202] Thiet ke UML & CSDL SQLite\r\n") != std::string::npos,
              "File .ics thieu tieu de Task T1 tu SQLite");
        check(icsContent.find("SUMMARY:[CS202] Tich hop ICS & Trajectory\r\n") != std::string::npos,
              "File .ics thieu tieu de Task T2 tu SQLite");
        check(icsContent.find("https://www.sqlite.org/c3ref/intro.html") != std::string::npos,
              "File .ics thieu link tai lieu tu WebSearchTool");

        for (const StudySession& session : sessions) {
            if (session.status != SessionStatus::Planned) continue;
            const std::string expectedStart = "DTSTART:" + IcsExporter::formatUtcTimestamp(session.time.start) + "\r\n";
            const std::string expectedEnd = "DTEND:" + IcsExporter::formatUtcTimestamp(session.time.end) + "\r\n";
            check(icsContent.find(expectedStart) != std::string::npos, "Sai DTSTART trong file .ics");
            check(icsContent.find(expectedEnd) != std::string::npos, "Sai DTEND trong file .ics");
        }

        // 4. Kiem chung file trajectory_R11-E2E.json ghi du 5 buoc tool + 1 final_answer.
        const auto trajPath = trajDir / "trajectory_R11-E2E.json";
        const Json trajJson = Json::parse(readBinaryFile(trajPath));
        check(trajJson["success"] == true && trajJson["total_tokens"] == 30, "Sai tong ket trajectory R11");
        check(trajJson["steps"].size() == 6, "Trajectory R11 phai ghi du 6 buoc");
        check(trajJson["steps"][0]["action"]["tool"] == "memory_save" && trajJson["steps"][0]["tool_success"] == true,
              "Buoc 1 phai la memory_save thanh cong");
        check(trajJson["steps"][1]["action"]["tool"] == "memory_search" &&
                  trajJson["steps"][1]["tool_result"].get<std::string>().find("mem_r11_01") != std::string::npos,
              "Buoc 2 memory_search phai doc duoc du lieu tu phien 1");
        check(trajJson["steps"][2]["action"]["tool"] == "schedule_solver" && trajJson["steps"][2]["tool_success"] == true,
              "Buoc 3 phai la schedule_solver thanh cong");
        check(trajJson["steps"][3]["action"]["tool"] == "conflict_checker" && trajJson["steps"][3]["tool_success"] == true,
              "Buoc 4 phai la conflict_checker thanh cong");
        check(trajJson["steps"][4]["action"]["tool"] == "ics_exporter" && trajJson["steps"][4]["tool_success"] == true,
              "Buoc 5 phai la ics_exporter thanh cong");
        check(trajJson["steps"][5]["terminal_status"] == "completed", "Buoc 6 phai ket thuc completed");

        if (!demoIcsPath.empty()) {
            if (demoIcsPath.has_parent_path()) {
                std::filesystem::create_directories(demoIcsPath.parent_path(), ec);
            }
            std::filesystem::copy_file(icsPath, demoIcsPath,
                                       std::filesystem::copy_options::overwrite_existing, ec);
            check(!ec, "Khong the sao chep file demo .ics sang: " + demoIcsPath.string());
            std::cout << "[INFO] Da xuat file lich mau de nhap thu: "
                      << std::filesystem::absolute(demoIcsPath).string() << '\n';
        }
    }
    std::cout << "[PASS] 2. Luong E2E SQLite (2 phien) -> Scheduler -> ICS -> Trajectory thanh cong.\n";

    // 5. Edge cases & xu ly loi cua ICSExporterTool khi noi vao proposal.
    {
        auto emptyStore = std::make_shared<ScheduleProposalStore>();
        ICSExporterTool exporter(workDir / "err.ics", nullptr, emptyStore, nullptr);
        check(!exporter.execute(R"({"source":"proposal"})").success,
              "Phai tu choi xuat khi chua co proposal");

        SchedulingResult infeasible;
        infeasible.status = SchedulingStatus::Infeasible;
        emptyStore->latestProposal = infeasible;
        check(!exporter.execute(R"({"source":"proposal"})").success,
              "Phai tu choi xuat lich Infeasible");

        // Tao file chan thu muc de kiem tra bao loi ghi file .ics ro rang.
        const auto blocker = workDir / "ics_blocker";
        {
            std::ofstream f(blocker, std::ios::binary);
            f << "not-a-dir";
        }
        SchedulingResult validProposal;
        validProposal.status = SchedulingStatus::Scheduled;
        validProposal.proposedSchedule.studySessions.push_back(StudySession{
            "S1", "T1", TimeSlot{now, now + 1h}, false, SessionStatus::Planned
        });
        emptyStore->latestProposal = validProposal;

        const ToolResult blockedRes = exporter.execute(Json({
            {"source", "proposal"},
            {"output_path", (blocker / "out.ics").string()}
        }).dump());
        check(!blockedRes.success && blockedRes.message.find("ics_blocker") != std::string::npos,
              "Phai bao ro loi va duong dan khi ghi .ics that bai");
    }
    std::cout << "[PASS] 3. Edge cases (thieu proposal, Infeasible, loi ghi file .ics) dat 100%.\n";

    std::filesystem::remove_all(workDir, ec);
    std::cout << "=== TAT CA KIEM THU TICH HOP R11 DA VUOT QUA ===\n";
    return 0;
}
