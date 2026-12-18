#include "agent/ToolRegistry.h"
#include "tools/task_management_tool.h"
#include "tools/TaskLookupTool.h"
#include "models/TaskRepository.h"
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace edu_schedule;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int main() try {
    auto repo = std::make_shared<InMemoryTaskRepository>();
    ToolRegistry registry;
    registry.setTaskRepository(repo);
    registry.registerTool(std::make_unique<TaskManagementTool>(repo));
    registry.registerTool(std::make_unique<TaskLookupTool>(repo));
    registry.allowTool("task_manager");
    registry.allowTool("task_lookup");
    const auto add = R"({"action":"add","task":{"id":"T1","title":"Report","course_id":"OOP","estimated_minutes":60}})";
    check(registry.execute("task_manager", add).success, "Create failed");
    check(!registry.execute("task_manager", add).success && repo->findAll().size() == 1, "Duplicate accepted");
    const auto query = R"({"action":"find_by_id","task_id":"T1"})";
    const auto read = registry.execute("task_lookup", query);
    check(read.success && read.message.find("Report") != std::string::npos, "Lookup missed shared task");
    registry.denyTool("task_manager");
    const auto remove = R"({"action":"delete","task_id":"T1"})";
    check(!registry.execute("task_manager", remove).success && repo->findById("T1"), "Denied delete mutated repository");
    registry.allowTool("task_manager");
    check(registry.execute("task_manager", remove).success && !repo->findById("T1"), "Delete failed");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
