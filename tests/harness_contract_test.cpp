#include "harness/trajectory.h"
#include "harness/environment.h"
#include "harness/evaluator.h"
#include "harness/harness_runner.h"
#include "agent/agent_loop.h"
#include "client/llm_client.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace edu_schedule;
using Json = nlohmann::json;

namespace {

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "[FAILED] " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

// LLM giả trả một nội dung cố định, hoặc lỗi timeout; không cần mạng hay Ollama.
class FakeLLM final : public LLMClient {
public:
    FakeLLM(std::string content, int totalTokens, bool fail = false)
        : content_(std::move(content)), totalTokens_(totalTokens), fail_(fail) {}

    LLMResult chat(const std::vector<ChatMessage>&) override {
        if (fail_) return make_error(LLMErrorType::Timeout, "fake timeout");
        LLMResponse response;
        response.content = content_;
        response.model_used = "fake-harness";
        response.total_tokens = totalTokens_;
        return response;
    }
    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    std::string content_;
    int totalTokens_;
    bool fail_;
    LLMConfig config_;
};

// Agent mà think() luôn ném exception, để kiểm tra Runner không bị sập theo.
class ThrowingAgent final : public AgentLoop {
public:
    ThrowingAgent() : AgentLoop(std::shared_ptr<LLMClient>{}, 3) {}
    [[nodiscard]] bool hookIsSet() const { return static_cast<bool>(step_hook_); }

protected:
    std::optional<AgentDecision> think(int, const std::string&) override {
        throw std::runtime_error("think exploded");
    }
};

// Môi trường đếm số lần setup/teardown để kiểm tra teardown luôn được gọi.
class CountingEnvironment final : public IEnvironment {
public:
    int setups = 0;
    int teardowns = 0;
    void setup() override { ++setups; }
    void teardown() override { ++teardowns; }
    [[nodiscard]] std::filesystem::path getWorkingDir() const override { return "."; }
    [[nodiscard]] bool isSandbox() const noexcept override { return false; }
    [[nodiscard]] bool isPathAllowed(const std::filesystem::path&) const override { return true; }
};

BenchmarkTask makeTask(std::string id, std::vector<std::string> keywords) {
    BenchmarkTask task;
    task.id = std::move(id);
    task.difficulty = "easy";
    task.instruction = "Cho biet ten du an";
    task.expected_keywords = std::move(keywords);
    task.max_steps = 3;
    return task;
}

Json readJson(const std::filesystem::path& path) {
    std::ifstream in(path);
    check(in.is_open(), "Khong mo duoc file JSON can doc lai");
    return Json::parse(in);
}

void checkCalendarOracle() {
    const auto root = std::filesystem::path(__FILE__).parent_path().parent_path();
    const auto sessions = readJson(root/"tests/fixtures/core03/valid.json").at("proposed_schedule").at("study_sessions");
    const auto summaries = readJson(root/"benchmark/fixtures/expected.json").at("cases").at("BM-06")
                              .at("expected").at("summary_by_task");
    std::vector<IcsEvent> events;
    for (const auto& row : sessions) {
        const auto id = row.at("task_id").get<std::string>();
        events.push_back({id, summaries.at(id), "", {
            TimePoint{std::chrono::seconds{row.at("start_utc_seconds").get<long long>()}},
            TimePoint{std::chrono::seconds{row.at("end_utc_seconds").get<long long>()}}}});
    }
    std::ranges::reverse(events);
    auto valid = IcsExporter::toIcsString(events);
    r15::calendar(valid, sessions, summaries);
    auto reject = [&](std::string bytes) {
        try { r15::calendar(bytes, sessions, summaries); }
        catch (const std::exception&) { return; }
        check(false, "BM-06 accepted invalid calendar");
    };
    reject("");
    reject(std::string(valid).erase(valid.find('\r'), 1));
    reject(std::string(valid).erase(valid.find('Z', valid.find("DTSTART:")), 1));
    reject(std::string(valid).replace(valid.find("DTEND:")+6, 8, "20301201"));
    events.at(1).uid = events.at(0).uid;
    reject(IcsExporter::toIcsString(events));
    events.pop_back();
    reject(IcsExporter::toIcsString(events));
    std::cout << "[PASS] BM-06 reversed events and six invalid calendars.\n";
}

void checkBM05Evaluator() {
    const auto root = std::filesystem::path(__FILE__).parent_path().parent_path();
    const auto fixtures = root / "tests/fixtures/core03";
    const auto input = readJson(fixtures / "valid_request.json");
    const auto proposal = readJson(fixtures / "valid.json");
    const auto spec = readJson(root / "benchmark/fixtures/r15.json").at("tasks").at(0);
    BenchmarkTask task;
    task.id = spec.at("id");
    task.eval_type = spec.at("eval_type");
    task.max_steps = spec.at("max_steps");
    const FunctionalEvaluator evaluator(root);
    std::vector<Step> steps(4);
    for (int i = 0; i < 4; ++i) {
        steps[i].step_id = i + 1;
        steps[i].action_type = i == 3 ? "final_answer" : "tool_call";
        steps[i].tool_args = "{}";
    }
    steps[0].tool_name = "read_file";
    steps[0].tool_args = R"({"path":"valid_request.json"})";
    steps[0].tool_result = input.dump();
    steps[1].tool_name = "schedule_solver";
    steps[1].tool_result = proposal.dump();
    steps[2].tool_name = "conflict_checker";
    steps[2].tool_result = "No schedule conflicts found. Burnout score: 0/100";
    steps[2].checked_schedule = proposal.at("proposed_schedule");
    steps[3].terminal_status = "completed";
    steps[3].tool_args = R"({"status":"Scheduled","order":["A","B"],"planned_minutes":{"A":60,"B":60},"conflicts":false,"committed":false})";

    auto verify = [&](const std::vector<Step>& trace, std::string_view reason, bool completed = true) {
        Trajectory trajectory(task.id);
        for (const auto& step : trace) trajectory.addStep(step);
        trajectory.setSuccess(completed);
        trajectory.setFinalAnswer(trace.back().tool_args);
        const auto result = evaluator.evaluate(trajectory, task);
        check(result.passed == reason.empty() && result.score == (reason.empty() ? 1.0 : 0.0)
              && (reason.empty() ? result.failure_reason.empty() : result.failure_reason.contains(reason)),
              "BM-05 expected [" + std::string(reason) + "] got [" + result.failure_reason + "]");
    };
    verify(steps, "");
    verify(steps, "Agent did not complete", false);
    task.max_steps = 3;
    verify(steps, "Exceeded max steps");
    task.max_steps = 4;
    auto bad = steps;
    bad.erase(bad.begin() + 2);
    verify(bad, "three calls");
    bad = steps;
    std::swap(bad[0].tool_name, bad[1].tool_name);
    verify(bad, "read_file");
    bad = steps;
    bad[0].tool_result = "{}";
    verify(bad, "fixture content");
    bad = steps;
    bad[1].tool_result = "{";
    verify(bad, "Solver proposal");
    bad = steps;
    bad[1].tool_args = R"({"operation":"recovery_preview"})";
    verify(bad, "preview command");
    bad = steps;
    bad[2].tool_success = false;
    verify(bad, "conflict_checker");
    bad = steps;
    bad[2].checked_schedule.reset();
    verify(bad, "Missing checker");
    bad[2].checked_schedule = input.at("current_schedule");
    verify(bad, "another schedule");
    bad = steps;
    auto report = Json::parse(bad.back().tool_args);
    report["conflicts"] = true;
    bad.back().tool_args = report.dump();
    verify(bad, "contradicts");

    auto withProposal = [&](const Json& value, std::string_view reason) {
        auto trace = steps;
        trace[1].tool_result = value.dump();
        trace[2].checked_schedule = value.at("proposed_schedule");
        verify(trace, reason);
    };
    withProposal(readJson(fixtures / "partial.json"), "Scheduled");
    auto changed = proposal;
    changed["committed"] = true;
    withProposal(changed, "flags");
    changed = proposal;
    changed["proposed_schedule"]["fixed_events"].clear();
    withProposal(changed, "Fixed event");
    changed = proposal;
    auto& sessions = changed["proposed_schedule"]["study_sessions"];
    auto part = sessions.at(0);
    auto midpoint = part.at("start_utc_seconds").get<std::int64_t>() + 1800;
    sessions[0]["end_utc_seconds"] = midpoint;
    withProposal(changed, "Incorrect task duration");
    part["start_utc_seconds"] = midpoint;
    part["id"] = "A-second";
    sessions.push_back(part);
    withProposal(changed, "");
    sessions[0]["end_utc_seconds"] = 1.5;
    withProposal(changed, "integer UTC seconds");
    std::cout << "[PASS] BM-05 constructed trajectories.\n";
}

} // namespace

int main() {
    checkBM05Evaluator();
    checkCalendarOracle();
    std::cout << "=== BAT DAU KIEM THU HARNESS CONTRACT ===\n";

    std::error_code ec;
    const auto outDir = std::filesystem::temp_directory_path() / "eduschedule_harness_contract";
    std::filesystem::remove_all(outDir, ec);

    // 1. Environment
    NativeEnvironment nativeEnv;
    nativeEnv.setup();
    check(!nativeEnv.isSandbox(), "NativeEnvironment khong phai sandbox");
    nativeEnv.teardown();

    const auto sandboxDir = outDir / "sandbox";
    SandboxEnvironment sandboxEnv(sandboxDir);
    sandboxEnv.setup();
    check(sandboxEnv.isSandbox(), "SandboxEnvironment phai la sandbox");
    check(sandboxEnv.isPathAllowed(sandboxDir / "data.txt"), "Duong dan hop le trong sandbox bi chan");
    check(!sandboxEnv.isPathAllowed(sandboxDir / ".." / "outside.txt"), "Path traversal khong bi chan");
    sandboxEnv.teardown();
    std::cout << "[PASS] Environment native va sandbox.\n";

    // 2. Trajectory va Step serialization
    Trajectory traj("task_test_001", "mock_model");
    Step step1;
    step1.step_id = 1;
    step1.thought = "Can tra cuu han nop bai";
    step1.action_type = "tool_call";
    step1.tool_name = "task_lookup";
    step1.tool_args = "T1";
    step1.tool_result = "Found task: OOP Assignment";
    step1.latency_ms = 120;
    traj.addStep(step1);
    traj.setFinalAnswer("Hoan tat: Deadline la ngay 30/10.");
    traj.setSuccess(true);
    traj.setTotalTimeMs(500);

    const auto jsonOutput = traj.toJson();
    check(jsonOutput["task_id"] == "task_test_001", "Sai task_id");
    check(jsonOutput["steps"].size() == 1, "Sai so luong steps");
    check(jsonOutput["steps"][0]["tool_result"] == "Found task: OOP Assignment", "Sai tool_result");
    check(jsonOutput["steps"][0]["tokens_used"].is_null(), "Buoc khong co token phai la null");
    check(jsonOutput["total_tokens"].is_null(), "total_tokens phai la null khi khong co du lieu");
    check(jsonOutput["steps"][0]["terminal_status"].is_null(), "terminal_status rong phai la null");
    std::cout << "[PASS] Trajectory va Step xuat JSON, token thieu la null.\n";

    // 3. KeywordEvaluator
    const BenchmarkTask evalTask = [] {
        auto t = makeTask("task_test_001", {"Deadline", "30/10"});
        t.max_steps = 5;
        return t;
    }();
    KeywordEvaluator keywordEval;
    const EvaluationResult evalRes = keywordEval.evaluate(traj, evalTask);
    check(evalRes.passed && evalRes.score == 1.0, "KeywordEvaluator cham sai ca dung");

    const EvaluationResult missRes = keywordEval.evaluate(traj, makeTask("x", {"Deadline", "khong-co"}));
    check(!missRes.passed && missRes.score == 0.5, "KeywordEvaluator phai tru diem khi thieu tu khoa");
    std::cout << "[PASS] KeywordEvaluator.\n";

    // 4. Runner: dap an dung, token duoc ghi tu model_response
    {
        auto env = std::make_shared<CountingEnvironment>();
        HarnessRunner runner(env, std::make_shared<KeywordEvaluator>(), outDir / "ok");
        AgentLoop agent(std::make_shared<FakeLLM>(R"({"final_answer":"EduSchedule-Agent"})", 7), 3);

        const BenchmarkResult res = runner.runTask(agent, makeTask("T_OK", {"EduSchedule"}), "fake-harness");
        check(res.passed && res.agent_status == "completed", "Runner phai cham dat ca hoan thanh");
        check(res.difficulty == "easy", "Runner phai giu difficulty");
        check(env->setups == 1 && env->teardowns == 1, "Runner phai goi setup/teardown dung 1 lan");
        check(res.trajectory_saved, "Runner phai luu trajectory");
        check(res.trajectory.totalTokens() == 7, "Token phai lay tu model_response");

        const Json saved = readJson(outDir / "ok" / "trajectory_T_OK.json");
        check(saved["total_tokens"] == 7 && saved["steps"][0]["tokens_used"] == 7, "Sai token trong file");
        check(saved["steps"][0]["terminal_status"] == "completed", "Sai terminal_status trong file");
        check(saved["steps"][0]["action"]["type"] == "final_answer", "Sai action type");
    }
    std::cout << "[PASS] Runner ghi token va terminal_status tu StepEvent.\n";

    // 5. Runner: API khong tra token -> null
    {
        HarnessRunner runner(nullptr, nullptr, outDir / "notoken");
        AgentLoop agent(std::make_shared<FakeLLM>(R"({"final_answer":"EduSchedule-Agent"})", 0), 3);
        const BenchmarkResult res = runner.runTask(agent, makeTask("T_NOTOKEN", {"EduSchedule"}));
        check(res.passed && !res.trajectory.totalTokens().has_value(), "Token 0 phai duoc coi la khong co du lieu");
        check(readJson(outDir / "notoken" / "trajectory_T_NOTOKEN.json")["total_tokens"].is_null(),
              "total_tokens trong file phai la null");
    }
    std::cout << "[PASS] Thieu du lieu token thi ghi null.\n";

    // 6. Runner: LLM loi -> ghi error_message va terminal_status
    {
        HarnessRunner runner(nullptr, nullptr, outDir / "llmerr");
        AgentLoop agent(std::make_shared<FakeLLM>("", 0, true), 3);
        const BenchmarkResult res = runner.runTask(agent, makeTask("T_LLMERR", {"EduSchedule"}));
        check(!res.passed && res.agent_status == "llm_error", "Loi LLM phai bi cham truot");
        const Json saved = readJson(outDir / "llmerr" / "trajectory_T_LLMERR.json");
        check(saved["success"] == false && saved["steps"].size() == 1, "Loi LLM phai ghi 1 buoc");
        check(saved["steps"][0]["terminal_status"] == "llm_error", "Thieu terminal_status llm_error");
        check(saved["steps"][0]["error_message"] == "Timeout: fake timeout", "Sai error_message");
    }
    std::cout << "[PASS] Loi LLM duoc ghi nhan trong trajectory.\n";

    // 7. Runner: agent.run() nem exception -> khong sap, van teardown va go hook
    {
        auto env = std::make_shared<CountingEnvironment>();
        HarnessRunner runner(env, nullptr, outDir / "abort");
        ThrowingAgent agent;
        const BenchmarkResult res = runner.runTask(agent, makeTask("T_ABORT", {"x"}));
        check(!res.passed && res.agent_status == "aborted", "Exception phai thanh ket qua truot");
        check(env->setups == 1 && env->teardowns == 1, "Teardown phai chay ke ca khi exception");
        check(!agent.hookIsSet(), "Hook phai duoc go sau khi exception");
        check(res.evaluation.failure_reason == "think exploded", "Phai ghi ly do exception");
        check(readJson(outDir / "abort" / "trajectory_T_ABORT.json")["error_message"].get<std::string>()
                  .find("think exploded") != std::string::npos, "Trajectory phai ghi loi abort");
    }
    std::cout << "[PASS] Exception tu agent duoc bat, teardown va go hook an toan.\n";

    // Evaluators may inspect artifacts that teardown removes.
    {
        struct Probe final : IEvaluator {
            CountingEnvironment& env;
            explicit Probe(CountingEnvironment& e) : env(e) {}
            std::string_view name() const noexcept override { return "Probe"; }
            EvaluationResult evaluate(const Trajectory& trace, const BenchmarkTask&) const override {
                check(trace.isSuccess() && env.setups == 1 && env.teardowns == 0,
                      "Evaluation must run after Agent and before teardown");
                throw std::runtime_error("evaluator failure");
            }
        };
        auto env = std::make_shared<CountingEnvironment>();
        HarnessRunner runner(env, std::make_shared<Probe>(*env), outDir / "probe");
        AgentLoop agent(std::make_shared<FakeLLM>(R"({"final_answer":"done"})", 1), 2);
        try {
            runner.runTask(agent, makeTask("probe", {}));
            check(false, "Expected evaluator exception");
        } catch (const std::runtime_error& e) {
            check(std::string_view(e.what()) == "evaluator failure" && env->teardowns == 1,
                  "Evaluator exception must trigger teardown exactly once");
        }
    }

    // 8. Batch va eval_summary.json
    {
        HarnessRunner runner(nullptr, nullptr, outDir / "batch");
        const std::vector<BenchmarkTask> tasks = {
            makeTask("B1", {"EduSchedule"}), makeTask("B2", {"khong-co-trong-dap-an"})};
        const auto factory = [](const BenchmarkTask&) {
            return std::make_unique<AgentLoop>(
                std::make_shared<FakeLLM>(R"({"final_answer":"EduSchedule-Agent"})", 4), 3);
        };
        const BatchSummary summary = runner.runBatch(factory, tasks, "fake-harness");
        check(summary.total_tasks == 2 && summary.passed_tasks == 1 && summary.success_rate == 50.0,
              "Tong ket batch sai");

        const auto summaryPath = outDir / "batch" / "eval_summary.json";
        const auto savedSummary = HarnessRunner::saveSummary(summary, "fake-harness", summaryPath);
        check(savedSummary.has_value(), "Khong ghi duoc eval_summary");
        const Json saved = readJson(summaryPath);
        check(saved["model"] == "fake-harness" && saved["total_tasks"] == 2, "Sai truong tong trong summary");
        check(saved["total_tokens"] == 8, "Tong token phai cong tu cac buoc co du lieu");
        check(saved["results"].size() == 2 && saved["results"][0]["passed"] == true
                  && saved["results"][1]["passed"] == false, "Sai ket qua tung task");
        check(saved["results"][0]["trajectory_error"] == "", "Ca ghi thanh cong phai co trajectory_error rong");
        check(!saved["results"][1]["failure_reason"].get<std::string>().empty(), "Ca truot phai co failure_reason");

        const BatchSummary empty = runner.runBatch(factory, {}, "fake-harness");
        const Json emptyJson = empty.toJson("fake-harness");
        check(emptyJson["total_tasks"] == 0 && emptyJson["success_rate"] == 0.0
                  && emptyJson["total_tokens"].is_null() && emptyJson["results"].empty(),
              "Batch rong phai ra summary hop le");
    }
    std::cout << "[PASS] Batch va eval_summary.json, ke ca batch rong.\n";

    // 9. Loi ghi file (std::expected) cho Trajectory, runTask va saveSummary
    {
        const auto blocker = outDir / "file_blocker";
        std::filesystem::create_directories(outDir, ec);
        {
            std::ofstream f(blocker, std::ios::binary);
            f << "block";
        }

        const auto badTrajPath = blocker / "trajectory_bad.json";
        const auto trajRes = traj.saveToFile(badTrajPath);
        check(!trajRes.has_value(), "saveToFile phai bao loi khi duong dan bi chan boi file thuong");
        check(trajRes.error().find("file_blocker") != std::string::npos,
              "Thong bao loi saveToFile phai chua duong dan bi loi");

        HarnessRunner badRunner(nullptr, nullptr, blocker);
        AgentLoop agent(std::make_shared<FakeLLM>(R"({"final_answer":"EduSchedule-Agent"})", 3), 3);
        const BenchmarkResult res = badRunner.runTask(agent, makeTask("T_IOERR", {"EduSchedule"}));
        check(!res.trajectory_saved, "trajectory_saved phai la false khi ghi that bai");
        check(!res.trajectory_error.empty() && res.trajectory_error.find("file_blocker") != std::string::npos,
              "trajectory_error phai ghi ro ly do va duong dan");

        const auto badSummary = HarnessRunner::saveSummary(BatchSummary{}, "fake-harness", blocker / "eval_summary.json");
        check(!badSummary.has_value() && badSummary.error().find("file_blocker") != std::string::npos,
              "saveSummary phai tra loi chi tiet khi ghi that bai");
    }
    std::cout << "[PASS] Bao loi ghi file chi tiet bang std::expected.\n";

    // 10. Xac nhan tach roi StepHook sau khi runTask ket thuc
    {
        class HookProbeAgent final : public AgentLoop {
        public:
            explicit HookProbeAgent(std::shared_ptr<LLMClient> llm) : AgentLoop(std::move(llm), 3) {}
            [[nodiscard]] bool hookIsSet() const { return static_cast<bool>(step_hook_); }
        };

        HarnessRunner runner(nullptr, nullptr, outDir / "detach");
        HookProbeAgent agent(std::make_shared<FakeLLM>(R"({"final_answer":"EduSchedule-Agent"})", 2));
        const BenchmarkResult res = runner.runTask(agent, makeTask("T_DETACH", {"EduSchedule"}));
        check(res.passed && !agent.hookIsSet(), "Hook phai duoc go sau khi runTask hoan thanh");

        // Chay lai agent ben ngoai Harness khong duoc ghi them vao trajectory cu.
        const std::string secondAnswer = agent.run("Chay doc lap");
        check(secondAnswer == "EduSchedule-Agent" && res.trajectory.stepCount() == 1,
              "Agent chay doc lap sau runTask phai hoan toan tach roi khoi Harness");
    }
    std::cout << "[PASS] Tach roi StepHook sau runTask.\n";

    // 11. R16: FunctionalEvaluator kiem chung file thuc te (tra loi dung chu nhung sai/thieu file phai truot)
    {
        const auto r16Dir = outDir / "r16_files";
        std::filesystem::create_directories(r16Dir, ec);
        const auto resultFile = r16Dir / "result.txt";

        Trajectory okTraj("R16-FILE", "fake-model");
        Step s;
        s.step_id = 1;
        s.action_type = "final_answer";
        okTraj.addStep(s);
        okTraj.setSuccess(true);
        okTraj.setFinalAnswer("Da tinh xong 15 * 17 = 255 va luu vao result.txt");

        FunctionalEvaluator funcEval(r16Dir);

        BenchmarkTask fileTask = makeTask("R16-FILE", {"255", "result.txt"});
        fileTask.eval_type = "functional";
        fileTask.expected_files.push_back(FileExpectation{
            resultFile, true, {"255"}, {"ERROR"}
        });

        // Ca doi chung 1: tra loi dung chu nhung file chua ton tai -> PHAI TRUOT
        const EvaluationResult missingFileRes = funcEval.evaluate(okTraj, fileTask);
        check(!missingFileRes.passed && missingFileRes.failure_reason.find("Missing expected file") != std::string::npos,
              "R16: Tra loi dung chu nhung thieu file phai bi cham truot");

        // Ca doi chung 2: file ton tai nhung sai noi dung -> PHAI TRUOT
        {
            std::ofstream out(resultFile, std::ios::binary);
            out << "Ket qua sai: 999";
        }
        const EvaluationResult wrongContentRes = funcEval.evaluate(okTraj, fileTask);
        check(!wrongContentRes.passed && wrongContentRes.failure_reason.find("missing required text") != std::string::npos,
              "R16: Tra loi dung chu nhung sai noi dung file phai bi cham truot");

        // Ca doi chung 3: file chua chuoi cam -> PHAI TRUOT
        {
            std::ofstream out(resultFile, std::ios::binary);
            out << "255 ERROR";
        }
        const EvaluationResult forbiddenRes = funcEval.evaluate(okTraj, fileTask);
        check(!forbiddenRes.passed && forbiddenRes.failure_reason.find("forbidden text") != std::string::npos,
              "R16: File chua chuoi cam phai bi cham truot");

        // Ca dung: file ton tai va dung noi dung -> DAT 1.0
        {
            std::ofstream out(resultFile, std::ios::binary);
            out << "Ket qua: 255";
        }
        const EvaluationResult passFileRes = funcEval.evaluate(okTraj, fileTask);
        check(passFileRes.passed && passFileRes.score == 1.0,
              "R16: File dung noi dung phai dat 1.0");
    }
    std::cout << "[PASS] R16 FunctionalEvaluator kiem chung file thuc te va chan ca tra loi ao.\n";

#ifdef EDUSCHEDULE_EVAL_HAS_SQLITE
    // 12. R16: FunctionalEvaluator kiem chung ban ghi trong SQLite DB thuc te
    {
        const auto dbDir = outDir / "r16_db";
        std::filesystem::create_directories(dbDir, ec);
        const auto dbFile = dbDir / "check.db";

        sqlite3* rawDb = nullptr;
        check(sqlite3_open(dbFile.string().c_str(), &rawDb) == SQLITE_OK && rawDb != nullptr,
              "Khong tao duoc DB kiem thu R16");
        const char* setupSql =
            "CREATE TABLE memories (memory_id TEXT PRIMARY KEY, content TEXT NOT NULL);"
            "INSERT INTO memories (memory_id, content) VALUES ('m1', 'Deadline OOP 20/12/2026');";
        check(sqlite3_exec(rawDb, setupSql, nullptr, nullptr, nullptr) == SQLITE_OK,
              "Khong nap duoc du lieu DB kiem thu R16");
        sqlite3_close_v2(rawDb);

        Trajectory dbTraj("R16-DB", "fake-model");
        Step s;
        s.step_id = 1;
        s.action_type = "final_answer";
        dbTraj.addStep(s);
        dbTraj.setSuccess(true);
        dbTraj.setFinalAnswer("Da luu Deadline OOP vao SQLite");

        FunctionalEvaluator funcEval(dbDir);

        // Ca dung: DB co ban ghi khop
        BenchmarkTask okDbTask = makeTask("R16-DB", {"Deadline OOP"});
        okDbTask.eval_type = "functional";
        okDbTask.expected_db.push_back(DbExpectation{dbFile, "memories", "content", "20/12/2026", 1});
        const EvaluationResult okDbRes = funcEval.evaluate(dbTraj, okDbTask);
        check(okDbRes.passed && okDbRes.score == 1.0, "R16: DB dung ban ghi phai dat 1.0");

        // Ca doi chung 1: tra loi dung chu nhung DB thieu ban ghi -> PHAI TRUOT
        BenchmarkTask missRowTask = makeTask("R16-DB-MISS", {"Deadline OOP"});
        missRowTask.eval_type = "functional";
        missRowTask.expected_db.push_back(DbExpectation{dbFile, "memories", "content", "KHONG_TON_TAI", 1});
        const EvaluationResult missRowRes = funcEval.evaluate(dbTraj, missRowTask);
        check(!missRowRes.passed && missRowRes.failure_reason.find("DB check failed") != std::string::npos,
              "R16: Tra loi dung chu nhung DB khong co ban ghi phai truot");

        // Ca doi chung 2: DB khong ton tai -> PHAI TRUOT
        BenchmarkTask noDbTask = makeTask("R16-DB-NONE", {"Deadline OOP"});
        noDbTask.eval_type = "functional";
        noDbTask.expected_db.push_back(DbExpectation{dbDir / "missing.db", "memories", "content", "OOP", 1});
        const EvaluationResult noDbRes = funcEval.evaluate(dbTraj, noDbTask);
        check(!noDbRes.passed && noDbRes.failure_reason.find("Missing expected SQLite") != std::string::npos,
              "R16: Thieu file SQLite phai truot");

        // Ca doi chung 3: ten bang khong hop le (chan SQL injection) -> PHAI TRUOT
        BenchmarkTask badIdentTask = makeTask("R16-DB-INJ", {"Deadline OOP"});
        badIdentTask.eval_type = "functional";
        badIdentTask.expected_db.push_back(DbExpectation{dbFile, "memories; DROP TABLE memories", "", "", 1});
        const EvaluationResult badIdentRes = funcEval.evaluate(dbTraj, badIdentTask);
        check(!badIdentRes.passed && badIdentRes.failure_reason.find("invalid table identifier") != std::string::npos,
              "R16: Ten bang SQL khong hop le phai bi chan");
    }
    std::cout << "[PASS] R16 FunctionalEvaluator kiem chung SQLite DB thuc te va chan ca ao.\n";
#endif

    // 13. R16: VLMEvaluator kiem chung bang chung anh va thong tin ky vong
    {
        VLMEvaluator vlmEval;

        BenchmarkTask vlmTask = makeTask("R16-VLM", {"OOP", "E203", "08:00"});
        vlmTask.eval_type = "vlm";
        vlmTask.expected_image = "timetable.png";

        // Ca doi chung 1: tra loi dung tu khoa nhung khong co bang chung anh -> PHAI TRUOT
        Trajectory noImgTraj("R16-VLM", "fake-vlm");
        Step plainStep;
        plainStep.step_id = 1;
        plainStep.action_type = "final_answer";
        noImgTraj.addStep(plainStep);
        noImgTraj.setSuccess(true);
        noImgTraj.setFinalAnswer("Mon OOP hoc luc 08:00 tai phong E203");
        const EvaluationResult noImgRes = vlmEval.evaluate(noImgTraj, vlmTask);
        check(!noImgRes.passed && noImgRes.failure_reason.find("Missing visual evidence") != std::string::npos,
              "R16 VLM: Thieu bang chung anh phai truot");

        // Ca doi chung 2: sai ten anh ky vong -> PHAI TRUOT
        Trajectory wrongImgTraj("R16-VLM", "fake-vlm");
        Step wrongImgStep;
        wrongImgStep.step_id = 1;
        wrongImgStep.action_type = "final_answer";
        wrongImgStep.evidence = Json{{"image", "other.png"}, {"extraction", {{"items", Json::array()}}}};
        wrongImgTraj.addStep(wrongImgStep);
        wrongImgTraj.setSuccess(true);
        wrongImgTraj.setFinalAnswer("Mon OOP hoc luc 08:00 tai phong E203");
        const EvaluationResult wrongImgRes = vlmEval.evaluate(wrongImgTraj, vlmTask);
        check(!wrongImgRes.passed && wrongImgRes.failure_reason.find("Expected image 'timetable.png'") != std::string::npos,
              "R16 VLM: Sai anh ky vong phai truot");

        // Ca doi chung 3: dung anh nhung thieu thong tin ky vong -> PHAI TRUOT voi diem tung phan
        Trajectory partialVlmTraj("R16-VLM", "fake-vlm");
        Step okImgStep;
        okImgStep.step_id = 1;
        okImgStep.action_type = "final_answer";
        okImgStep.evidence = Json{{"image", "timetable.png"}, {"extraction", {{"course", "OOP"}}}};
        partialVlmTraj.addStep(okImgStep);
        partialVlmTraj.setSuccess(true);
        partialVlmTraj.setFinalAnswer("Mon OOP luc 08:00");
        const EvaluationResult partialRes = vlmEval.evaluate(partialVlmTraj, vlmTask);
        check(!partialRes.passed && partialRes.score > 0.0 && partialRes.score < 1.0,
              "R16 VLM: Thieu phong hoc E203 phai truot voi diem tung phan");

        // Ca dung: dung anh + du thong tin ky vong -> DAT 1.0
        Trajectory okVlmTraj("R16-VLM", "fake-vlm");
        Step fullImgStep;
        fullImgStep.step_id = 1;
        fullImgStep.action_type = "final_answer";
        fullImgStep.evidence = Json{
            {"image", "timetable.png"},
            {"extraction", {{"course", "OOP"}, {"room", "E203"}}}
        };
        okVlmTraj.addStep(fullImgStep);
        okVlmTraj.setSuccess(true);
        okVlmTraj.setFinalAnswer("Lop OOP bat dau luc 08:00");
        const EvaluationResult okVlmRes = vlmEval.evaluate(okVlmTraj, vlmTask);
        check(okVlmRes.passed && okVlmRes.score == 1.0,
              "R16 VLM: Dung anh va du ky vong phai dat 1.0");
    }
    std::cout << "[PASS] R16 VLMEvaluator kiem chung anh va ky vong trich xuat.\n";

    std::filesystem::remove_all(outDir, ec);
    std::cout << "=== TAT CA TEST HARNESS CONTRACT DA VUOT QUA ===\n";
    return 0;
}
