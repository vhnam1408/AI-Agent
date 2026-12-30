#include "harness/trajectory.h"
#include "harness/environment.h"
#include "harness/evaluator.h"
#include "harness/harness_runner.h"
#include "agent/ToolRegistry.h"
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
    check(sandboxEnv.isPathAllowed(std::filesystem::path("data.txt")),
          "Duong dan tuong doi hop le trong sandbox phai duoc cho phep");
    check(!sandboxEnv.isPathAllowed(std::filesystem::path("../outside.txt")),
          "Path traversal tuong doi phai bi chan");
    check(!sandboxEnv.isPathAllowed(sandboxDir / ".." / "outside.txt"), "Path traversal khong bi chan");
    check(!sandboxEnv.isPathAllowed(outDir / "sandbox-old" / "data.txt"),
          "Tan cong sibling prefix 'sandbox-old' phai bi chan");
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

    // 11. REM-301: FunctionalEvaluator (positive + negative tests) & Strategy Factory
    {
        FunctionalEvaluator funcEval;
        DispatchingEvaluator dispatcher;

        // 11a. Strategy Factory selection & unknown eval_type error
        check(createEvaluator("keyword")->name() == "KeywordEvaluator", "Factory keyword");
        check(createEvaluator("functional")->name() == "FunctionalEvaluator", "Factory functional");
        check(createEvaluator("vlm")->name() == "VLMEvaluator", "Factory vlm");
        bool threwUnknown = false;
        try {
            (void)createEvaluator("bogus");
        } catch (const std::invalid_argument&) {
            threwUnknown = true;
        }
        check(threwUnknown, "Factory must throw on unknown eval_type");

        // 11b. Negative: Task with NO deterministic criteria must NOT false-positive PASS
        {
            Trajectory t("F_EMPTY_CRIT", "m");
            t.setSuccess(true);
            t.setFinalAnswer("I finished everything!");
            BenchmarkTask noCritTask;
            noCritTask.id = "F_EMPTY_CRIT";
            noCritTask.eval_type = "functional";
            noCritTask.max_steps = 4;
            const auto r = funcEval.evaluate(t, noCritTask);
            check(!r.passed && r.score == 0.0,
                  "FunctionalEvaluator must reject task with missing deterministic criteria");
        }

        // 11c. Calculator positive vs wrong numeric value vs fake answer without tool call
        BenchmarkTask calcTask;
        calcTask.id = "F_CALC";
        calcTask.eval_type = "functional";
        calcTask.max_steps = 4;
        calcTask.functional.required_tools = {"calculator"};
        calcTask.functional.expected_numeric_value = 4669.0;

        {
            Trajectory good("F_CALC", "m");
            Step s;
            s.step_id = 1;
            s.action_type = "tool_call";
            s.tool_name = "calculator";
            s.tool_result = "4669";
            s.tool_success = true;
            good.addStep(s);
            good.setSuccess(true);
            good.setFinalAnswer("Ket qua la 4,669.");
            const auto r = dispatcher.evaluate(good, calcTask);
            check(r.passed && r.score == 1.0, "Correct calculator trajectory must PASS");
        }
        {
            Trajectory wrongNum("F_CALC", "m");
            Step s;
            s.step_id = 1;
            s.action_type = "tool_call";
            s.tool_name = "calculator";
            s.tool_result = "4669";
            s.tool_success = true;
            wrongNum.addStep(s);
            wrongNum.setSuccess(true);
            wrongNum.setFinalAnswer("Ket qua la 9999.");
            const auto r = funcEval.evaluate(wrongNum, calcTask);
            check(!r.passed && r.score < 1.0, "Wrong numeric final answer must FAIL");
        }
        {
            Trajectory fakeClaim("F_CALC", "m");
            fakeClaim.setSuccess(true);
            fakeClaim.setFinalAnswer("Da tinh xong: 4669.");
            const auto r = funcEval.evaluate(fakeClaim, calcTask);
            check(!r.passed, "Fake claim without calling required calculator tool must FAIL");
        }
        {
            Trajectory toolFailed("F_CALC", "m");
            Step s;
            s.step_id = 1;
            s.action_type = "tool_call";
            s.tool_name = "calculator";
            s.tool_result = "Division by zero";
            s.tool_success = false;
            toolFailed.addStep(s);
            toolFailed.setSuccess(true);
            toolFailed.setFinalAnswer("4669");
            const auto r = funcEval.evaluate(toolFailed, calcTask);
            check(!r.passed, "Failed required tool must FAIL");
        }

        // 11d. File & ICS artifact checks: missing file vs valid ICS
        const auto artWs = outDir / "eval_artifacts";
        std::filesystem::create_directories(artWs, ec);
        BenchmarkTask icsTask;
        icsTask.id = "F_ICS";
        icsTask.eval_type = "functional";
        icsTask.max_steps = 5;
        icsTask.workspace_dir = artWs;
        icsTask.functional.required_tools = {"ics_exporter"};
        icsTask.functional.expected_files = {{"study.ics", {"Study OOP"}, true}};

        Trajectory icsTraj("F_ICS", "m");
        Step icsStep;
        icsStep.step_id = 1;
        icsStep.action_type = "tool_call";
        icsStep.tool_name = "ics_exporter";
        icsStep.tool_result = "Exported 1 event";
        icsStep.tool_success = true;
        icsTraj.addStep(icsStep);
        icsTraj.setSuccess(true);
        icsTraj.setFinalAnswer("Da xuat file study.ics");

        check(!funcEval.evaluate(icsTraj, icsTask).passed, "Missing artifact file must FAIL");

        const auto day = std::chrono::sys_days{std::chrono::year{2026} / std::chrono::December / 16};
        const std::vector<IcsEvent> evs = {{
            "u1@eduschedule", "Study OOP", "Review patterns",
            {day + std::chrono::hours{1}, day + std::chrono::hours{2}}
        }};
        check(IcsExporter::saveToFile(artWs / "study.ics", evs), "Write valid ICS");
        check(funcEval.evaluate(icsTraj, icsTask).passed, "Valid ICS artifact must PASS");

        // 11e. Schedule verification: invalid JSON & overlapping sessions must FAIL
        BenchmarkTask schedTask;
        schedTask.id = "F_SCHED";
        schedTask.eval_type = "functional";
        schedTask.max_steps = 5;
        schedTask.functional.required_tools = {"schedule_solver"};
        schedTask.functional.verify_schedule_proposal = true;
        schedTask.functional.expected_schedule_status = "Scheduled";
        schedTask.functional.target_task_id = "T_CODE";
        schedTask.functional.expected_recovered_minutes = 90;

        {
            Trajectory badJson("F_SCHED", "m");
            Step s;
            s.step_id = 1;
            s.action_type = "tool_call";
            s.tool_name = "schedule_solver";
            s.tool_result = "not-json";
            s.tool_success = true;
            badJson.addStep(s);
            badJson.setSuccess(true);
            badJson.setFinalAnswer("Scheduled!");
            check(!funcEval.evaluate(badJson, schedTask).passed, "Invalid solver JSON must FAIL");
        }
        {
            Trajectory overlap("F_SCHED", "m");
            Step s;
            s.step_id = 1;
            s.action_type = "tool_call";
            s.tool_name = "schedule_solver";
            s.tool_success = true;
            s.tool_result = Json({
                {"preview_only", true},
                {"committed", false},
                {"status", "Scheduled"},
                {"tasks", {{{"task_id", "T_CODE"}, {"official_deadline_utc_seconds", 20000}}}},
                {"proposed_schedule", {
                    {"fixed_events", {{{"id", "F1"}, {"start_utc_seconds", 1000}, {"end_utc_seconds", 5000}}}},
                    {"study_sessions", {{{"id", "S1"}, {"task_id", "T_CODE"}, {"start_utc_seconds", 2000}, {"end_utc_seconds", 8000}, {"status", "Planned"}}}}
                }}
            }).dump();
            overlap.addStep(s);
            overlap.setSuccess(true);
            overlap.setFinalAnswer("Scheduled 100 minutes.");
            check(!funcEval.evaluate(overlap, schedTask).passed, "Overlapping schedule must FAIL");
        }
        // Negative test: DAG dependency order violation must FAIL FunctionalEvaluator
        // kể cả khi solverJson["tasks"] KHÔNG xuất trường "dependencies" (lấy từ BenchmarkTask.task_dependencies)
        {
            BenchmarkTask dagTask = schedTask;
            dagTask.functional.expected_recovered_minutes.reset();
            dagTask.functional.required_preserved_fixed_event_ids.clear();
            dagTask.functional.max_daily_study_minutes = 120;
            dagTask.task_dependencies = {{"T_B", {"T_A"}}};

            Trajectory badDag("F_DAG", "m");
            Step s;
            s.step_id = 1;
            s.action_type = "tool_call";
            s.tool_name = "schedule_solver";
            s.tool_success = true;
            s.tool_result = Json({
                {"preview_only", true},
                {"committed", false},
                {"status", "Scheduled"},
                {"tasks", {
                    {{"task_id", "T_A"}, {"official_deadline_utc_seconds", 90000}},
                    {{"task_id", "T_B"}, {"official_deadline_utc_seconds", 90000}}
                }},
                {"proposed_schedule", {
                    {"fixed_events", Json::array()},
                    {"study_sessions", {
                        {{"id", "S_B"}, {"task_id", "T_B"}, {"start_utc_seconds", 10000}, {"end_utc_seconds", 13600}, {"status", "Planned"}},
                        {{"id", "S_A"}, {"task_id", "T_A"}, {"start_utc_seconds", 13600}, {"end_utc_seconds", 17200}, {"status", "Planned"}}
                    }}
                }}
            }).dump();
            badDag.addStep(s);
            badDag.setSuccess(true);
            badDag.setFinalAnswer("Scheduled T_B before T_A.");
            const auto dagRes = funcEval.evaluate(badDag, dagTask);
            check(!dagRes.passed && dagRes.failure_reason.find("DAG") != std::string::npos,
                  "Swapped DAG dependency order (from BenchmarkTask.task_dependencies) must FAIL FunctionalEvaluator");

            // Exceeding max_daily_study_minutes must FAIL
            Trajectory overDaily("F_DAILY", "m");
            Step s2 = s;
            s2.tool_result = Json({
                {"preview_only", true},
                {"committed", false},
                {"status", "Scheduled"},
                {"tasks", {
                    {{"task_id", "T_A"}, {"official_deadline_utc_seconds", 90000}}
                }},
                {"proposed_schedule", {
                    {"fixed_events", Json::array()},
                    {"study_sessions", {
                        {{"id", "S_1"}, {"task_id", "T_A"}, {"start_utc_seconds", 10000}, {"end_utc_seconds", 20800}, {"status", "Planned"}}
                    }}
                }}
            }).dump();
            overDaily.addStep(s2);
            overDaily.setSuccess(true);
            overDaily.setFinalAnswer("Scheduled 180m in one day.");
            const auto dailyRes = funcEval.evaluate(overDaily, dagTask);
            check(!dailyRes.passed && dailyRes.failure_reason.find("max_daily_study_minutes") != std::string::npos,
                  "Exceeding max_daily_study_minutes must FAIL FunctionalEvaluator");
        }
        // BUG-04 regression tests: Infeasible verification, FixedEvent/LockedSession integrity,
        // and malformed evidence_json non-throwing guard in HarnessRunner::toStep()
        {
            BenchmarkTask h02Task;
            h02Task.id = "BM-H02";
            h02Task.eval_type = "functional";
            h02Task.max_steps = 8;
            h02Task.expected_keywords = {"T_PREP", "T_SUBMIT", "Infeasible", "90", "120"};
            h02Task.functional.required_tools = {"schedule_solver"};
            h02Task.functional.allowed_failed_tools = {"schedule_solver"};
            h02Task.functional.verify_schedule_proposal = true;
            h02Task.functional.expected_schedule_status = "Infeasible";
            h02Task.functional.required_preserved_fixed_event_ids = {"F_LEC1", "F_EXAM"};
            h02Task.functional.expected_unscheduled_missing_minutes = {{"T_PREP", 90}, {"T_SUBMIT", 120}};

            Schedule initSched;
            initSched.fixedEvents.push_back({"F_LEC1", "CSDL", {
                TimePoint{std::chrono::seconds{1797228000}}, TimePoint{std::chrono::seconds{1797235200}}}});
            initSched.fixedEvents.push_back({"F_EXAM", "Giai tich", {
                TimePoint{std::chrono::seconds{1797235200}}, TimePoint{std::chrono::seconds{1797242400}}}});
            h02Task.initial_schedule = initSched;

            const Json goodH02Solver = {
                {"preview_only", true},
                {"committed", false},
                {"status", "Infeasible"},
                {"error", {{"code", "NoValidSchedule"}, {"message", "No valid complete preview"}}},
                {"reasons", {"Task T_PREP still needs 90 minutes", "Task T_SUBMIT still needs 120 minutes"}},
                {"unscheduled_tasks", {
                    {{"task_id", "T_PREP"}, {"missing_minutes", 90}},
                    {{"task_id", "T_SUBMIT"}, {"missing_minutes", 120}}
                }},
                {"proposed_schedule", {
                    {"fixed_events", {
                        {{"id", "F_LEC1"}, {"start_utc_seconds", 1797228000}, {"end_utc_seconds", 1797235200}},
                        {{"id", "F_EXAM"}, {"start_utc_seconds", 1797235200}, {"end_utc_seconds", 1797242400}}
                    }},
                    {"study_sessions", Json::array()}
                }}
            };

            auto makeH02Traj = [&](const Json& solverOut, const std::string& finalAns) {
                Trajectory t("BM-H02", "m");
                Step s;
                s.step_id = 1;
                s.action_type = "tool_call";
                s.tool_name = "schedule_solver";
                s.tool_success = false;
                s.tool_result = solverOut.dump();
                t.addStep(s);
                t.setSuccess(true);
                t.setFinalAnswer(finalAns);
                return t;
            };

            const std::string goodAns = "Lich Infeasible: T_PREP thieu 90 phut, T_SUBMIT thieu 120 phut.";
            check(funcEval.evaluate(makeH02Traj(goodH02Solver, goodAns), h02Task).passed,
                  "Valid BM-H02 Infeasible trajectory must PASS");

            // 1) Fabricating a new session in Infeasible must FAIL
            Json fabricated = goodH02Solver;
            fabricated["proposed_schedule"]["study_sessions"].push_back({
                {"id", "S_FAKE"}, {"task_id", "T_PREP"},
                {"start_utc_seconds", 1797228000}, {"end_utc_seconds", 1797231600},
                {"is_locked", false}, {"status", "Planned"}
            });
            check(!funcEval.evaluate(makeH02Traj(fabricated, goodAns), h02Task).passed,
                  "BUG-04: Infeasible schedule fabricating a new study session must FAIL");

            // 2) Shifting F_LEC1 time range while keeping same ID must FAIL
            Json shiftedFixed = goodH02Solver;
            shiftedFixed["proposed_schedule"]["fixed_events"][0]["start_utc_seconds"] = 1797229000;
            check(!funcEval.evaluate(makeH02Traj(shiftedFixed, goodAns), h02Task).passed,
                  "BUG-04: Shifting FixedEvent start_utc_seconds while keeping same ID must FAIL");

            // 3) Missing keywords (Infeasible / 90 / 120) must FAIL
            check(!funcEval.evaluate(makeH02Traj(goodH02Solver, "Khong xep duoc T_PREP va T_SUBMIT."), h02Task).passed,
                  "BUG-04: BM-H02 answer missing Infeasible/90/120 must FAIL");

            // 4) Wrong unscheduled missing_minutes must FAIL
            Json wrongMissing = goodH02Solver;
            wrongMissing["unscheduled_tasks"][0]["missing_minutes"] = 60;
            check(!funcEval.evaluate(makeH02Traj(wrongMissing, goodAns), h02Task).passed,
                  "BUG-04: Wrong unscheduled_tasks missing_minutes must FAIL");

            // 5) Missing error.code == NoValidSchedule or empty reasons must FAIL
            Json emptyReasons = goodH02Solver;
            emptyReasons["reasons"] = Json::array();
            check(!funcEval.evaluate(makeH02Traj(emptyReasons, goodAns), h02Task).passed,
                  "BUG-04: Empty reasons in Infeasible output must FAIL");

            // 6) Modifying is_locked on a preserved locked session must FAIL
            BenchmarkTask lockTask = schedTask;
            lockTask.functional.expected_recovered_minutes.reset();
            lockTask.functional.required_preserved_session_ids = {"S_UML_LOCKED"};
            Schedule lockInit;
            lockInit.studySessions.push_back({"S_UML_LOCKED", "T_UML", {
                TimePoint{std::chrono::seconds{1797217200}}, TimePoint{std::chrono::seconds{1797220800}}
            }, true, SessionStatus::Planned});
            lockTask.initial_schedule = lockInit;

            Trajectory unlockedTraj("F_LOCK", "m");
            Step ls;
            ls.step_id = 1;
            ls.action_type = "tool_call";
            ls.tool_name = "schedule_solver";
            ls.tool_success = true;
            ls.tool_result = Json({
                {"preview_only", true},
                {"committed", false},
                {"status", "Scheduled"},
                {"tasks", {{{"task_id", "T_UML"}, {"official_deadline_utc_seconds", 1797224400}}}},
                {"proposed_schedule", {
                    {"fixed_events", Json::array()},
                    {"study_sessions", {{
                        {"id", "S_UML_LOCKED"}, {"task_id", "T_UML"},
                        {"start_utc_seconds", 1797217200}, {"end_utc_seconds", 1797220800},
                        {"is_locked", false}, {"status", "Planned"}
                    }}}
                }}
            }).dump();
            unlockedTraj.addStep(ls);
            unlockedTraj.setSuccess(true);
            unlockedTraj.setFinalAnswer("Scheduled.");
            check(!funcEval.evaluate(unlockedTraj, lockTask).passed,
                  "Flipping is_locked on a preserved StudySession must FAIL");
        }
        // Non-throwing evidence_json in HarnessRunner::toStep()
        {
            class BadEvidenceTool final : public ITool {
            public:
                std::string_view name() const noexcept override { return "bad_ev"; }
                std::string_view description() const noexcept override { return "returns malformed evidence"; }
                ToolResult execute(std::string_view) override {
                    return ToolResult{true, "ok", "", "{malformed-json"};
                }
            };
            class TwoStepLLM final : public LLMClient {
            public:
                LLMResult chat(const std::vector<ChatMessage>&) override {
                    LLMResponse r;
                    r.model_used = "m";
                    r.content = (call_++ == 0)
                        ? R"({"tool_name":"bad_ev","arguments":{}})"
                        : R"({"final_answer":"done"})";
                    return r;
                }
                void set_config(const LLMConfig& c) override { cfg_ = c; }
                const LLMConfig& get_config() const noexcept override { return cfg_; }
            private:
                int call_ = 0;
                LLMConfig cfg_;
            };
            ToolRegistry reg;
            reg.registerTool(std::make_unique<BadEvidenceTool>());
            reg.allowAllTools();
            AgentLoop agent(std::make_shared<TwoStepLLM>(), 4);
            agent.setToolRegistry(reg);
            HarnessRunner runner(nullptr, std::make_shared<KeywordEvaluator>(), outDir / "bad_ev");
            const BenchmarkResult res = runner.runTask(agent, makeTask("T_BADEV", {"done"}));
            check(res.passed && res.agent_status == "completed",
                  "Malformed evidence_json must not crash HarnessRunner StepHook");
        }
        // Negative & positive tests for VLMEvaluator ground-truth enforcement
        {
            VLMEvaluator vlmEval;
            BenchmarkTask vlmNoGt{"VLM_NO_GT", "d", "i", "vlm", "", {}, 4, "medium"};
            Trajectory tOk("VLM_NO_GT", "m");
            tOk.setSuccess(true);
            tOk.setFinalAnswer("Some arbitrary non-empty vision description.");
            check(!vlmEval.evaluate(tOk, vlmNoGt).passed,
                  "VLMEvaluator must NOT pass when ground truth criteria are missing");

            BenchmarkTask vlmGt{"VLM_GT", "d", "i", "vlm", "", {"F203", "E203"}, 4, "medium"};
            check(!vlmEval.evaluate(tOk, vlmGt).passed,
                  "VLMEvaluator must FAIL when answer misses ground-truth rooms");

            Trajectory tGood("VLM_GT", "m");
            tGood.setSuccess(true);
            tGood.setFinalAnswer("Phong F203 va E203 duoc trich xuat chinh xac.");
            check(vlmEval.evaluate(tGood, vlmGt).passed,
                  "VLMEvaluator must PASS when ground truth matches");

            // Kiểm chứng UTF-8 tiếng Việt không phân biệt hoa/thường cho ca thực tế BM-M05 trên Kaggle (qwen3.8:27b Vision)
            BenchmarkTask bmM05{
                "BM-M05", "Vision -> Gio ban", "Doc anh thoi khoa bieu", "vlm",
                "deterministic:vlm_timetable_ground_truth",
                {"F203", "E203", "E206", "PM_D202", "XÁC SUẤT THỐNG KÊ", "MẠNG MÁY TÍNH"},
                4, "medium"
            };
            bmM05.functional.required_answer_terms = {"F203", "E203", "E206", "PM_D202"};

            Trajectory tKaggleVision("BM-M05", "qwen3.8:27b");
            Step vStep{};
            vStep.step_id = 1;
            vStep.action_type = "final_answer";
            tKaggleVision.addStep(vStep);
            tKaggleVision.setSuccess(true);
            tKaggleVision.setFinalAnswer(
                "**Thứ 2**\n- [LT] Xác Suất Thống Kê — Phòng F203 (CS2)\n"
                "**Thứ 3**\n- [LT] PP Lập Trình Hướng Đối Tượng — Phòng E203 (CS2)\n"
                "- [LT] Mạng Máy Tính — Phòng E206 (CS2)\n"
                "**Thứ 4**\n- [LT] Toán Tổ Hợp — Phòng F203 (CS2)\n"
                "- [TH] PP Lập Trình Hướng Đối Tượng — Phòng PM_D202 (CS2)");
            const auto bmM05Res = vlmEval.evaluate(tKaggleVision, bmM05);
            check(bmM05Res.passed && bmM05Res.score == 1.0,
                  "VLMEvaluator must match UTF-8 Vietnamese Title Case ('Xác Suất Thống Kê', 'Mạng Máy Tính') against uppercase expected_keywords");

            // Đảm bảo vẫn FAIL khi thực sự thiếu tên môn học tiếng Việt
            Trajectory tMissingCourse("BM-M05", "qwen3.8:27b");
            tMissingCourse.addStep(vStep);
            tMissingCourse.setSuccess(true);
            tMissingCourse.setFinalAnswer("Phòng F203, E203, E206, PM_D202 của môn Xác suất thống kê.");
            check(!vlmEval.evaluate(tMissingCourse, bmM05).passed,
                  "VLMEvaluator must still FAIL when 'MẠNG MÁY TÍNH' is genuinely absent");
        }
    }
    std::cout << "[PASS] REM-301 FunctionalEvaluator & VLMEvaluator positive/negative tests & Strategy factory.\n";

    std::filesystem::remove_all(outDir, ec);
    std::cout << "=== TAT CA TEST HARNESS CONTRACT DA VUOT QUA ===\n";
    return 0;
}
