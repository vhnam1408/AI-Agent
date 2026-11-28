// Runner benchmark offline: nạp tasks.json, chạy từng ca với FakeLLM và Tool giả,
// rồi xuất trajectory_<task_id>.json và eval_summary.json. Không cần Ollama.
#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "harness/harness_runner.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

using namespace edu_schedule;
using Json = nlohmann::json;

namespace {

constexpr std::string_view kModelName = "fake-offline";

// LLM giả phát lần lượt các câu trả lời trong fake_script của task.
// total_tokens để 0 vì dữ liệu giả không phải số liệu của API thật.
class ScriptedLLM final : public LLMClient {
public:
    explicit ScriptedLLM(std::vector<std::string> script) : script_(std::move(script)) {}

    LLMResult chat(const std::vector<ChatMessage>&) override {
        if (next_ >= script_.size()) {
            return make_error(LLMErrorType::InvalidRequest, "fake_script het cau tra loi");
        }
        LLMResponse response;
        response.content = script_[next_++];
        response.model_used = std::string(kModelName);
        return response;
    }
    void set_config(const LLMConfig& config) override { config_ = config; }
    const LLMConfig& get_config() const noexcept override { return config_; }

private:
    std::vector<std::string> script_;
    std::size_t next_ = 0;
    LLMConfig config_;
};

// Tool giả: chỉ biết task T1, các id khác trả lỗi để kiểm tra đường phục hồi.
class FakeLookupTool final : public ITool {
public:
    std::string_view name() const noexcept override { return "lookup"; }
    std::string_view description() const noexcept override {
        return "Fake lookup. Arguments: {\"id\":\"T1\"}.";
    }
    ToolResult execute(std::string_view input) override {
        const auto request = Json::parse(input, nullptr, false);
        if (!request.is_object() || !request.contains("id") || !request["id"].is_string()) {
            return {false, "Expected {\"id\":\"...\"}"};
        }
        if (request["id"] == "T1") return {true, "Thong tin T1"};
        return {false, "Task not found"};
    }
};

// Agent sở hữu Registry của chính nó, nên Registry sống suốt lượt run().
class OfflineAgent final : public AgentLoop {
public:
    OfflineAgent(std::shared_ptr<LLMClient> llm, int maxSteps)
        : AgentLoop(std::move(llm), maxSteps) {
        registry_.registerTool(std::make_unique<FakeLookupTool>());
        registry_.allowTool("lookup");
        setToolRegistry(registry_);
    }

private:
    ToolRegistry registry_;
};

struct LoadedTask {
    BenchmarkTask task;
    std::vector<std::string> fakeScript;
};

std::string requireString(const Json& item, const char* key, const std::string& where) {
    if (!item.contains(key) || !item[key].is_string() || item[key].get<std::string>().empty()) {
        throw std::runtime_error(where + ": thieu hoac rong truong '" + key + "'");
    }
    return item[key].get<std::string>();
}

// Kiểm tra schema nghiêm ngặt để BM-01..10 sai định dạng bị báo ngay khi nạp.
std::vector<LoadedTask> loadTasks(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Khong mo duoc file task: " + path.string());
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
        if (task.eval_type == "keyword" && task.expected_keywords.empty()) {
            throw std::runtime_error(where + ": eval_type keyword can expected_keywords");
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

void printUsage() {
    std::cout << "run_eval [--tasks benchmark/tasks.json] [--output output/benchmark]\n"
                 "Chay benchmark offline bang FakeLLM; moi task can truong fake_script.\n"
                 "Exit code: 0 tat ca dat, 2 co ca truot, 1 loi dau vao.\n";
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        std::filesystem::path tasksPath = "benchmark/tasks.json";
        std::filesystem::path outputDir = "output/benchmark";
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            if (option == "--help") {
                printUsage();
                return 0;
            }
            if (i + 1 >= argc) throw std::invalid_argument("Thieu gia tri cho " + option);
            const std::string value = argv[++i];
            if (option == "--tasks") tasksPath = value;
            else if (option == "--output") outputDir = value;
            else throw std::invalid_argument("Tham so khong hop le: " + option);
        }

        const auto loaded = loadTasks(tasksPath);
        std::vector<BenchmarkTask> tasks;
        std::unordered_map<std::string, std::vector<std::string>> scripts;
        for (const auto& entry : loaded) {
            if (entry.fakeScript.empty()) {
                throw std::runtime_error("Task " + entry.task.id + " thieu fake_script cho che do offline");
            }
            if (entry.task.eval_type != "keyword") {
                std::cerr << "Luu y: task " << entry.task.id << " co eval_type '" << entry.task.eval_type
                          << "' nhung runner offline dung KeywordEvaluator.\n";
            }
            scripts[entry.task.id] = entry.fakeScript;
            tasks.push_back(entry.task);
        }

        HarnessRunner runner(nullptr, std::make_shared<KeywordEvaluator>(), outputDir);
        const auto factory = [&scripts](const BenchmarkTask& task) {
            return std::make_unique<OfflineAgent>(
                std::make_shared<ScriptedLLM>(scripts.at(task.id)), task.max_steps);
        };
        const BatchSummary summary = runner.runBatch(factory, tasks, kModelName);

        for (const auto& r : summary.results) {
            std::cout << (r.passed ? "[PASS] " : "[FAIL] ") << r.task_id << " status=" << r.agent_status
                      << " steps=" << r.trajectory.stepCount() << " score=" << r.evaluation.score;
            if (!r.passed) std::cout << " reason=" << r.evaluation.failure_reason;
            std::cout << '\n';
        }
        std::cout << "Passed " << summary.passed_tasks << "/" << summary.total_tasks
                  << " (" << summary.success_rate << "%)\n";

        const auto summaryPath = outputDir / "eval_summary.json";
        if (!HarnessRunner::saveSummary(summary, kModelName, summaryPath)) {
            throw std::runtime_error("Khong ghi duoc " + summaryPath.string());
        }
        std::cout << "Da ghi " << summaryPath.string() << '\n';
        return summary.passed_tasks == summary.total_tasks ? 0 : 2;
    } catch (const std::exception& error) {
        std::cerr << "Loi run_eval: " << error.what() << '\n';
        return 1;
    }
}
