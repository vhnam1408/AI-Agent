#include "agent/SkillLoader.h"
#include "agent/Tool.h"
#include "agent/ToolRegistry.h"
#include "agent/agent_loop.h"
#include "client/llm_client.h"
#include "models/Task.h"
#include "models/TaskRepository.h"
#include "tools/TaskLookupTool.h"
#include "tools/file_tool.h"
#include "tools/task_decomposer.h"
#include "tools/task_management_tool.h"

#include <nlohmann/json.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

using namespace edu_schedule;
using json = nlohmann::json;

// 1. Kiểm tra tính năng SkillLoader và bảo mật Path Traversal
void testSkillLoader() {
    std::cout << "[Test 1] SkillLoader: Loading markdown skills & Path Traversal protection...\n";

    const std::filesystem::path skillDir = "skills";
    SkillLoader loader(skillDir);

    // 1.1 Tải skill hợp lệ
    auto decompSkill = loader.load("task_decomposition.md");
    assert(decompSkill.has_value());
    assert(decompSkill->name == "task_decomposition.md");
    assert(!decompSkill->content.empty());
    assert(decompSkill->content.find("Task Decomposition") != std::string::npos);

    auto deadlineSkill = loader.load("deadline_extraction.md");
    assert(deadlineSkill.has_value());
    assert(deadlineSkill->content.find("Deadline & Course Extraction") != std::string::npos);

    auto recoverySkill = loader.load("adaptive_recovery.md");
    assert(recoverySkill.has_value());
    assert(recoverySkill->content.find("Adaptive Schedule Recovery") != std::string::npos);

    auto habitsSkill = loader.load("study_habits_optimization.md");
    assert(habitsSkill.has_value());
    assert(habitsSkill->content.find("Study Habits & Cognitive Load") != std::string::npos);

    // 1.2 Kiểm tra loadAll() quét đủ ít nhất 4 skills
    auto allSkills = loader.loadAll();
    assert(allSkills.size() >= 4);
    assert(allSkills.contains("task_decomposition.md"));
    assert(allSkills.contains("deadline_extraction.md"));
    assert(allSkills.contains("adaptive_recovery.md"));
    assert(allSkills.contains("study_habits_optimization.md"));

    // 1.3 Kiểm tra an toàn: Chặn Path Traversal
    assert(!loader.load("../CMakeLists.txt").has_value());
    assert(!loader.load("../../secret.md").has_value());
    assert(!loader.load("..\\secret.md").has_value());
    assert(!loader.load("/etc/passwd").has_value());
    assert(!loader.load("non_existent.md").has_value());
    assert(!loader.load("CMakeLists.txt").has_value()); // Không phải đuôi .md
    assert(!loader.load("").has_value());               // Tên rỗng

    std::cout << "  ✓ SkillLoader loaded " << allSkills.size() << " valid skills successfully.\n";
    std::cout << "  ✓ Path Traversal blocked effectively.\n";
}

// 2. Kiểm tra ToolRegistry: Đăng ký động, Phân quyền Default-Deny, Schema JSON & An toàn ngoại lệ
class MockFaultyTool final : public ITool {
public:
    [[nodiscard]] std::string_view name() const noexcept override { return "faulty_tool"; }
    [[nodiscard]] std::string_view description() const noexcept override { return "Simulates unexpected runtime error"; }
    [[nodiscard]] std::string_view schema() const noexcept override { return R"({"type": "object"})"; }
    [[nodiscard]] ToolResult execute(std::string_view) override {
        throw std::runtime_error("Simulated internal crash");
    }
};

void testToolRegistryAndPolicy() {
    std::cout << "[Test 2] ToolRegistry: Runtime registration, Default-Deny policy & Exception safety...\n";

    ToolRegistry registry;

    // 2.1 Đăng ký động
    registry.registerTool(std::make_unique<MockFaultyTool>());
    assert(registry.size() == 1);
    assert(registry.hasTool("faulty_tool"));

    // 2.2 Default-Deny: chưa cấp quyền thì bị từ chối
    assert(!registry.isToolAllowed("faulty_tool"));
    auto deniedRes = registry.execute("faulty_tool", "{}");
    assert(!deniedRes.success);
    assert(deniedRes.message.find("denied by policy") != std::string::npos);

    // 2.3 Cho phép thực thi
    registry.allowTool("faulty_tool");
    assert(registry.isToolAllowed("faulty_tool"));

    // 2.4 Bắt ngoại lệ an toàn không để crash tiến trình
    bool hookFired = false;
    registry.setExecutionHook([&](std::string_view name, std::string_view, const ToolResult& res, long long durationMs) {
        hookFired = true;
        assert(name == "faulty_tool");
        assert(!res.success);
        assert(durationMs >= 0);
    });

    auto crashRes = registry.execute("faulty_tool", "{}");
    assert(!crashRes.success);
    assert(crashRes.message.find("Tool exception: Simulated internal crash") != std::string::npos);
    assert(hookFired);

    // 2.5 Xuất Schema JSON cho LLM
    std::string schemaDoc = registry.exportToolsSchemaJson();
    assert(schemaDoc.find("faulty_tool") != std::string::npos);

    std::cout << "  ✓ ToolRegistry Default-Deny & Exception Safety verified.\n";
}

// 3. Kiểm tra Luồng Fixture: Đọc file -> TaskRepository -> Tra cứu qua Tool
void testFixtureDataPipeline() {
    std::cout << "[Test 3] Fixture Pipeline: ReadFileTool -> TaskRepository -> TaskLookupTool...\n";

    // 3.1 Dùng ReadFileTool đọc fixture chuẩn 3 môn / 10 việc
    const std::filesystem::path benchmarkDir = "benchmark";
    ReadFileTool fileReader(benchmarkDir);

    auto fileRes = fileReader.execute("fixture_curriculum.json");
    assert(fileRes.success);
    assert(!fileRes.message.empty());

    // 3.2 Parse JSON và nạp vào InMemoryTaskRepository
    const auto fixtureJson = json::parse(fileRes.message);
    assert(fixtureJson.contains("courses") && fixtureJson["courses"].is_array());
    assert(fixtureJson.contains("tasks") && fixtureJson["tasks"].is_array());

    assert(fixtureJson["courses"].size() == 3);
    assert(fixtureJson["tasks"].size() == 10);

    auto repo = std::make_shared<InMemoryTaskRepository>();
    for (const auto& item : fixtureJson["tasks"]) {
        Task t;
        t.id = item["id"].get<std::string>();
        t.title = item["title"].get<std::string>();
        t.courseId = item["course_id"].get<std::string>();
        t.estimatedMinutes = item["estimated_minutes"].get<int>();
        t.remainingMinutes = item["remaining_minutes"].get<int>();
        t.status = TaskStatus::Todo;

        const std::string prio = item.value("priority", "Mid");
        if (prio == "High") t.priority = Priority::High;
        else if (prio == "Low") t.priority = Priority::Low;
        else t.priority = Priority::Mid;

        if (item.contains("dependencies") && item["dependencies"].is_array()) {
            for (const auto& dep : item["dependencies"]) {
                t.dependencies.push_back(dep.get<std::string>());
            }
        }

        assert(repo->add(t));
    }

    assert(repo->count() == 10);

    // 3.3 Tra cứu qua TaskLookupTool
    TaskLookupTool lookupTool(repo);

    // Đếm số lượng
    auto countRes = lookupTool.execute(R"({"action": "count"})");
    assert(countRes.success);
    assert(countRes.message == "10");

    // Lọc theo môn học
    auto courseRes = lookupTool.execute(R"({"action": "find_by_course", "course_id": "CSC10003"})");
    assert(courseRes.success);
    assert(courseRes.message.find("oop_task_01") != std::string::npos);
    assert(courseRes.message.find("oop_task_04") != std::string::npos);

    // Tra cứu theo ID
    auto idRes = lookupTool.execute(R"({"action": "find_by_id", "task_id": "db_task_01"})");
    assert(idRes.success);
    assert(idRes.message.find("Thiết kế mô hình thực thể kết hợp ERD") != std::string::npos);

    // 3.4 Quản lý cập nhật qua TaskManagementTool
    TaskManagementTool manageTool(repo);
    auto updateRes = manageTool.execute(R"({
        "action": "update_status",
        "task_id": "oop_task_01",
        "status": "Done"
    })");
    assert(updateRes.success);

    auto updatedTask = repo->findById("oop_task_01");
    assert(updatedTask.has_value());
    assert(updatedTask->status == TaskStatus::Done);
    assert(updatedTask->remainingMinutes == 0); // Done thì remainingMinutes tự set về 0

    std::cout << "  ✓ Fixture 3 courses & 10 tasks loaded and queried via TaskLookupTool successfully.\n";
}

// 4. Kiểm tra chọn Skill theo keyword (trúng/trượt) và inject sạch qua nhiều lượt run()
class CapturingLLMClient final : public LLMClient {
public:
    LLMResult chat(const std::vector<ChatMessage>& messages) override {
        recorded_histories.push_back(messages);
        LLMResponse resp;
        resp.content = R"({"final_answer":"ok"})";
        resp.model_used = config_.model_name;
        return resp;
    }

    void set_config(const LLMConfig& config) override { config_ = config; }
    [[nodiscard]] const LLMConfig& get_config() const noexcept override { return config_; }

    std::vector<std::vector<ChatMessage>> recorded_histories;

private:
    LLMConfig config_;
};

void testSkillSelectionAndAgentInjection() {
    std::cout << "[Test 4] Skill Selection (hit/miss) & AgentLoop system prompt injection...\n";

    SkillLoader loader("skills");

    // 4.1 Keyword chọn trúng từng skill
    const auto decompHits = loader.selectSkills("Hay phan ra do an OOP thanh cac subtasks");
    assert(!decompHits.empty());
    assert(decompHits.front().name == "task_decomposition.md");

    const auto deadlineHits = loader.selectSkills("Trich xuat deadline va thoi khoa bieu tu de cuong");
    assert(!deadlineHits.empty());
    assert(deadlineHits.front().name == "deadline_extraction.md");

    const auto recoveryHits = loader.selectSkills("Toi bi lo phien hoc, hay recovery va doi lich");
    assert(!recoveryHits.empty());
    assert(recoveryHits.front().name == "adaptive_recovery.md");

    const auto habitHits = loader.selectSkills("Tu van tranh burnout va toi uu thoi quen hoc");
    assert(!habitHits.empty());
    assert(habitHits.front().name == "study_habits_optimization.md");

    // 4.2 Keyword trượt -> trả về rỗng
    assert(loader.selectSkills("Tinh 15 + 17 giup toi").empty());
    assert(loader.selectSkills("").empty());

    // 4.3 Inject vào system prompt trước mỗi run() và chạy lại không mang skill cũ
    auto llm = std::make_shared<CapturingLLMClient>();
    AgentLoop agent(llm, /*max_steps=*/3);
    agent.setSkillLoader(loader);

    // Lượt 1: khớp task_decomposition.md
    agent.run("Hay phan ra do an OOP thanh subtasks");
    assert(agent.lastResult().success());
    assert(llm->recorded_histories.size() == 1);
    const std::string& sysRun1 = llm->recorded_histories[0].front().content;
    assert(llm->recorded_histories[0].front().role == "system");
    assert(sysRun1.find("[Skill: task_decomposition.md]") != std::string::npos);
    assert(sysRun1.find("[Skill: adaptive_recovery.md]") == std::string::npos);
    std::cout << "  [Run 1] Goal=\"Hay phan ra do an OOP thanh subtasks\" -> injected=[task_decomposition.md] | has_task_decomposition=true | has_adaptive_recovery=false\n";

    // Lượt 2 (trên cùng AgentLoop): không khớp skill nào -> không còn skill của lượt 1
    agent.run("Tinh 15 + 17 giup toi");
    assert(agent.lastResult().success());
    assert(llm->recorded_histories.size() == 2);
    const std::string& sysRun2 = llm->recorded_histories[1].front().content;
    assert(sysRun2.find("Relevant skills:") == std::string::npos);
    assert(sysRun2.find("task_decomposition.md") == std::string::npos);
    std::cout << "  [Run 2] Goal=\"Tinh 15 + 17 giup toi\" -> injected=[] (none) | leaked_previous_skill=false\n";

    // Lượt 3 (trên cùng AgentLoop): chỉ khớp adaptive_recovery.md -> không mang skill cũ
    agent.run("Toi bi lo phien hoc, can adaptive recovery");
    assert(agent.lastResult().success());
    assert(llm->recorded_histories.size() == 3);
    const std::string& sysRun3 = llm->recorded_histories[2].front().content;
    assert(sysRun3.find("[Skill: adaptive_recovery.md]") != std::string::npos);
    assert(sysRun3.find("task_decomposition.md") == std::string::npos);
    std::cout << "  [Run 3] Goal=\"Toi bi lo phien hoc, can adaptive recovery\" -> injected=[adaptive_recovery.md] | leaked_task_decomposition=false\n";

    std::cout << "  ✓ Skill keyword selection (hit/miss) and clean per-run injection verified.\n";
}

int main() {
    try {
        std::cout << "====================================================\n";
        std::cout << ">>> RUNNING CORE-02 COMPREHENSIVE INTEGRATION TEST <<<\n";
        std::cout << "====================================================\n";

        testSkillLoader();
        testToolRegistryAndPolicy();
        testFixtureDataPipeline();
        testSkillSelectionAndAgentInjection();

        std::cout << "\n>>> [CORE-02] ALL INTEGRATION TESTS PASSED 100%! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "\n[TEST FAILED] Exception: " << e.what() << "\n";
        return 1;
    }
}
