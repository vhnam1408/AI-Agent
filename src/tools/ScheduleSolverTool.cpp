#include "tools/ScheduleSolverTool.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <utility>

namespace edu_schedule {
namespace {
using Json = nlohmann::json;

auto utcSeconds(TimePoint point) {
    return std::chrono::duration_cast<std::chrono::seconds>(
        point.time_since_epoch()).count();
}

std::string formatLocalUtcPlus7(TimePoint point) {
    const auto localSec = std::chrono::sys_seconds{
        std::chrono::duration_cast<std::chrono::seconds>(point.time_since_epoch())
        + std::chrono::hours{7}};
    const auto dayPoint = std::chrono::floor<std::chrono::days>(localSec);
    const std::chrono::year_month_day ymd{dayPoint};
    const std::chrono::hh_mm_ss<std::chrono::seconds> tod{localSec - dayPoint};
    return std::format("{:04d}-{:02d}-{:02d} {:02d}:{:02d}+07:00",
                       static_cast<int>(ymd.year()),
                       static_cast<unsigned>(ymd.month()),
                       static_cast<unsigned>(ymd.day()),
                       tod.hours().count(),
                       tod.minutes().count());
}

const char* statusName(SchedulingStatus status) {
    switch (status) {
    case SchedulingStatus::Scheduled: return "Scheduled";
    case SchedulingStatus::PartiallyScheduled: return "PartiallyScheduled";
    case SchedulingStatus::Infeasible: return "Infeasible";
    case SchedulingStatus::NeedsConfirmation: return "NeedsConfirmation";
    }
    return "NeedsConfirmation";
}

const char* sessionStatusName(SessionStatus status) {
    switch (status) {
    case SessionStatus::Planned: return "Planned";
    case SessionStatus::Completed: return "Completed";
    case SessionStatus::Missed: return "Missed";
    case SessionStatus::Cancelled: return "Cancelled";
    }
    return "Unknown";
}

Json serializeSchedule(const Schedule& schedule) {
    Json output{{"fixed_events", Json::array()}, {"study_sessions", Json::array()}};
    for (const auto& event : schedule.fixedEvents) {
        output["fixed_events"].push_back({
            {"id", event.id}, {"title", event.title},
            {"start_utc_seconds", utcSeconds(event.time.start)},
            {"end_utc_seconds", utcSeconds(event.time.end)}
        });
    }
    for (const auto& session : schedule.studySessions) {
        output["study_sessions"].push_back({
            {"id", session.id}, {"task_id", session.taskId},
            {"start_utc_seconds", utcSeconds(session.time.start)},
            {"end_utc_seconds", utcSeconds(session.time.end)},
            {"is_locked", session.isLocked},
            {"status", sessionStatusName(session.status)}
        });
    }
    return output;
}

Json buildLocalTimeSummary(const Schedule& schedule,
                           const std::vector<Task>& tasks,
                           TimePoint now,
                           TimePoint planningEnd) {
    Json fixed = Json::array();
    for (const auto& event : schedule.fixedEvents) {
        fixed.push_back({
            {"id", event.id},
            {"title", event.title},
            {"start", formatLocalUtcPlus7(event.time.start)},
            {"end", formatLocalUtcPlus7(event.time.end)}
        });
    }
    Json sessions = Json::array();
    for (const auto& session : schedule.studySessions) {
        sessions.push_back({
            {"id", session.id},
            {"task_id", session.taskId},
            {"status", sessionStatusName(session.status)},
            {"is_locked", session.isLocked},
            {"start", formatLocalUtcPlus7(session.time.start)},
            {"end", formatLocalUtcPlus7(session.time.end)}
        });
    }
    Json deadlines = Json::array();
    for (const auto& task : tasks) {
        deadlines.push_back({
            {"task_id", task.id},
            {"official_deadline", task.deadline.has_value()
                ? Json(formatLocalUtcPlus7(*task.deadline)) : Json(nullptr)}
        });
    }
    return Json{
        {"timezone", "UTC+07:00"},
        {"planning_window", {
            {"start", formatLocalUtcPlus7(now)},
            {"end", formatLocalUtcPlus7(planningEnd)}
        }},
        {"fixed_events", std::move(fixed)},
        {"study_sessions", std::move(sessions)},
        {"task_deadlines", std::move(deadlines)}
    };
}

Json serializePreview(const SchedulingResult& result,
                      const std::vector<Task>& tasks,
                      TimePoint now, TimePoint planningEnd,
                      const std::string& operation,
                      const std::optional<TaskId>& onlyTask = std::nullopt) {
    Json output{
        {"schema_version", 1}, {"operation", operation},
        {"status", statusName(result.status)},
        {"preview_only", true}, {"requires_confirmation", true},
        {"committed", false}, {"time_format", "unix_seconds_utc"},
        {"display_timezone", "UTC+07:00"},
        {"planning_window", {{"start_utc_seconds", utcSeconds(now)},
                             {"end_utc_seconds", utcSeconds(planningEnd)}}},
        {"proposed_schedule", serializeSchedule(result.proposedSchedule)},
        {"local_time_summary_utc_plus_7",
         buildLocalTimeSummary(result.proposedSchedule, tasks, now, planningEnd)},
        {"tasks", Json::array()}, {"unscheduled_tasks", Json::array()},
        {"reasons", result.reasons}, {"error", nullptr}
    };
    for (const auto& task : tasks) {
        const Json deadline = task.deadline.has_value()
            ? Json(utcSeconds(*task.deadline)) : Json(nullptr);
        output["tasks"].push_back({
            {"task_id", task.id}, {"remaining_minutes", task.remainingMinutes},
            {"official_deadline_utc_seconds", deadline}
        });
        if ((onlyTask.has_value() && task.id != *onlyTask)
            || task.status == TaskStatus::Done
            || task.deadlineOnly
            || task.status == TaskStatus::Cancelled
            || result.status == SchedulingStatus::NeedsConfirmation) {
            continue;
        }

        std::chrono::minutes planned{0};
        for (const auto& session : result.proposedSchedule.studySessions) {
            if (session.taskId == task.id && session.status == SessionStatus::Planned
                && session.time.end > now) {
                planned += std::chrono::duration_cast<std::chrono::minutes>(
                    session.time.end - session.time.start);
            }
        }
        const bool validDuration = task.estimatedMinutes > 0
            && task.remainingMinutes >= 0
            && task.remainingMinutes <= task.estimatedMinutes;
        const auto missing = std::max(std::chrono::minutes{0},
            std::chrono::minutes{task.remainingMinutes} - planned).count();
        if (validDuration && missing == 0) {
            continue;
        }
        std::string reason = "Remaining work was not fully allocated in this preview; see reasons";
        if (task.status == TaskStatus::Blocked) {
            reason = "Task is blocked";
        } else if (!validDuration) {
            reason = "Task duration is unknown or inconsistent";
        } else if (task.deadline.has_value() && *task.deadline <= now) {
            reason = "Official deadline has passed";
        }
        output["unscheduled_tasks"].push_back({
            {"task_id", task.id},
            {"missing_minutes", validDuration ? Json(missing) : Json(nullptr)},
            {"official_deadline_utc_seconds", deadline}, {"reason", reason}
        });
    }
    if (result.status == SchedulingStatus::Infeasible) {
        output["error"] = {{"code", "NoValidSchedule"},
                            {"message", "No valid complete preview was produced; see reasons"}};
    }
    return output;
}
} // namespace

std::string ScheduleSolverTool::scheduleJson(const Schedule& schedule) {
    return serializeSchedule(schedule).dump();
}

ScheduleSolverTool::ScheduleSolverTool(
    const Scheduler& scheduler,
    std::vector<Task> tasks,
    Schedule currentSchedule,
    TimePoint now,
    TimePoint planningEnd,
    std::shared_ptr<ScheduleProposalStore> proposalStore,
    std::shared_ptr<const ITaskRepository> repository
) : scheduler_(scheduler),
    repository_(std::move(repository)),
    tasks_(std::move(tasks)),
    currentSchedule_(std::move(currentSchedule)),
    now_(now),
    planningEnd_(planningEnd),
    proposalStore_(std::move(proposalStore)) {}

std::string_view ScheduleSolverTool::name() const noexcept {
    return "schedule_solver";
}

std::string_view ScheduleSolverTool::description() const noexcept {
    return "Preview scheduling or adaptive recovery from the loaded tasks, fixed events, and study sessions. "
           "Arguments: {\"operation\":\"preview\"} or {\"operation\":\"recovery_preview\",\"missed_session_id\":\"ID\"}. "
           "Fixed events and study sessions are already loaded inside this tool — do NOT call exec or memory_search to look them up. "
           "Run conflict_checker ONLY after a Scheduled/PartiallyScheduled preview; if status is Infeasible, do NOT call conflict_checker. "
           "Always report times using local_time_summary_utc_plus_7 (UTC+07:00) verbatim. Preview never commits changes.";
}

ToolResult ScheduleSolverTool::execute(std::string_view input) {
    // Mỗi lượt bắt đầu với khay rỗng để Tool 7 không đọc nhầm lịch cũ.
    if (proposalStore_) {
        proposalStore_->latestProposal.reset();
    }
    // A preceding task_manager call may have changed the repository in this turn.
    if (repository_) tasks_ = repository_->findAll();
    std::string operation = "preview";
    const auto invalidInput = [&](const std::string& message) -> ToolResult {
        const SchedulingResult unchanged{
            SchedulingStatus::NeedsConfirmation, currentSchedule_, {message}};
        Json output = serializePreview(unchanged, tasks_, now_, planningEnd_, operation);
        output["error"] = {{"code", "InvalidInput"}, {"message", message}};
        return {false, output.dump()};
    };

    Json command;
    try {
        command = input == "preview" ? Json::object()
            : Json::parse(input.begin(), input.end());
    } catch (const Json::exception&) {
        return invalidInput("Expected a JSON object or the command preview");
    }
    if (!command.is_object()) {
        return invalidInput("Command must be a JSON object");
    }
    for (auto it = command.begin(); it != command.end(); ++it) {
        if (it.key() != "operation" && it.key() != "missed_session_id" && it.key() != "task_id") {
            return invalidInput("Unsupported command field: " + it.key());
        }
    }
    if (command.contains("operation")) {
        if (!command["operation"].is_string()) {
            return invalidInput("operation must be a string");
        }
        operation = command["operation"].get<std::string>();
    }
    if (operation != "preview" && operation != "recovery_preview") {
        return invalidInput("Supported operations: preview, recovery_preview");
    }
    if (operation == "preview" && command.contains("missed_session_id")) {
        return invalidInput("missed_session_id requires operation recovery_preview");
    }
    std::string missedSessionId;
    std::optional<TaskId> recoveryTaskId;
    std::optional<TaskId> onlyTask;
    if (command.contains("task_id")) {
        if (operation!="preview" || !command["task_id"].is_string())
            return invalidInput("task_id requires operation preview");
        onlyTask=command["task_id"].get<std::string>();
        if (std::ranges::none_of(tasks_,[&](const auto& task){return task.id==*onlyTask;}))
            return invalidInput("Unknown task_id");
    }
    if (operation == "recovery_preview") {
        if (!command.contains("missed_session_id")
            || !command["missed_session_id"].is_string()
            || command["missed_session_id"].get<std::string>().empty()) {
            return invalidInput("recovery_preview requires a nonempty missed_session_id");
        }
        missedSessionId = command["missed_session_id"].get<std::string>();
        recoveryTaskId = TaskId{};
        const auto missed = std::find_if(currentSchedule_.studySessions.begin(),
            currentSchedule_.studySessions.end(), [&](const auto& session) {
                return session.id == missedSessionId;
            });
        if (missed != currentSchedule_.studySessions.end()) {
            recoveryTaskId = missed->taskId;
        }
    }

    // Scheduler chỉ tạo bản đề xuất, không ghi lịch thật.
    const SchedulingResult result = operation == "recovery_preview"
        ? scheduler_.createRecoveryProposal(
            {tasks_, currentSchedule_, missedSessionId, now_, planningEnd_})
        : scheduler_.createProposal({tasks_, currentSchedule_, now_, planningEnd_,onlyTask});
    if (proposalStore_) {
        proposalStore_->latestProposal = result;
    }

    const bool success = result.status == SchedulingStatus::Scheduled
        || result.status == SchedulingStatus::PartiallyScheduled;
    return {success, serializePreview(result, tasks_, now_, planningEnd_,
                                     operation, recoveryTaskId ? recoveryTaskId : onlyTask).dump()};
}

} // namespace edu_schedule
