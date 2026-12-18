#include "tools/file_tool.h"
#include "tools/ScheduleSolverTool.h"
#include "models/TaskRepository.h"
#include <nlohmann/json.hpp>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace edu_schedule;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Workspace {
    std::filesystem::path root = std::filesystem::temp_directory_path()
        / ("task30_file_repo_scheduler_integration-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Workspace() { check(std::filesystem::create_directory(root), "Cannot create workspace"); }
    ~Workspace() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

int main() try {
    using namespace std::chrono;
    using Json = nlohmann::json;
    Workspace temp;
    WriteFileTool writer(temp.root);
    ReadFileTool reader(temp.root);
    const Json input{{"id","LAB"}, {"minutes",60}};
    check(writer.execute(Json{{"path","task.json"},{"content",input.dump()}}.dump()).success, "Write failed");
    const auto file = reader.execute("task.json");
    check(file.success, "Read failed");
    const auto data = Json::parse(file.message);
    const TimePoint now = sys_days{2026y/November/5} + 1h;
    const int minutesNeeded = data.at("minutes").get<int>();
    InMemoryTaskRepository repo;
    check(repo.add({data.at("id").get<std::string>(), "Lab", "OOP", now + 10h,
                    minutesNeeded, minutesNeeded, Priority::High, TaskStatus::Todo, {}}), "Import failed");
    Scheduler scheduler(std::make_shared<ConstraintValidator>(),
                        std::make_shared<UrgencySlackPriorityStrategy>());
    ScheduleSolverTool solver(scheduler, repo.findAll(), Schedule{}, now, now + 14h);
    const auto result = solver.execute("{}");
    check(result.success, "Solver failed");
    const auto preview = Json::parse(result.message);
    check(preview.at("status") == "Scheduled" && preview.at("committed") == false, "Invalid preview");
    const auto& sessions = preview.at("proposed_schedule").at("study_sessions");
    long long secondsAllocated = 0;
    for (const auto& session : sessions) {
        check(session.at("task_id") == "LAB", "Wrong task scheduled");
        secondsAllocated += session.at("end_utc_seconds").get<long long>()
                          - session.at("start_utc_seconds").get<long long>();
    }
    check(secondsAllocated == 60 * 60, "Expected one hour of study");
    check(repo.findById("LAB").value().remainingMinutes == 60, "Preview mutated task");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
