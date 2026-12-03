#include "scheduler/constraint_validator.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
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

bool hasCode(const ValidationResult& result, ConstraintViolationCode code) {
    return std::any_of(result.violations.begin(), result.violations.end(),
        [code](const ConstraintViolation& violation) {
            return violation.code == code;
        });
}
} // namespace

int main() {
    // 01:00 UTC = 08:00 Viet Nam.
    const TimePoint now = sys_days{2026y/November/27} + 1h;
    ConstraintValidator validator;
    std::vector<Task> tasks{{"T1", "OOP", "OOP", now + 48h,
        120, 120, Priority::Mid, TaskStatus::Todo, {}}};
    const StudySession session{
        "S1", "T1", {now + 1h, now + 2h}, false, SessionStatus::Planned};
    Schedule base;
    base.studySessions.push_back(session);

    const auto validate = [&](const Schedule& proposal, const Schedule& current) {
        return validator.validateSchedule(proposal, current, tasks, now);
    };
    check(validate(base, Schedule{}).isValid(), "valid new session");
    check(validate(base, base).isValid(), "unchanged existing session");

    Schedule proposal = base;
    proposal.studySessions[0].time = {now - 1h, now};
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::StartsInPast),
        "new session cannot start in past");
    proposal.studySessions[0].time = {now, now};
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::InvalidTimeRange),
        "zero duration rejected");

    proposal = base;
    proposal.studySessions[0].time = {now + 15h, now + 16h};
    check(hasCode(validate(proposal, base), ConstraintViolationCode::OutsideStudyWindow),
        "same-ID change outside study window rejected");
    proposal.studySessions[0].time = {now + 13h, now + 14h};
    check(validate(proposal, Schedule{}).isValid(), "ending exactly at 22:00 allowed");
    proposal.studySessions[0].time.end += 1s;
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::OutsideStudyWindow),
        "ending one second after 22:00 rejected");

    proposal = base;
    tasks[0].deadline = now + 90min;
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::EndsAfterDeadline),
        "deadline enforced");
    tasks[0].deadline = now + 48h;
    tasks[0].remainingMinutes = 121;
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::InvalidTaskDuration),
        "inconsistent task duration rejected");
    tasks[0].remainingMinutes = 120;

    Schedule current;
    current.fixedEvents.push_back({"F1", "Class", {now, now + 1h}});
    proposal = base;
    proposal.fixedEvents = current.fixedEvents;
    check(validate(proposal, current).isValid(), "adjacent fixed event allowed");
    proposal.studySessions[0].time = {now + 30min, now + 90min};
    check(hasCode(validate(proposal, current), ConstraintViolationCode::OverlapsFixedEvent),
        "fixed-event overlap rejected");
    proposal = current;
    proposal.fixedEvents[0].time.end += 1h;
    check(hasCode(validate(proposal, current), ConstraintViolationCode::FixedEventModified),
        "fixed event cannot move");
    check(hasCode(validate(Schedule{}, current), ConstraintViolationCode::FixedEventModified),
        "fixed event cannot disappear");

    current = base;
    current.studySessions[0].isLocked = true;
    proposal = current;
    proposal.studySessions[0].time.start += 30min;
    check(hasCode(validate(proposal, current), ConstraintViolationCode::LockedSessionModified),
        "locked session cannot change");
    check(hasCode(validate(Schedule{}, current), ConstraintViolationCode::LockedSessionModified),
        "locked session cannot disappear");

    proposal = base;
    proposal.studySessions.push_back({"S2", "T1", {now + 90min, now + 150min},
        false, SessionStatus::Planned});
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::OverlapsStudySession),
        "study-session overlap rejected");
    proposal = base;
    proposal.studySessions.push_back(session);
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::DuplicateId),
        "duplicate session ID rejected");
    proposal = base;
    proposal.studySessions[0].taskId = "missing";
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::MissingTask),
        "missing session task rejected");

    current = base;
    current.studySessions[0].time = {now - 2h, now - 1h};
    current.studySessions[0].status = SessionStatus::Completed;
    check(validate(current, current).isValid(), "completed history preserved");
    current = base;
    current.studySessions[0].status = SessionStatus::Missed;
    proposal = current;
    proposal.studySessions.push_back({"replacement", "T1", session.time,
        false, SessionStatus::Planned});
    check(validate(proposal, current).isValid(), "missed session does not occupy time");

    auto invalidTasks = tasks;
    invalidTasks[0].id.clear();
    check(hasCode(validator.validateDependencies(invalidTasks), ConstraintViolationCode::InvalidTaskId),
        "empty task ID rejected");
    invalidTasks = tasks;
    invalidTasks.push_back(tasks[0]);
    check(hasCode(validator.validateDependencies(invalidTasks), ConstraintViolationCode::DuplicateId),
        "duplicate task ID rejected");
    invalidTasks = tasks;
    invalidTasks[0].dependencies = {"missing"};
    check(hasCode(validator.validateDependencies(invalidTasks), ConstraintViolationCode::MissingDependency),
        "missing dependency rejected");

    tasks = {
        {"A", "Prerequisite", "OOP", now + 12h, 180, 120,
         Priority::Mid, TaskStatus::Todo, {}},
        {"B", "Dependent", "OOP", now + 12h, 60, 60,
         Priority::Mid, TaskStatus::Todo, {"A"}}
    };
    proposal = Schedule{};
    proposal.studySessions.push_back({"SB", "B", {now + 3h, now + 4h},
        false, SessionStatus::Planned});
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::DependencyOrderViolation),
        "unscheduled prerequisite rejected");
    proposal.studySessions.push_back({"SA", "A", {now + 1h, now + 2h},
        false, SessionStatus::Planned});
    check(hasCode(validate(proposal, Schedule{}), ConstraintViolationCode::DependencyOrderViolation),
        "partly scheduled prerequisite rejected");
    current = Schedule{};
    current.studySessions.push_back({"HA", "A", {now - 2h, now - 1h},
        false, SessionStatus::Completed});
    proposal.studySessions.push_back(current.studySessions[0]);
    check(hasCode(validate(proposal, current), ConstraintViolationCode::DependencyOrderViolation),
        "completed history not counted toward remaining minutes");
    proposal.studySessions[1].time.end = now + 3h;
    check(validate(proposal, current).isValid(), "fully scheduled prerequisite accepted");
    proposal.studySessions[0].time = {now, now + 1h};
    check(hasCode(validate(proposal, current), ConstraintViolationCode::DependencyOrderViolation),
        "dependent cannot start first");
    tasks[0].status = TaskStatus::Done;
    proposal = Schedule{};
    proposal.studySessions.push_back({"SB", "B", {now + 1h, now + 2h},
        false, SessionStatus::Planned});
    check(validate(proposal, Schedule{}).isValid(), "Done prerequisite needs no sessions");
    tasks[0].status = TaskStatus::Todo;
    tasks[0].dependencies = {"B"};
    check(hasCode(validator.validateDependencies(tasks), ConstraintViolationCode::DependencyCycle),
        "dependency cycle rejected");

    tasks = {
        {"A", "Prerequisite", "OOP", now + 12h, 120, 60,
         Priority::Mid, TaskStatus::InProgress, {}},
        {"B", "Dependent", "OOP", now + 12h, 120, 60,
         Priority::Mid, TaskStatus::InProgress, {"A"}}
    };
    current = Schedule{};
    current.studySessions = {
        {"history-a", "A", {now - 2h, now - 1h}, false, SessionStatus::Completed},
        {"history-b", "B", {now - 1h, now}, false, SessionStatus::Completed}
    };
    proposal = current;
    proposal.studySessions.push_back({"future-a", "A", {now, now + 1h},
        false, SessionStatus::Planned});
    proposal.studySessions.push_back({"future-b", "B", {now + 1h, now + 2h},
        false, SessionStatus::Planned});
    check(validate(proposal, current).isValid(),
        "completed dependent history must not block correctly ordered future work");

    tasks[0].remainingMinutes = 0;
    proposal.studySessions.erase(proposal.studySessions.begin() + 2);
    check(validate(proposal, current).isValid(),
        "a prerequisite with zero remaining work needs no future allocation");

    tasks[0].remainingMinutes = 60;
    proposal.studySessions.push_back({"future-a", "A", {now, now + 1h},
        false, SessionStatus::Planned});
    for (const TaskStatus unavailable : {TaskStatus::Blocked, TaskStatus::Cancelled}) {
        tasks[0].status = unavailable;
        check(hasCode(validate(proposal, current), ConstraintViolationCode::DependencyOrderViolation),
            "Planned time cannot satisfy a blocked or cancelled prerequisite");
    }

    tasks = {{"T1", "Retained work", "OOP", now + 12h, 120, 120,
        Priority::Mid, TaskStatus::Todo, {}}};
    current = base;
    current.fixedEvents.push_back({"conflicting-class", "Class",
        {now + 90min, now + 150min}});
    check(hasCode(validate(current, current), ConstraintViolationCode::OverlapsFixedEvent),
        "retained future work must still be checked against fixed events");
    current = base;
    tasks[0].deadline = now + 90min;
    check(hasCode(validate(current, current), ConstraintViolationCode::EndsAfterDeadline),
        "retained future work must still respect the current deadline");

    tasks[0].deadline = now + 12h;
    current.studySessions[0].time = {now, now + 1h};
    check(validator.validateSchedule(current, current, tasks, now + 30min).isValid(),
        "unchanged in-progress session may have started before now");

    DailyStudyWindow midnightWindow;
    midnightWindow.end = 24h;
    ConstraintValidator midnightValidator(midnightWindow);
    Task midnightTask{"M", "Late study", "OOP", now + 48h,
        60, 60, Priority::Mid, TaskStatus::Todo, {}};
    StudySession midnightSession{"SM", "M", {now + 15h, now + 16h},
        false, SessionStatus::Planned};
    check(midnightValidator.validateStudySession(
        midnightSession, Schedule{}, midnightTask, now).isValid(),
        "configured window may end exactly at midnight");

    std::cout << "PASS: " << checks << " validator checks\n";
}
