#include "agent/ToolRegistry.h"
#include "models/TaskRepository.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleSolverTool.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace edu_schedule;
using namespace std::chrono;
using namespace std::chrono_literals;
using Json = nlohmann::json;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

auto epoch(TimePoint time) {
    return duration_cast<seconds>(time.time_since_epoch()).count();
}

Json scheduleInput(const Schedule& schedule) {
    Json result{{"fixed_events", Json::array()}, {"study_sessions", Json::array()}};
    for (const auto& event : schedule.fixedEvents) {
        result["fixed_events"].push_back({{"id", event.id}, {"title", event.title},
            {"start_utc_seconds", epoch(event.time.start)},
            {"end_utc_seconds", epoch(event.time.end)}});
    }
    for (const auto& session : schedule.studySessions) {
        const char* status = session.status == SessionStatus::Missed ? "Missed"
            : session.status == SessionStatus::Completed ? "Completed"
            : session.status == SessionStatus::Cancelled ? "Cancelled" : "Planned";
        result["study_sessions"].push_back({{"id", session.id},
            {"task_id", session.taskId}, {"status", status},
            {"is_locked", session.isLocked},
            {"start_utc_seconds", epoch(session.time.start)},
            {"end_utc_seconds", epoch(session.time.end)}});
    }
    return result;
}

Json inputSnapshot(const std::vector<Task>& tasks, const Schedule& schedule,
                   TimePoint now, TimePoint end, const Json& command) {
    Json result{{"kind", "demo_input_snapshot"}, {"time_format", "unix_seconds_utc"},
        {"display_timezone", "UTC+07:00"}, {"now_utc_seconds", epoch(now)},
        {"planning_end_utc_seconds", epoch(end)}, {"command", command},
        {"current_schedule", scheduleInput(schedule)}, {"tasks", Json::array()}};
    for (const auto& task : tasks) {
        const char* priority = task.priority == Priority::High ? "High"
            : task.priority == Priority::Mid ? "Mid" : "Low";
        // All fixtures below deliberately use Todo tasks.
        require(task.status == TaskStatus::Todo, "Demo fixtures expect Todo tasks");
        result["tasks"].push_back({{"task_id", task.id}, {"title", task.title},
            {"course_id", task.courseId}, {"priority", priority}, {"status", "Todo"},
            {"estimated_minutes", task.estimatedMinutes},
            {"remaining_minutes", task.remainingMinutes},
            {"official_deadline_utc_seconds", task.deadline.has_value()
                ? Json(epoch(*task.deadline)) : Json(nullptr)},
            {"dependencies", task.dependencies}});
    }
    return result;
}

Json runPreview(const Scheduler& scheduler, const ConstraintValidator& validator,
                const std::vector<Task>& tasks, const Schedule& current,
                TimePoint now, TimePoint end, const Json& command) {
    InMemoryTaskRepository repository;
    for (const auto& task : tasks) {
        require(repository.add(task), "Repository rejected a demo task");
    }
    auto snapshot = repository.findAll();
    std::sort(snapshot.begin(), snapshot.end(), [](const Task& first, const Task& second) {
        return first.id < second.id;
    });
    auto store = std::make_shared<ScheduleProposalStore>();
    ToolRegistry registry;
    registry.registerTool(std::make_unique<ScheduleSolverTool>(
        scheduler, snapshot, current, now, end, store));
    registry.registerTool(std::make_unique<ConflictCheckerTool>(
        validator, snapshot, current, Schedule{}, now, store));
    registry.allowTool("schedule_solver");
    registry.allowTool("conflict_checker");
    const auto result = registry.execute("schedule_solver", command.dump());
    Json output = Json::parse(result.message);
    require(output["committed"] == false && output["requires_confirmation"] == true,
            "Every demo must remain an uncommitted preview");
    if (result.success) {
        require(registry.execute("conflict_checker", "{}").success,
                "Tool 7 rejected a successful preview");
    }
    return output;
}

void write(const std::filesystem::path& path, const Json& value) {
    std::ofstream stream(path, std::ios::binary);
    stream << value.dump(2) << '\n';
    require(static_cast<bool>(stream), "Cannot write fixture JSON");
}

} // namespace

int main(int argc, char** argv) {
    try {
        const std::filesystem::path destination = argc > 1 ? argv[1] : "output/core03";
        std::filesystem::create_directories(destination);
        const TimePoint now = sys_days{2026y/November/27} + 1h;
        auto validator = std::make_shared<ConstraintValidator>();
        auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
        Scheduler scheduler(validator, strategy);
        const Json previewCommand = {{"operation", "preview"}};

        const std::vector<Task> validTasks{
            {"A", "OOP design", "OOP", now + 12h, 60, 60,
             Priority::High, TaskStatus::Todo, {}},
            {"B", "OOP implementation", "OOP", now + 13h, 60, 60,
             Priority::Mid, TaskStatus::Todo, {"A"}}
        };
        Schedule validCurrent;
        validCurrent.fixedEvents.push_back({"class", "Class", {now + 1h, now + 2h}});
        const auto valid = runPreview(scheduler, *validator, validTasks,
            validCurrent, now, now + 14h, previewCommand);
        require(valid["status"] == "Scheduled", "Valid fixture must be fully scheduled");
        write(destination / "valid_request.json", inputSnapshot(validTasks,
            validCurrent, now, now + 14h, previewCommand));
        write(destination / "valid.json", valid);

        const std::vector<Task> shortTasks{
            {"SHORT", "Two hours before 09:00", "OOP", now + 1h, 120, 120,
             Priority::High, TaskStatus::Todo, {}}
        };
        const Schedule empty;
        const auto partial = runPreview(scheduler, *validator, shortTasks,
            empty, now, now + 1h, previewCommand);
        require(partial["status"] == "PartiallyScheduled"
                    && partial["unscheduled_tasks"][0]["missing_minutes"] == 60,
                "Partial fixture must report exactly 60 missing minutes");
        write(destination / "partial_request.json", inputSnapshot(shortTasks,
            empty, now, now + 1h, previewCommand));
        write(destination / "partial.json", partial);

        Schedule busy;
        busy.fixedEvents.push_back({"busy", "Busy until deadline", {now, now + 1h}});
        const auto impossible = runPreview(scheduler, *validator, shortTasks,
            busy, now, now + 1h, previewCommand);
        require(impossible["status"] == "Infeasible"
                    && impossible["unscheduled_tasks"][0]["missing_minutes"] == 120,
                "Infeasible fixture must report 120 missing minutes");
        write(destination / "infeasible_request.json", inputSnapshot(shortTasks,
            busy, now, now + 1h, previewCommand));
        write(destination / "infeasible.json", impossible);

        const std::vector<Task> recoveryTasks{
            {"T1", "Missed OOP work", "OOP", now + 4h, 60, 60,
             Priority::Mid, TaskStatus::Todo, {}},
            {"T2", "Other study", "AI", now + 6h, 60, 60,
             Priority::High, TaskStatus::Todo, {}}
        };
        Schedule recoveryCurrent;
        recoveryCurrent.fixedEvents.push_back({"class", "Class", {now, now + 30min}});
        recoveryCurrent.studySessions = {
            {"missed", "T1", {now - 1h, now}, false, SessionStatus::Missed},
            {"locked", "T2", {now + 1h, now + 2h}, true, SessionStatus::Planned}
        };
        const Json recoveryCommand{{"operation", "recovery_preview"},
                                   {"missed_session_id", "missed"}};
        const auto before = inputSnapshot(recoveryTasks, recoveryCurrent,
            now, now + 4h, recoveryCommand);
        const auto after = runPreview(scheduler, *validator, recoveryTasks,
            recoveryCurrent, now, now + 4h, recoveryCommand);
        require(after["status"] == "Scheduled", "Recovery fixture must succeed");
        for (const auto& old : before["current_schedule"]["study_sessions"]) {
            const auto& sessions = after["proposed_schedule"]["study_sessions"];
            require(std::any_of(sessions.begin(), sessions.end(),
                [&](const auto& session) { return session == old; }),
                "Recovery changed an original session");
        }
        require(after["tasks"][0]["official_deadline_utc_seconds"]
                    == before["tasks"][0]["official_deadline_utc_seconds"],
                "Recovery changed the official deadline");
        require(recoveryCurrent.studySessions.size() == 2,
                "Recovery committed into its original input");
        write(destination / "recovery_before.json", before);
        write(destination / "recovery_after.json", after);

        std::cout << "PASS: valid, partial, infeasible and Recovery fixtures\n"
                  << "Artifacts: " << destination.string() << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
