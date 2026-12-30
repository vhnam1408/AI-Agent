#include "agent/Tool.h"
#include "agent/ToolRegistry.h"
#include "models/TaskRepository.h"
#include "tools/TaskLookupTool.h"
#include "tools/task_decomposer.h"
#include "tools/task_management_tool.h"

#include <cassert>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

using namespace edu_schedule;

// Tool giả lập ném ngoại lệ để kiểm tra tính an toàn (Exception Safety) của ToolRegistry
class CrashingTool final : public ITool {
public:
    [[nodiscard]] std::string_view name() const noexcept override { return "crashing_tool"; }
    [[nodiscard]] std::string_view description() const noexcept override { return "Simulates runtime exception"; }
    [[nodiscard]] std::string_view schema() const noexcept override { return R"({"type": "object"})"; }
    [[nodiscard]] ToolResult execute(std::string_view) override {
        throw std::runtime_error("Fatal internal failure in tool execution");
    }
};

void testToolRegistryStandardization() {
    std::cout << "[Test 1] ToolRegistry Standardization & Exception Safety...\n";
    ToolRegistry registry;

    // Đăng ký CrashingTool
    registry.registerTool(std::make_unique<CrashingTool>());
    assert(registry.size() == 1);
    assert(registry.hasTool("crashing_tool"));
    assert(!registry.hasTool("unknown_tool"));

    // Nguyên tắc Default-Deny: công cụ mới đăng ký chưa được cấp quyền
    assert(!registry.isToolAllowed("crashing_tool"));
    auto deniedRes = registry.execute("crashing_tool", "{}");
    assert(!deniedRes.success);
    assert(deniedRes.message.find("denied by policy") != std::string::npos);

    // Cấp quyền
    registry.allowTool("crashing_tool");
    assert(registry.isToolAllowed("crashing_tool"));
    assert(registry.listAllowedTools().size() == 1);

    // Kiểm tra Hook thực thi
    bool hookCalled = false;
    std::string capturedToolName;
    registry.setExecutionHook([&](std::string_view name, std::string_view, const ToolResult& res, long long durationMs) {
        hookCalled = true;
        capturedToolName = std::string(name);
        assert(!res.success); // Tool ném exception nên success phải là false
        assert(durationMs >= 0);
    });

    // Chuẩn hóa Exception Safety: execute không được làm sập chương trình
    auto crashRes = registry.execute("crashing_tool", "{}");
    assert(!crashRes.success);
    assert(crashRes.message.find("Tool exception: Fatal internal failure") != std::string::npos);
    assert(hookCalled);
    assert(capturedToolName == "crashing_tool");

    // Kiểm tra xuất schema JSON
    std::string schemaJson = registry.exportToolsSchemaJson();
    assert(schemaJson.find("crashing_tool") != std::string::npos);
    assert(schemaJson.find("Simulates runtime exception") != std::string::npos);

    // Kiểm tra policy: denyAll & allowAll
    registry.denyAllTools();
    assert(!registry.isToolAllowed("crashing_tool"));
    registry.allowAllTools();
    assert(registry.isToolAllowed("crashing_tool"));
}

void testTaskLookupToolWithRepository() {
    std::cout << "[Test 2] TaskLookupTool with TaskRepository Integration...\n";
    auto repo = std::make_shared<InMemoryTaskRepository>();

    Task t1;
    t1.id = "T1";
    t1.title = "Ôn tập OOP C++";
    t1.courseId = "CSC10003";
    t1.estimatedMinutes = 120;
    t1.status = TaskStatus::Todo;
    repo->add(t1);

    Task t2;
    t2.id = "T2";
    t2.title = "Làm đồ án CSDL";
    t2.courseId = "CSC10004";
    t2.estimatedMinutes = 180;
    t2.status = TaskStatus::InProgress;
    repo->add(t2);

    TaskLookupTool lookupTool(repo);
    assert(lookupTool.name() == "task_lookup");
    assert(!lookupTool.schema().empty());

    // 1. Tra cứu dạng chuỗi thuần
    auto r1 = lookupTool.execute("T1");
    assert(r1.success);
    assert(r1.message.find("Ôn tập OOP C++") != std::string::npos);

    // 2. Tra cứu bằng JSON find_by_id
    auto r2 = lookupTool.execute(R"({"action": "find_by_id", "task_id": "T2"})");
    assert(r2.success);
    assert(r2.message.find("Làm đồ án CSDL") != std::string::npos);
    assert(r2.message.find("\"course_id\": \"CSC10004\"") != std::string::npos);

    // 3. Tra cứu theo môn học find_by_course
    auto r3 = lookupTool.execute(R"({"action": "find_by_course", "course_id": "CSC10003"})");
    assert(r3.success);
    assert(r3.message.find("T1") != std::string::npos);

    // 4. Tra cứu theo trạng thái find_by_status
    auto r4 = lookupTool.execute(R"({"action": "find_by_status", "status": "InProgress"})");
    assert(r4.success);
    assert(r4.message.find("T2") != std::string::npos);

    // 5. Đếm số lượng count
    auto r5 = lookupTool.execute(R"({"action": "count"})");
    assert(r5.success);
    assert(r5.message == "2");

    // 6. Tương thích ngược với Task đơn lẻ
    Task singleTask;
    singleTask.id = "LEGACY";
    singleTask.title = "Nhiệm vụ cũ";
    TaskLookupTool legacyTool(singleTask);
    auto rLegacy = legacyTool.execute("LEGACY");
    assert(rLegacy.success);
    assert(rLegacy.message.find("Nhiệm vụ cũ") != std::string::npos);
}

void testTaskManagementToolWithRepository() {
    std::cout << "[Test 3] TaskManagementTool with TaskRepository CRUD...\n";
    auto repo = std::make_shared<InMemoryTaskRepository>();
    TaskManagementTool manager(repo);

    assert(manager.name() == "task_manager");
    assert(!manager.schema().empty());

    // 1. Thêm task mới qua JSON add
    std::string addJson = R"({
        "action": "add",
        "task": {
            "id": "TASK_NET_01",
            "title": "Cấu hình Socket TCP",
            "course_id": "NET101",
            "estimated_minutes": 90
        }
    })";
    auto addRes = manager.execute(addJson);
    assert(addRes.success);
    assert(repo->count() == 1);
    assert(repo->exists("TASK_NET_01"));

    // 2. Cập nhật trạng thái qua update_status
    std::string updateStatusJson = R"({
        "action": "update_status",
        "task_id": "TASK_NET_01",
        "status": "InProgress"
    })";
    auto updateRes = manager.execute(updateStatusJson);
    assert(updateRes.success);
    auto found = repo->findById("TASK_NET_01");
    assert(found.has_value());
    assert(found->status == TaskStatus::InProgress);

    // 3. Cập nhật thời gian còn lại qua update_remaining
    std::string updateRemainingJson = R"({
        "action": "update_remaining",
        "task_id": "TASK_NET_01",
        "remaining_minutes": 30
    })";
    auto remRes = manager.execute(updateRemainingJson);
    assert(remRes.success);
    found = repo->findById("TASK_NET_01");
    assert(found->remainingMinutes == 30);

    // 4. Xóa task qua delete
    std::string deleteJson = R"({
        "action": "delete",
        "task_id": "TASK_NET_01"
    })";
    auto delRes = manager.execute(deleteJson);
    assert(delRes.success);
    assert(repo->count() == 0);
}

void testToolRegistryAutoSyncToRepository() {
    std::cout << "[Test 4] ToolRegistry AutoSync Results to TaskRepository...\n";
    ToolRegistry registry;
    auto repo = std::make_shared<InMemoryTaskRepository>();

    registry.setTaskRepository(repo);
    assert(registry.hasTaskRepository());
    assert(registry.getTaskRepository() == repo);

    registry.setAutoSyncResults(true);
    assert(registry.isAutoSyncResults());

    // Đăng ký TaskDecomposerTool
    registry.registerTool(std::make_unique<TaskDecomposerTool>());
    registry.allowTool("task_decomposer");

    // Thực thi phân rã qua ToolRegistry
    std::string decJson = R"({
        "task_id": "sync_project",
        "title": "Đồ án tích hợp Registry",
        "course_id": "CSC20001",
        "pattern": "lab",
        "estimated_minutes": 200
    })";

    auto decRes = registry.execute("task_decomposer", decJson);
    assert(decRes.success);

    // Kiểm tra tính năng AutoSync: các subtask phải tự động xuất hiện trong repo!
    assert(repo->count() == 4);
    assert(repo->exists("sync_project_prep"));
    assert(repo->exists("sync_project_impl"));
    assert(repo->exists("sync_project_verify"));
    assert(repo->exists("sync_project_submission"));

    auto prepTask = repo->findById("sync_project_prep");
    assert(prepTask.has_value());
    assert(prepTask->courseId == "CSC20001");
}

int main() {
    try {
        testToolRegistryStandardization();
        testTaskLookupToolWithRepository();
        testTaskManagementToolWithRepository();
        testToolRegistryAutoSyncToRepository();
        std::cout << "\n>>> ALL TASK-26 INTEGRATION TESTS PASSED SUCCESSFULLY! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Test failed with exception: " << e.what() << "\n";
        return 1;
    }
}
