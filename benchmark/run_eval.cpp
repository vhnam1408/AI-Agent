// Batch CLI đánh giá benchmark: nạp tasks.json, chạy từng ca qua HarnessRunner,
// in tiến độ trực tiếp và xuất trajectory_<task_id>.json cùng eval_summary.json.
#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "harness/harness_runner.h"

#include <cstdlib>
#include <expected>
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

constexpr int kExitOk = 0;
constexpr int kExitInputError = 1;
constexpr int kExitTaskFailed = 2;
constexpr int kExitWriteError = 3;

struct CliOptions {
    std::filesystem::path tasksPath = "benchmark/tasks.json";
    std::filesystem::path outputDir = "output/benchmark";
    std::string mode = "offline";
    std::string model = "fake-offline";
    std::string url = "http://localhost:11434";
    bool showHelp = false;
};

// LLM giả phát lần lượt các câu trả lời trong fake_script của task.
// total_tokens để 0 vì dữ liệu giả không phải số liệu của API thật.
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

// Kiểm tra khả năng ghi thư mục output trước khi chạy batch để báo lỗi sớm (mã thoát 3).
std::expected<void, std::string> verifyOutputWritable(const std::filesystem::path& outputDir) {
    if (outputDir.empty()) {
        return std::unexpected("Duong dan --output khong duoc rong");
    }
    std::error_code ec;
    if (std::filesystem::exists(outputDir, ec) && !std::filesystem::is_directory(outputDir, ec)) {
        return std::unexpected("Duong dan --output khong phai thu muc: " + outputDir.string());
    }
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        return std::unexpected("Khong tao duoc thu muc output '" + outputDir.string()
                               + "': " + ec.message());
    }
    const auto probe = outputDir / ".run_eval_write_probe.tmp";
    std::ofstream out(probe, std::ios::binary);
    if (!out.is_open()) {
        return std::unexpected("Thu muc output khong co quyen ghi: " + outputDir.string());
    }
    out << "ok";
    out.flush();
    const bool ok = out.good();
    out.close();
    std::filesystem::remove(probe, ec);
    if (!ok) {
        return std::unexpected("Ghi thu vao thu muc output that bai: " + outputDir.string());
    }
    return {};
}

CliOptions parseArgs(int argc, char* argv[]) {
    CliOptions opts;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--help") {
            opts.showHelp = true;
            return opts;
        }
        if (i + 1 >= argc) throw std::invalid_argument("Thieu gia tri cho " + option);
        const std::string value = argv[++i];
        if (option == "--tasks") opts.tasksPath = value;
        else if (option == "--output") opts.outputDir = value;
        else if (option == "--mode") opts.mode = value;
        else if (option == "--model") opts.model = value;
        else if (option == "--url") opts.url = value;
        else throw std::invalid_argument("Tham so khong hop le: " + option);
    }
    if (opts.mode != "offline" && opts.mode != "ollama") {
        throw std::invalid_argument("--mode chi nhan 'offline' hoac 'ollama': " + opts.mode);
    }
    if (opts.model.empty()) throw std::invalid_argument("--model khong duoc rong");
    if (opts.url.empty()) throw std::invalid_argument("--url khong duoc rong");
    return opts;
}

void printUsage() {
    std::cout << "run_eval [--tasks benchmark/tasks.json] [--output output/benchmark]\n"
                 "         [--mode offline|ollama] [--model fake-offline]\n"
                 "         [--url http://localhost:11434] [--help]\n"
                 "Chay danh sach benchmark va xuat trajectory_<id>.json + eval_summary.json.\n"
                 "Exit code: 0 dat het, 1 loi dau vao/che do chua ho tro, 2 co ca truot, 3 loi ghi file.\n";
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        const CliOptions opts = parseArgs(argc, argv);
        if (opts.showHelp) {
            printUsage();
            return kExitOk;
        }

        if (opts.mode == "ollama") {
            std::cerr << "Loi run_eval: che do --mode ollama (model=" << opts.model
                      << ", url=" << opts.url
                      << ") chua duoc kich hoat vi chua co bo ToolRegistry tool that dung chung.\n";
            return kExitInputError;
        }

        const auto loaded = loadTasks(opts.tasksPath);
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

        if (const auto writable = verifyOutputWritable(opts.outputDir); !writable) {
            std::cerr << "Loi ghi file: " << writable.error() << '\n';
            return kExitWriteError;
        }

        HarnessRunner runner(nullptr, std::make_shared<KeywordEvaluator>(), opts.outputDir);
        const auto factory = [&scripts, &opts](const BenchmarkTask& task) {
            return std::make_unique<OfflineAgent>(
                std::make_shared<ScriptedLLM>(scripts.at(task.id), opts.model), task.max_steps);
        };

        const auto onTaskDone = [](std::size_t index, std::size_t total, const BenchmarkResult& r) {
            std::cout << "[" << index << "/" << total << "] "
                      << (r.passed ? "[PASS] " : "[FAIL] ") << r.task_id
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

        const BatchSummary summary = runner.runBatch(factory, tasks, opts.model, onTaskDone);
        std::cout << "Passed " << summary.passed_tasks << "/" << summary.total_tasks
                  << " (" << summary.success_rate << "%)\n";

        const auto summaryPath = opts.outputDir / "eval_summary.json";
        if (const auto saved = HarnessRunner::saveSummary(summary, opts.model, summaryPath); !saved) {
            std::cerr << "Loi ghi file: " << saved.error() << '\n';
            return kExitWriteError;
        }
        std::cout << "Da ghi " << summaryPath.string() << '\n';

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
