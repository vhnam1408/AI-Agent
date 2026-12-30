#pragma once

#include "environment.h"
#include "evaluator.h"
#include "trajectory.h"
#include "agent/agent_loop.h"

#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edu_schedule {

// Kết quả đánh giá của một bài kiểm thử đơn lẻ.
struct BenchmarkResult {
    std::string task_id;
    std::string difficulty;
    std::string agent_status;   // to_string(AgentStatus), hoặc "aborted" nếu run() ném exception
    Trajectory trajectory;
    EvaluationResult evaluation;
    bool passed = false;
    bool trajectory_saved = false;
    std::string trajectory_error; // Rỗng nếu lưu trajectory thành công
    long long duration_ms = 0;
};

// Báo cáo tổng hợp sau khi chạy cả tập benchmark.
struct BatchSummary {
    int total_tasks = 0;
    int passed_tasks = 0;
    double success_rate = 0.0;       // phần trăm, 0 khi không có task
    long long average_latency_ms = 0;
    std::vector<BenchmarkResult> results;

    // Token chỉ được cộng từ các bước API có trả số; null nếu không có bước nào.
    [[nodiscard]] nlohmann::json toJson(std::string_view modelName) const {
        std::optional<int> tokens;
        nlohmann::json items = nlohmann::json::array();
        for (const auto& r : results) {
            if (const auto t = r.trajectory.totalTokens()) tokens = tokens.value_or(0) + *t;
            items.push_back({
                {"task_id", r.task_id},
                {"difficulty", r.difficulty},
                {"passed", r.passed},
                {"score", r.evaluation.score},
                {"status", r.agent_status},
                {"steps", r.trajectory.stepCount()},
                {"duration_ms", r.duration_ms},
                {"total_tokens", tokens_json(r.trajectory.totalTokens())},
                {"feedback", r.evaluation.feedback},
                {"failure_reason", r.evaluation.failure_reason},
                {"trajectory_saved", r.trajectory_saved},
                {"trajectory_error", r.trajectory_error}
            });
        }
        return {
            {"model", modelName},
            {"total_tasks", total_tasks},
            {"passed_tasks", passed_tasks},
            {"success_rate", success_rate},
            {"average_latency_ms", average_latency_ms},
            {"total_tokens", tokens_json(tokens)},
            {"results", std::move(items)}
        };
    }

private:
    static nlohmann::json tokens_json(std::optional<int> value) {
        return value ? nlohmann::json(*value) : nlohmann::json(nullptr);
    }
};

// Điều phối chu trình đánh giá. Harness chỉ quan sát Agent qua StepHook;
// AgentLoop không biết Harness tồn tại.
class HarnessRunner {
public:
    // Tạo một Agent mới cho mỗi task để lịch sử và hook không dính giữa các ca.
    using AgentFactory = std::function<std::unique_ptr<AgentLoop>(const BenchmarkTask&)>;

    // Callback tùy chọn báo tiến độ ngay sau khi mỗi ca trong batch hoàn tất.
    using ProgressCallback = std::function<void(std::size_t index, std::size_t total,
                                                const BenchmarkResult& result)>;

    HarnessRunner(
        std::shared_ptr<IEnvironment> environment,
        std::shared_ptr<IEvaluator> evaluator,
        std::filesystem::path outputDirectory = "output/trajectories"
    ) : environment_(std::move(environment)),
        evaluator_(std::move(evaluator)),
        outputDirectory_(std::move(outputDirectory)) {
        if (!environment_) {
            environment_ = std::make_shared<NativeEnvironment>();
        }
        if (!evaluator_) {
            evaluator_ = std::make_shared<KeywordEvaluator>();
        }
    }

    // Chạy và chấm một task: setup, gắn hook, chạy Agent, chấm điểm, teardown, lưu trajectory.
    // Exception từ agent.run() hoặc hook được ghi nhận thành kết quả trượt, không ném tiếp.
    BenchmarkResult runTask(AgentLoop& agent, const BenchmarkTask& task,
                            std::string_view modelName = "default_model") {
        BenchmarkResult result;
        result.task_id = task.id;
        result.difficulty = task.difficulty;

        Trajectory trajectory(task.id, std::string(modelName));

        agent.setStepHook([&trajectory](const StepEvent& event) {
            trajectory.addStep(toStep(event));
        });

        // Hook giữ reference tới trajectory cục bộ nên phải gỡ cả khi có exception.
        struct HookReset {
            AgentLoop& agent;
            ~HookReset() { agent.setStepHook({}); }
        } hookReset{agent};

        // Teardown chạy cả khi agent.run() ném exception.
        struct TeardownGuard {
            IEnvironment& environment;
            explicit TeardownGuard(IEnvironment& env) : environment(env) {}
            ~TeardownGuard() {
                try { environment.teardown(); } catch (...) {}
            }
        };
        // Keep artifacts available through evaluation, including on exception paths.
        std::optional<TeardownGuard> teardown;

        const auto startTime = std::chrono::steady_clock::now();
        std::string finalAnswer;
        std::string abortReason;
        bool agentSucceeded = false;

        try {
            environment_->setup();
            teardown.emplace(*environment_);
            finalAnswer = agent.run(task.instruction);
            agentSucceeded = agent.lastResult().success();
            result.agent_status = std::string(to_string(agent.lastResult().status));
        } catch (const std::exception& error) {
            abortReason = error.what();
        } catch (...) {
            abortReason = "unknown exception";
        }

        const bool aborted = !abortReason.empty();
        if (aborted) {
            result.agent_status = "aborted";
        }

        const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime).count();

        trajectory.setTotalTimeMs(duration);
        trajectory.setFinalAnswer(finalAnswer);
        trajectory.setSuccess(agentSucceeded);
        trajectory.setStopReason(result.agent_status);
        if (aborted) {
            trajectory.setErrorClassification("exception");
            trajectory.setErrorMessage("Agent aborted by exception: " + abortReason);
        } else if (!agentSucceeded) {
            trajectory.setErrorClassification(result.agent_status);
            trajectory.setErrorMessage(finalAnswer);
        } else {
            trajectory.setErrorClassification("none");
        }

        // Run bị ngắt giữa chừng thì không có đáp án đáng tin để chấm.
        EvaluationResult evalResult = aborted
            ? EvaluationResult{false, 0.0, "Agent bị ngắt bởi exception.", abortReason}
            : evaluator_->evaluate(trajectory, task);
        teardown.reset();

        const auto saveResult =
            trajectory.saveToFile(outputDirectory_ / ("trajectory_" + task.id + ".json"));
        result.trajectory_saved = saveResult.has_value();
        if (!saveResult) {
            result.trajectory_error = saveResult.error();
        }
        result.trajectory = std::move(trajectory);
        result.evaluation = std::move(evalResult);
        result.passed = result.evaluation.passed;
        result.duration_ms = duration;
        return result;
    }

    // Chạy cả tập task trên một Agent dùng chung.
    BatchSummary runBatch(AgentLoop& agent, const std::vector<BenchmarkTask>& tasks,
                          std::string_view modelName = "default_model",
                          const ProgressCallback& onTaskDone = {}) {
        BatchSummary summary;
        long long totalLatency = 0;
        const std::size_t total = tasks.size();
        for (std::size_t i = 0; i < total; ++i) {
            BenchmarkResult res = runTask(agent, tasks[i], modelName);
            if (onTaskDone) onTaskDone(i + 1, total, res);
            addResult(summary, std::move(res), totalLatency);
        }
        return finalize(std::move(summary), totalLatency);
    }

    // Chạy cả tập task, mỗi task dùng Agent riêng do factory tạo.
    BatchSummary runBatch(const AgentFactory& factory, const std::vector<BenchmarkTask>& tasks,
                          std::string_view modelName = "default_model",
                          const ProgressCallback& onTaskDone = {}) {
        BatchSummary summary;
        long long totalLatency = 0;
        const std::size_t total = tasks.size();
        for (std::size_t i = 0; i < total; ++i) {
            const auto agent = factory(tasks[i]);
            BenchmarkResult res = runTask(*agent, tasks[i], modelName);
            if (onTaskDone) onTaskDone(i + 1, total, res);
            addResult(summary, std::move(res), totalLatency);
        }
        return finalize(std::move(summary), totalLatency);
    }

    // Ghi eval_summary.json; trả chuỗi lỗi kèm đường dẫn nếu thất bại.
    [[nodiscard]] static std::expected<void, std::string> saveSummary(
        const BatchSummary& summary, std::string_view modelName,
        const std::filesystem::path& filePath) {
        if (filePath.empty()) {
            return std::unexpected("Khong the luu eval_summary: duong dan file rong");
        }
        try {
            if (filePath.has_parent_path()) {
                std::error_code ec;
                std::filesystem::create_directories(filePath.parent_path(), ec);
                if (ec) {
                    return std::unexpected("Khong tao duoc thu muc '"
                                           + filePath.parent_path().string() + "': " + ec.message());
                }
            }
            std::ofstream out(filePath, std::ios::binary);
            if (!out.is_open()) {
                return std::unexpected("Khong mo duoc file summary de ghi: " + filePath.string());
            }
            out << summary.toJson(modelName).dump(2) << '\n';
            out.flush();
            if (!out.good()) {
                return std::unexpected("Ghi du lieu summary that bai: " + filePath.string());
            }
            out.close();
            if (out.fail()) {
                return std::unexpected("Dong file summary that bai: " + filePath.string());
            }
            return {};
        } catch (const std::exception& error) {
            return std::unexpected("Loi khi luu eval_summary '" + filePath.string()
                                   + "': " + error.what());
        } catch (...) {
            return std::unexpected("Loi khong xac dinh khi luu eval_summary: " + filePath.string());
        }
    }

private:
    // Một bước của Agent thành một Step trong Trajectory.
    static Step toStep(const StepEvent& event) {
        Step step;
        step.tool_success = false; // Only an actual ToolResult can establish success.
        step.step_id = event.step_index;
        step.thought = event.thought;
        step.latency_ms = event.duration_ms;
        step.loop_warning = event.is_loop_warning;
        step.error_message = event.error_message;
        if (event.terminal_status) {
            step.terminal_status = std::string(to_string(*event.terminal_status));
        }

        if (event.decision) {
            if (const auto* call = std::get_if<ToolCallAction>(&*event.decision)) {
                step.action_type = "tool_call";
                step.tool_name = call->tool_name;
                step.tool_args = call->arguments;
                if (step.thought.empty() || step.thought == "Goi cong cu") {
                    step.thought = "Decision summary: invoke tool '" + call->tool_name
                        + "' at step " + std::to_string(event.step_index);
                    if (event.is_loop_warning) {
                        step.thought += " (loop warning)";
                    }
                    if (event.terminal_status == AgentStatus::LoopDetected) {
                        step.thought += " (stopped by loop detector)";
                    }
                }
            } else if (const auto* answer = std::get_if<FinalAnswerAction>(&*event.decision)) {
                step.action_type = "final_answer";
                step.tool_args = answer->answer;
                if (step.thought.empty() || step.thought == "Dua ra dap an") {
                    step.thought = "Decision summary: return final answer at step "
                        + std::to_string(event.step_index);
                }
            }
        } else if (step.thought.empty() && event.terminal_status) {
            step.thought = "Decision summary: stopped ("
                + std::string(to_string(*event.terminal_status)) + ")";
        }

        if (event.tool_result) {
            step.tool_result = event.tool_result->message;
            step.tool_success = event.tool_result->success;
            if (!event.tool_result->evidence_json.empty()) {
                auto parsedEvidence = nlohmann::json::parse(
                    event.tool_result->evidence_json, nullptr, false);
                if (!parsedEvidence.is_discarded()) {
                    step.evidence = std::move(parsedEvidence);
                }
            }
            if (step.tool_name == "conflict_checker" && step.tool_success &&
                !event.tool_result->checked_schedule_json.empty()) {
                auto parsedSchedule = nlohmann::json::parse(
                    event.tool_result->checked_schedule_json, nullptr, false);
                if (!parsedSchedule.is_discarded()) {
                    step.checked_schedule = std::move(parsedSchedule);
                }
            }
        }

        // total_tokens bằng 0 nghĩa là API không trả số liệu, nên để rỗng.
        if (event.model_response && event.model_response->total_tokens > 0) {
            step.tokens_used = event.model_response->total_tokens;
        }
        return step;
    }

    static void addResult(BatchSummary& summary, BenchmarkResult&& result, long long& totalLatency) {
        if (result.passed) ++summary.passed_tasks;
        totalLatency += result.duration_ms;
        summary.results.push_back(std::move(result));
    }

    static BatchSummary finalize(BatchSummary summary, long long totalLatency) {
        summary.total_tasks = static_cast<int>(summary.results.size());
        if (summary.total_tasks > 0) {
            summary.success_rate = static_cast<double>(summary.passed_tasks)
                                 / static_cast<double>(summary.total_tasks) * 100.0;
            summary.average_latency_ms = totalLatency / summary.total_tasks;
        }
        return summary;
    }

    std::shared_ptr<IEnvironment> environment_;
    std::shared_ptr<IEvaluator> evaluator_;
    std::filesystem::path outputDirectory_;
};

} // namespace edu_schedule

