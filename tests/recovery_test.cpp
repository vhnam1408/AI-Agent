#include "scheduler/scheduler.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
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

int newMinutes(const SchedulingResult& result, const Schedule& current,
               const TaskId& expectedTask) {
    int total = 0;
    for (const auto& session : result.proposedSchedule.studySessions) {
        const bool existed = std::any_of(current.studySessions.begin(),
            current.studySessions.end(), [&](const auto& old) {
                return old.id == session.id;
            });
        if (!existed) {
            check(session.taskId == expectedTask,
                  "Recovery must not schedule unrelated work");
            total += static_cast<int>(duration_cast<minutes>(
                session.time.end - session.time.start).count());
        }
    }
    return total;
}
} // namespace

int main() {
    const TimePoint now = sys_days{2026y/November/27} + 1h;
    auto validator = std::make_shared<ConstraintValidator>();
    auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
    Scheduler scheduler(validator, strategy);
    std::vector<Task> tasks{
        {"T1", "Recover OOP", "OOP", now + 4h, 120, 60,
         Priority::Mid, TaskStatus::Todo, {}},
        {"T2", "Other unfinished work", "AI", now + 8h, 120, 120,
         Priority::High, TaskStatus::Todo, {}}
    };
    Schedule current;
    current.fixedEvents.push_back({"class", "Class", {now, now + 30min}});
    current.studySessions = {
        {"missed", "T1", {now - 1h, now}, false, SessionStatus::Missed},
        {"locked-other", "T2", {now + 1h, now + 2h}, true, SessionStatus::Planned}
    };
    const auto recovered = scheduler.createRecoveryProposal({
        tasks, current, "missed", now, now + 4h
    });
    if (recovered.status != SchedulingStatus::Scheduled) {
        for (const auto& reason : recovered.reasons) {
            std::cerr << reason << '\n';
        }
    }
    check(recovered.status == SchedulingStatus::Scheduled,
          "Recovery must support sessions belonging to other tasks");
    check(newMinutes(recovered, current, "T1") == 60,
          "recover remaining minutes without adding missed minutes twice");
    check(validator->validateSchedule(recovered.proposedSchedule, current, tasks, now).isValid(),
          "complete Recovery preview must pass real task validation");
    check(validator->validateProtectedEntriesUnchanged(
        current, recovered.proposedSchedule).isValid(),
        "fixed and locked entries must be unchanged");
    const auto missed = std::find_if(recovered.proposedSchedule.studySessions.begin(),
        recovered.proposedSchedule.studySessions.end(), [](const auto& session) {
            return session.id == "missed";
        });
    check(missed != recovered.proposedSchedule.studySessions.end()
              && missed->status == SessionStatus::Missed
              && missed->time.start == now - 1h && missed->time.end == now,
          "missed session must remain unchanged as history");
    check(current.studySessions.size() == 2 && tasks[0].remainingMinutes == 60
              && tasks[0].deadline == now + 4h,
          "preview must not commit or change official deadline or progress");

    Schedule retained = current;
    retained.studySessions.push_back({"kept-target", "T1",
        {now + 3h, now + 3h + 30min}, true, SessionStatus::Planned});
    const auto partlyCovered = scheduler.createRecoveryProposal({
        tasks, retained, "missed", now, now + 4h
    });
    check(partlyCovered.status == SchedulingStatus::Scheduled
              && newMinutes(partlyCovered, retained, "T1") == 30,
          "retained target session must reduce newly recovered minutes");
    const auto repeat = scheduler.createRecoveryProposal({
        tasks, recovered.proposedSchedule, "missed", now, now + 4h
    });
    check(repeat.status == SchedulingStatus::Scheduled
              && newMinutes(repeat, recovered.proposedSchedule, "T1") == 0,
          "repeating Recovery on an already covered preview must not duplicate work");

    const auto invalidId = scheduler.createRecoveryProposal({
        tasks, current, "unknown", now, now + 4h
    });
    check(invalidId.status == SchedulingStatus::Infeasible,
          "missing missed-session ID must fail");
    const auto notMissed = scheduler.createRecoveryProposal({
        tasks, current, "locked-other", now, now + 4h
    });
    check(notMissed.status == SchedulingStatus::Infeasible,
          "Recovery must reject a session that is not Missed");

    std::vector<Task> urgentTasks{
        {"T1", "Urgent recovery", "OOP", now + 1h, 120, 120,
         Priority::High, TaskStatus::Todo, {}}
    };
    Schedule urgent;
    urgent.studySessions.push_back(current.studySessions[0]);
    const auto partial = scheduler.createRecoveryProposal({
        urgentTasks, urgent, "missed", now, now + 4h
    });
    check(partial.status == SchedulingStatus::PartiallyScheduled
              && newMinutes(partial, urgent, "T1") == 60,
          "Recovery must report partial work before the unchanged deadline");
    check(urgentTasks[0].deadline == now + 1h,
          "Recovery may not extend an official deadline");
    urgent.fixedEvents.push_back({"busy", "Busy", {now, now + 1h}});
    const auto impossible = scheduler.createRecoveryProposal({
        urgentTasks, urgent, "missed", now, now + 4h
    });
    check(impossible.status == SchedulingStatus::Infeasible
              && newMinutes(impossible, urgent, "T1") == 0,
          "fully occupied time before deadline must not produce invalid makeup work");
    urgentTasks[0].deadline = now - 1min;
    check(scheduler.createRecoveryProposal({
        urgentTasks, urgent, "missed", now, now + 4h
    }).status == SchedulingStatus::Infeasible, "expired deadline must stay expired");

    tasks[0].dependencies = {"T2"};
    tasks[1].remainingMinutes = 60;
    const auto dependentRecovery = scheduler.createRecoveryProposal({
        tasks, current, "missed", now, now + 4h
    });
    check(dependentRecovery.status == SchedulingStatus::Scheduled,
          "Recovery may follow a prerequisite fully covered by Planned work");
    for (const auto& session : dependentRecovery.proposedSchedule.studySessions) {
        if (session.taskId == "T1" && session.status == SessionStatus::Planned) {
            check(session.time.start >= now + 2h,
                  "makeup session must start after prerequisite finishes");
        }
    }
    tasks[1].remainingMinutes = 120;
    const auto unfinishedDependency = scheduler.createRecoveryProposal({
        tasks, current, "missed", now, now + 4h
    });
    check(unfinishedDependency.status == SchedulingStatus::Infeasible,
          "Recovery must reject a partly scheduled prerequisite");

    const std::vector<Task> historyTasks{
        {"A", "Prerequisite", "OOP", now + 4h, 60, 60,
         Priority::Mid, TaskStatus::Todo, {}},
        {"B", "Recover dependent", "OOP", now + 4h, 120, 60,
         Priority::Mid, TaskStatus::InProgress, {"A"}}
    };
    Schedule historySchedule;
    historySchedule.studySessions = {
        {"history-b", "B", {now - 2h, now - 1h}, false, SessionStatus::Completed},
        {"missed-b", "B", {now - 1h, now}, false, SessionStatus::Missed},
        {"planned-a", "A", {now, now + 1h}, true, SessionStatus::Planned}
    };
    const auto historyRecovery = scheduler.createRecoveryProposal({
        historyTasks, historySchedule, "missed-b", now, now + 4h
    });
    check(historyRecovery.status == SchedulingStatus::Scheduled
              && newMinutes(historyRecovery, historySchedule, "B") == 60,
          "completed history of the dependent must not prevent valid Recovery");
    const auto historyProposal = scheduler.createProposal({
        historyTasks, historySchedule, now, now + 4h
    });
    check(historyProposal.status == SchedulingStatus::Scheduled,
          "normal scheduling must also accept completed dependent history");

    check(scheduler.createRecoveryProposal({
        historyTasks, historySchedule, "missed-b", now, now
    }).status == SchedulingStatus::Infeasible,
          "Recovery must reject a nonpositive planning horizon");
    const std::vector<Task> missingTarget{historyTasks.front()};
    check(scheduler.createRecoveryProposal({
        missingTarget, historySchedule, "missed-b", now, now + 4h
    }).status == SchedulingStatus::Infeasible,
          "Recovery must reject a Missed session whose task does not exist");
    for (const TaskStatus unavailable : {
        TaskStatus::Done, TaskStatus::Cancelled, TaskStatus::Blocked
    }) {
        auto unavailableTasks = historyTasks;
        unavailableTasks[1].status = unavailable;
        check(scheduler.createRecoveryProposal({
            unavailableTasks, historySchedule, "missed-b", now, now + 4h
        }).status == SchedulingStatus::Infeasible,
              "Recovery must not allocate work for an ineligible task status");
    }
    auto noDeadlineTasks = historyTasks;
    noDeadlineTasks[1].deadline.reset();
    const auto noDeadlineRecovery = scheduler.createRecoveryProposal({
        noDeadlineTasks, historySchedule, "missed-b", now, now + 4h
    });
    check(noDeadlineRecovery.status == SchedulingStatus::Scheduled
              && newMinutes(noDeadlineRecovery, historySchedule, "B") == 60
              && !noDeadlineTasks[1].deadline.has_value(),
          "Recovery without a deadline must use the horizon without inventing a deadline");

    std::cout << "PASS: " << checks << " Recovery checks\n";
}
