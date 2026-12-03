#include "agent/ToolRegistry.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/ScheduleSolverTool.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace edu_schedule;
using namespace std::chrono;
using namespace std::chrono_literals;

namespace {
int checks = 0;
void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
    ++checks;
}
} // namespace

int main() {
    // 01:00 UTC là 08:00 tại Việt Nam.
    const TimePoint now = sys_days{2026y/November/5} + 1h;
    std::vector<Task> tasks{
        {"T1", "Bai tap OOP", "OOP", now + 10h, 60, 60,
         Priority::High, TaskStatus::Todo, {}}
    };
    Schedule currentSchedule;

    auto validator = std::make_shared<ConstraintValidator>();
    auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
    Scheduler scheduler(validator, strategy);
    auto proposalStore = std::make_shared<ScheduleProposalStore>();

    ToolRegistry registry;
    registry.registerTool(std::make_unique<ScheduleSolverTool>(
        scheduler, tasks, currentSchedule, now, now + 14h, proposalStore));
    registry.registerTool(std::make_unique<ConflictCheckerTool>(
        *validator, tasks, currentSchedule, Schedule{}, now, proposalStore));
    registry.allowTool("schedule_solver");
    registry.allowTool("conflict_checker");

    // Tool 7 phải từ chối khi Tool 6 chưa tạo bản xem trước.
    const ToolResult before = registry.execute("conflict_checker", "{}");
    const ToolResult solved = registry.execute("schedule_solver", "{}");
    const ToolResult checked = registry.execute("conflict_checker", "{}");
    if (before.success || !solved.success || !checked.success
        || !proposalStore->latestProposal.has_value()
        || proposalStore->latestProposal->proposedSchedule.studySessions.empty()) {
        std::cerr << "Tool 6 -> proposal store -> Tool 7 failed\n";
        return 1;
    }
    using Json = nlohmann::json;
    const Json preview = Json::parse(solved.message);
    check(preview["schema_version"] == 1 && preview["status"] == "Scheduled",
          "normal preview must return versioned JSON with SchedulingStatus");
    check(preview["preview_only"] == true && preview["requires_confirmation"] == true
              && preview["committed"] == false,
          "preview must explicitly require confirmation and never claim commit");
    check(preview["time_format"] == "unix_seconds_utc"
              && preview["display_timezone"] == "UTC+07:00",
          "time representation and display timezone must be explicit");
    check(preview["proposed_schedule"]["study_sessions"][0]["start_utc_seconds"]
              == duration_cast<seconds>(now.time_since_epoch()).count(),
          "UTC serialization must not shift internal timestamps twice");
    check(preview["unscheduled_tasks"].empty() && !preview["reasons"].empty()
              && preview["error"].is_null(),
          "fully scheduled preview must include explanations without missing work");

    std::vector<Task> shortTasks{
        {"SHORT", "Two hours", "OOP", now + 1h, 120, 120,
         Priority::High, TaskStatus::Todo, {}}
    };
    ScheduleSolverTool partialTool(scheduler, shortTasks, Schedule{}, now, now + 1h);
    const auto partialResult = partialTool.execute(R"({"operation":"preview"})");
    const Json partial = Json::parse(partialResult.message);
    check(partialResult.success && partial["status"] == "PartiallyScheduled",
          "partial schedule must remain distinguishable from full success");
    check(partial["unscheduled_tasks"].size() == 1
              && partial["unscheduled_tasks"][0]["task_id"] == "SHORT"
              && partial["unscheduled_tasks"][0]["missing_minutes"] == 60,
          "JSON must identify the unscheduled task and exact missing minutes");
    check(partial["unscheduled_tasks"][0]["official_deadline_utc_seconds"]
              == duration_cast<seconds>((now + 1h).time_since_epoch()).count(),
          "official deadline must remain unchanged in JSON");

    Schedule blockedCalendar;
    blockedCalendar.fixedEvents.push_back({"busy", "Class", {now, now + 1h}});
    ScheduleSolverTool impossibleTool(scheduler, shortTasks, blockedCalendar,
                                      now, now + 1h);
    const auto impossibleResult = impossibleTool.execute("preview");
    const Json impossible = Json::parse(impossibleResult.message);
    check(!impossibleResult.success && impossible["status"] == "Infeasible"
              && impossible["error"]["code"] == "NoValidSchedule"
              && impossible["unscheduled_tasks"][0]["missing_minutes"] == 120,
          "infeasible output must remain valid JSON with missing work");
    check(impossible["proposed_schedule"]["fixed_events"].size() == 1
              && impossible["proposed_schedule"]["study_sessions"].empty(),
          "infeasible JSON must preserve original fixed events");

    auto noDeadlineTasks = tasks;
    noDeadlineTasks[0].deadline.reset();
    ScheduleSolverTool noDeadlineTool(scheduler, noDeadlineTasks, Schedule{}, now, now + 1h);
    const auto noDeadline = Json::parse(noDeadlineTool.execute("{}").message);
    check(noDeadline["tasks"][0]["official_deadline_utc_seconds"].is_null(),
          "planning horizon must not become an invented deadline");
    auto unknownDurationTasks = tasks;
    unknownDurationTasks[0].estimatedMinutes = 0;
    unknownDurationTasks[0].remainingMinutes = 0;
    ScheduleSolverTool unknownDurationTool(scheduler, unknownDurationTasks,
                                           Schedule{}, now, now + 1h);
    const auto unknownDuration = Json::parse(unknownDurationTool.execute("{}").message);
    check(unknownDuration["unscheduled_tasks"].size() == 1
              && unknownDuration["unscheduled_tasks"][0]["missing_minutes"].is_null(),
          "unknown duration must not silently appear as zero missing work");

    auto recoveryTasks = tasks;
    recoveryTasks.push_back({"T2", "Unrelated work", "AI", now + 10h,
        120, 120, Priority::High, TaskStatus::Todo, {}});
    Schedule recoveryCurrent;
    recoveryCurrent.studySessions = {
        {"missed", "T1", {now - 1h, now}, false, SessionStatus::Missed},
        {"other", "T2", {now + 1h, now + 2h}, true, SessionStatus::Planned}
    };
    auto recoveryStore = std::make_shared<ScheduleProposalStore>();
    ToolRegistry recoveryRegistry;
    recoveryRegistry.registerTool(std::make_unique<ScheduleSolverTool>(
        scheduler, recoveryTasks, recoveryCurrent, now, now + 14h, recoveryStore));
    recoveryRegistry.registerTool(std::make_unique<ConflictCheckerTool>(
        *validator, recoveryTasks, recoveryCurrent, Schedule{}, now, recoveryStore));
    recoveryRegistry.allowTool("schedule_solver");
    recoveryRegistry.allowTool("conflict_checker");
    const auto recoveryResult = recoveryRegistry.execute("schedule_solver",
        R"({"operation":"recovery_preview","missed_session_id":"missed"})");
    const Json recovery = Json::parse(recoveryResult.message);
    check(recoveryResult.success && recovery["operation"] == "recovery_preview"
              && recovery["status"] == "Scheduled",
          "JSON command must invoke Recovery through Registry");
    check(recovery["proposed_schedule"]["study_sessions"].size() == 3
              && recoveryCurrent.studySessions.size() == 2
              && recovery["committed"] == false,
          "Recovery must remain a preview containing old and makeup sessions");
    check(recovery["unscheduled_tasks"].empty(),
          "Recovery missing-work report must concern only the requested task");
    check(recoveryRegistry.execute("conflict_checker", "{}").success,
          "Tool 7 must still validate the Recovery proposal from the shared store");

    const std::vector<std::string> invalidCommands{
        "{broken", "[]", R"({"operation":7})", R"({"operation":"commit"})",
        R"({"operation":"recovery_preview"})",
        R"({"operation":"recovery_preview","missed_session_id":7})",
        R"({"missed_session_id":"missed"})", R"({"unexpected":true})"
    };
    for (const auto& command : invalidCommands) {
        check(recoveryRegistry.execute("schedule_solver", "{}").success,
              "fixture must create a preview before checking stale-store cleanup");
        const auto invalid = recoveryRegistry.execute("schedule_solver", command);
        const Json error = Json::parse(invalid.message);
        check(!invalid.success && error["status"] == "NeedsConfirmation"
                  && error["error"]["code"] == "InvalidInput"
                  && error["committed"] == false,
              "bad commands must return structured errors and never commit");
        check(!recoveryStore->latestProposal.has_value(),
              "failed input must clear the previous proposal");
    }

    std::cout << "PASS: Tool 6 -> proposal store -> Tool 7; "
              << checks << " JSON/Recovery checks\n";
    return 0;
}
