#include "scheduler/scheduler.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

using namespace edu_schedule;
using namespace std::chrono_literals;

namespace {

TimePoint localTime(
    int year,
    unsigned month,
    unsigned day,
    int hour,
    int minute = 0
) {
    const std::chrono::sys_days localDay{
        std::chrono::year{year}
        / std::chrono::month{month}
        / std::chrono::day{day}
    };

    // Dữ liệu nhập là giờ Việt Nam UTC+07; TimePoint lưu mốc UTC tuyệt đối.
    return localDay
        + std::chrono::hours{hour}
        + std::chrono::minutes{minute}
        - 7h;
}

void check(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAILED: " << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

int minutes(const TimeSlot& slot) {
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::minutes>(
            slot.end - slot.start
        ).count()
    );
}

} // namespace

int main() {
    const TimePoint now = localTime(2026, 10, 29, 8);
    const TimePoint planningEnd = localTime(2026, 10, 30, 22);

    std::vector<Task> tasks{
        {
            "T1", "OOP design", "OOP",
            localTime(2026, 10, 29, 20),
            120, 120, Priority::High, TaskStatus::Todo, {}
        },
        {
            "T2", "AI exercises", "AI",
            localTime(2026, 10, 30, 18),
            90, 90, Priority::Mid, TaskStatus::Todo, {}
        },
        {
            "T3", "Database report", "DB",
            localTime(2026, 10, 30, 20),
            60, 60, Priority::Low, TaskStatus::Todo, {}
        },
        {
            "T4", "Implement OOP code", "OOP",
            localTime(2026, 10, 30, 21),
            120, 120, Priority::High, TaskStatus::Todo, {"T1"}
        },
        {
            "T5", "Review computer networks", "CN",
            std::nullopt,
            90, 90, Priority::Mid, TaskStatus::Todo, {}
        }
    };

    Schedule currentSchedule;
    currentSchedule.fixedEvents = {
        {
            "class-morning", "Morning class",
            {
                localTime(2026, 10, 29, 9),
                localTime(2026, 10, 29, 11)
            }
        },
        {
            "class-afternoon", "Afternoon class",
            {
                localTime(2026, 10, 29, 14),
                localTime(2026, 10, 29, 16)
            }
        }
    };

    auto validator = std::make_shared<ConstraintValidator>();
    auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
    Scheduler scheduler(validator, strategy);

    const SchedulingResult result = scheduler.createProposal({
        tasks,
        currentSchedule,
        now,
        planningEnd
    });

    check(
        result.status == SchedulingStatus::Scheduled,
        "all five tasks should be scheduled"
    );

    check(
        result.proposedSchedule.fixedEvents.size()
            == currentSchedule.fixedEvents.size(),
        "fixed events must be preserved"
    );

    std::unordered_map<TaskId, int> scheduledMinutes;

    for (const StudySession& session :
         result.proposedSchedule.studySessions) {
        check(session.time.isValid(), "session has invalid time range");
        check(session.time.start >= now, "session starts in the past");
        check(
            session.time.end <= planningEnd,
            "session exceeds planning end"
        );

        const auto taskIt = std::find_if(
            tasks.begin(),
            tasks.end(),
            [&](const Task& task) {
                return task.id == session.taskId;
            }
        );

        check(
            taskIt != tasks.end(),
            "session references an unknown task"
        );

        if (taskIt->deadline.has_value()) {
            check(
                session.time.end <= *taskIt->deadline,
                "session exceeds task deadline"
            );
        }

        for (const FixedEvent& event : currentSchedule.fixedEvents) {
            check(
                !session.time.overlaps(event.time),
                "session overlaps a fixed event"
            );
        }

        scheduledMinutes[session.taskId] += minutes(session.time);
    }

    const auto& sessions = result.proposedSchedule.studySessions;
    for (std::size_t i = 0; i < sessions.size(); ++i) {
        for (std::size_t j = i + 1; j < sessions.size(); ++j) {
            check(
                !sessions[i].time.overlaps(sessions[j].time),
                "two study sessions overlap"
            );
        }
    }

    for (const Task& task : tasks) {
        check(
            scheduledMinutes[task.id] == task.remainingMinutes,
            "task " + task.id + " has incorrect scheduled minutes"
        );
    }

    std::optional<TimePoint> t1End;
    std::optional<TimePoint> t4Start;
    for (const StudySession& session : sessions) {
        if (session.taskId == "T1") {
            t1End = t1End.has_value()
                ? std::max(*t1End, session.time.end)
                : session.time.end;
        }
        if (session.taskId == "T4") {
            t4Start = t4Start.has_value()
                ? std::min(*t4Start, session.time.start)
                : session.time.start;
        }
    }

    check(t1End.has_value(), "T1 has no session");
    check(t4Start.has_value(), "T4 has no session");
    check(
        *t4Start >= *t1End,
        "dependent task T4 starts before T1 finishes"
    );

    // TASK-19: chu trình A <-> B không thể được xếp lịch.
    std::vector<Task> cyclicTasks{
        {"A", "Task A", "OOP", std::nullopt, 30, 30,
         Priority::Mid, TaskStatus::Todo, {"B"}},
        {"B", "Task B", "OOP", std::nullopt, 30, 30,
         Priority::Mid, TaskStatus::Todo, {"A"}}
    };
    const SchedulingResult cycleResult = scheduler.createProposal({
        cyclicTasks, Schedule{}, now, planningEnd
    });
    check(cycleResult.status == SchedulingStatus::Infeasible,
          "cyclic dependency graph must be infeasible");
    check(std::any_of(cycleResult.reasons.begin(), cycleResult.reasons.end(),
                      [](const std::string& reason) {
                          return reason.find("cycle") != std::string::npos;
                      }),
          "cycle must be reported in failure reasons");

    const auto hasReason = [](const SchedulingResult& scheduling,
                              const std::string& text) {
        return std::any_of(scheduling.reasons.begin(), scheduling.reasons.end(),
            [&](const std::string& reason) {
                return reason.find(text) != std::string::npos;
            });
    };
    check(hasReason(result, "selected among ready tasks; score="),
          "successful schedules must explain task selection");
    check(hasReason(result, "slack minutes="),
          "priority explanation must include slack");

    std::vector<Task> shortHorizonTasks{
        {"SHORT", "Needs two hours", "OOP", now + 1h, 120, 120,
         Priority::High, TaskStatus::Todo, {}}
    };
    const Schedule emptySchedule;
    const auto partial = scheduler.createProposal({
        shortHorizonTasks, emptySchedule, now, now + 1h
    });
    check(partial.status == SchedulingStatus::PartiallyScheduled,
          "one free hour cannot cover two hours of work");
    int partialMinutes = 0;
    for (const auto& session : partial.proposedSchedule.studySessions) {
        partialMinutes += minutes(session.time);
        check(session.time.end <= *shortHorizonTasks[0].deadline,
              "partial schedule must respect official deadline");
    }
    check(partialMinutes == 60, "partial schedule should retain 60 valid minutes");
    check(hasReason(partial, "Task SHORT still needs 60 minutes"),
          "partial result must identify task and missing minutes");
    check(shortHorizonTasks[0].deadline == now + 1h
              && shortHorizonTasks[0].remainingMinutes == 120
              && emptySchedule.studySessions.empty(),
          "proposal must not mutate task or input schedule");

    Schedule fullCalendar;
    fullCalendar.fixedEvents.push_back({"BUSY", "Class", {now, now + 1h}});
    const auto impossible = scheduler.createProposal({
        shortHorizonTasks, fullCalendar, now, now + 1h
    });
    check(impossible.status == SchedulingStatus::Infeasible,
          "fully occupied horizon must be infeasible");
    check(impossible.proposedSchedule.studySessions.empty()
              && impossible.proposedSchedule.fixedEvents.size() == 1,
          "infeasible proposal must preserve fixed event");
    check(hasReason(impossible, "Task SHORT still needs 120 minutes"),
          "infeasible result must identify missing work");

    std::vector<Task> existingTasks{
        {"KEEP", "Keep planned work", "OOP", now + 2h, 120, 120,
         Priority::Mid, TaskStatus::Todo, {}}
    };
    Schedule existingSchedule;
    existingSchedule.studySessions.push_back({
        "existing", "KEEP", {now, now + 30min}, true, SessionStatus::Planned
    });
    const auto kept = scheduler.createProposal({
        existingTasks, existingSchedule, now, now + 2h
    });
    check(kept.status == SchedulingStatus::Scheduled,
          "retained 30 minutes plus 90 new minutes should complete task");
    int totalMinutes = 0;
    int newMinutes = 0;
    for (const auto& session : kept.proposedSchedule.studySessions) {
        totalMinutes += minutes(session.time);
        if (session.id != "existing") {
            newMinutes += minutes(session.time);
        }
    }
    check(totalMinutes == 120 && newMinutes == 90,
          "retained Planned minutes must not be scheduled twice");
    check(existingSchedule.studySessions.size() == 1,
          "creating proposal must not commit new sessions");

    // Priority ranks only ready tasks: C first, then prerequisite A, then B.
    std::vector<Task> priorityTasks{
        {"B", "High dependent", "OOP", std::nullopt, 30, 30,
         Priority::High, TaskStatus::Todo, {"A"}},
        {"A", "Low prerequisite", "OOP", std::nullopt, 30, 30,
         Priority::Low, TaskStatus::Todo, {}},
        {"C", "Independent medium", "OOP", std::nullopt, 30, 30,
         Priority::Mid, TaskStatus::Todo, {}}
    };
    const auto ranked = scheduler.createProposal({
        priorityTasks, emptySchedule, now, now + 3h
    });
    check(ranked.status == SchedulingStatus::Scheduled,
          "priority fixture should be fully scheduled");
    std::unordered_map<TaskId, TimePoint> starts;
    for (const auto& session : ranked.proposedSchedule.studySessions) {
        starts.emplace(session.taskId, session.time.start);
    }
    check(starts.size() == 3 && starts.at("C") < starts.at("A")
              && starts.at("A") < starts.at("B"),
          "high priority cannot override dependency readiness");

    std::cout
        << "PASS: five tasks scheduled without overlap\n"
        << "Created sessions: " << sessions.size() << '\n'
        << "PASS: explanations, partial/infeasible results, retained work and priority\n";

    return EXIT_SUCCESS;
}
