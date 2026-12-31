// JSON API entry point cho Web UI (ai_agent --api --db <path> --workspace <path>):
// Toàn bộ nghiệp vụ (TaskRepository SQLite, Scheduler, ConstraintValidator, Recovery,
// ConflictChecker, ICSExporter, MemoryTool, TaskDecomposer, SkillLoader, AgentLoop,
// DeadlineExtractor, OllamaClient) chạy 100% bằng mã C++.
#include "agent/agent_cli.h"
#include "agent/agent_loop.h"
#include "agent/deadline_extractor.h"
#include "agent/SkillLoader.h"
#include "agent/ToolRegistry.h"
#include "client/ollama_client.h"
#include "harness/environment.h"
#include "models/TaskRepository.h"
#include "scheduler/constraint_validator.h"
#include "scheduler/priority_strategy.h"
#include "scheduler/scheduler.h"
#include "tools/calculator_tool.h"
#include "tools/ConflictCheckerTool.h"
#include "tools/exec_tool.h"
#include "tools/file_tool.h"
#include "tools/ics_exporter_tool.h"
#include "tools/ScheduleProposalStore.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/task_decomposer.h"
#include "tools/task_management_tool.h"
#include "tools/TaskLookupTool.h"
#include "tools/web_search_tool.h"
#ifdef EDUSCHEDULE_HAS_SQLITE
#include "models/sqlite_task_repository.h"
#include "tools/memory_tool.h"
#endif

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <format>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace edu_schedule {
namespace {

using Json = nlohmann::json;
using namespace std::chrono;

std::filesystem::path pathFromUtf8(std::string_view text) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

std::string pathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

long long tpToSec(TimePoint tp) noexcept {
    return duration_cast<seconds>(tp.time_since_epoch()).count();
}

TimePoint secToTp(long long sec) noexcept {
    return TimePoint{duration_cast<TimePoint::duration>(seconds{sec})};
}

std::string priorityToStr(Priority p) {
    switch (p) {
    case Priority::Low:  return "Low";
    case Priority::Mid:  return "Mid";
    case Priority::High: return "High";
    }
    return "Mid";
}

Priority strToPriority(std::string_view s) {
    if (s == "Low" || s == "low") return Priority::Low;
    if (s == "High" || s == "high") return Priority::High;
    return Priority::Mid;
}

std::string taskStatusToStr(TaskStatus s) {
    switch (s) {
    case TaskStatus::Todo:       return "Todo";
    case TaskStatus::InProgress: return "InProgress";
    case TaskStatus::Done:       return "Done";
    case TaskStatus::Blocked:    return "Blocked";
    case TaskStatus::Cancelled:  return "Cancelled";
    }
    return "Todo";
}

TaskStatus strToTaskStatus(std::string_view s) {
    if (s == "InProgress" || s == "In-Progress") return TaskStatus::InProgress;
    if (s == "Done") return TaskStatus::Done;
    if (s == "Blocked") return TaskStatus::Blocked;
    if (s == "Cancelled") return TaskStatus::Cancelled;
    return TaskStatus::Todo;
}

std::string sessionStatusToStr(SessionStatus s) {
    switch (s) {
    case SessionStatus::Planned:   return "Planned";
    case SessionStatus::Completed: return "Completed";
    case SessionStatus::Missed:    return "Missed";
    case SessionStatus::Cancelled: return "Cancelled";
    }
    return "Planned";
}

SessionStatus strToSessionStatus(std::string_view s) {
    if (s == "Completed") return SessionStatus::Completed;
    if (s == "Missed")    return SessionStatus::Missed;
    if (s == "Cancelled") return SessionStatus::Cancelled;
    return SessionStatus::Planned;
}

std::string schedulingStatusToStr(SchedulingStatus s) {
    switch (s) {
    case SchedulingStatus::Scheduled:          return "Scheduled";
    case SchedulingStatus::PartiallyScheduled: return "PartiallyScheduled";
    case SchedulingStatus::Infeasible:         return "Infeasible";
    case SchedulingStatus::NeedsConfirmation:  return "NeedsConfirmation";
    }
    return "NeedsConfirmation";
}

Json taskToJson(const Task& t) {
    return {
        {"id", t.id},
        {"title", t.title},
        {"course_id", t.courseId},
        {"priority", priorityToStr(t.priority)},
        {"status", taskStatusToStr(t.status)},
        {"estimated_minutes", t.estimatedMinutes},
        {"deadline_only", t.deadlineOnly},
        {"remaining_minutes", t.remainingMinutes},
        {"deadline_utc_seconds", t.deadline ? Json(tpToSec(*t.deadline)) : Json(nullptr)},
        {"dependencies", t.dependencies}
    };
}

Task jsonToTask(const Json& j) {
    Task t;
    t.id = j.at("id").get<std::string>();
    t.title = j.at("title").get<std::string>();
    t.courseId = j.value("course_id", std::string{});
    t.priority = strToPriority(j.value("priority", "Mid"));
    t.status = strToTaskStatus(j.value("status", "Todo"));
    t.estimatedMinutes = j.value("estimated_minutes", 60);
    t.remainingMinutes = j.value("remaining_minutes", t.estimatedMinutes);
    if (j.contains("deadline_utc_seconds") && j["deadline_utc_seconds"].is_number_integer()) {
        t.deadline = secToTp(j["deadline_utc_seconds"].get<long long>());
    }
    if (j.contains("dependencies") && j["dependencies"].is_array()) {
        for (const auto& d : j["dependencies"]) {
            if (d.is_string() && !d.get<std::string>().empty()) {
                t.dependencies.push_back(d.get<std::string>());
            }
        }
    }
    t.deadlineOnly = j.value("deadline_only", t.estimatedMinutes==0 && t.deadline.has_value());
    return t;
}

Json scheduleToJson(const Schedule& s, const std::unordered_map<std::string, std::string>& recoveryLinks = {}) {
    Json fes = Json::array();
    for (const auto& fe : s.fixedEvents) {
        fes.push_back({
            {"id", fe.id},
            {"title", fe.title},
            {"start_utc_seconds", tpToSec(fe.time.start)},
            {"end_utc_seconds", tpToSec(fe.time.end)}
        });
    }
    Json sss = Json::array();
    for (const auto& ss : s.studySessions) {
        Json item = {
            {"id", ss.id},
            {"task_id", ss.taskId},
            {"start_utc_seconds", tpToSec(ss.time.start)},
            {"end_utc_seconds", tpToSec(ss.time.end)},
            {"is_locked", ss.isLocked},
            {"status", sessionStatusToStr(ss.status)}
        };
        if (const auto it = recoveryLinks.find(ss.id); it != recoveryLinks.end()) {
            item["recovered_from_session_id"] = it->second;
        }
        sss.push_back(std::move(item));
    }
    return {{"fixed_events", std::move(fes)}, {"study_sessions", std::move(sss)}};
}

Schedule jsonToSchedule(const Json& j) {
    Schedule sch;
    if (j.contains("fixed_events") && j["fixed_events"].is_array()) {
        for (const auto& fe : j["fixed_events"]) {
            sch.fixedEvents.push_back(FixedEvent{
                fe.at("id").get<std::string>(),
                fe.at("title").get<std::string>(),
                TimeSlot{
                    secToTp(fe.at("start_utc_seconds").get<long long>()),
                    secToTp(fe.at("end_utc_seconds").get<long long>())
                }
            });
        }
    }
    if (j.contains("study_sessions") && j["study_sessions"].is_array()) {
        for (const auto& ss : j["study_sessions"]) {
            sch.studySessions.push_back(StudySession{
                ss.at("id").get<std::string>(),
                ss.at("task_id").get<std::string>(),
                TimeSlot{
                    secToTp(ss.at("start_utc_seconds").get<long long>()),
                    secToTp(ss.at("end_utc_seconds").get<long long>())
                },
                ss.value("is_locked", false),
                strToSessionStatus(ss.value("status", "Planned"))
            });
        }
    }
    return sch;
}

Json windowToJson(const DailyStudyWindow& w) {
    return {
        {"start_minutes", w.start.count()},
        {"end_minutes", w.end.count()},
        {"utc_offset_minutes", w.utcOffset.count()},
        {"max_daily_study_minutes", w.maxDailyStudyMinutes
            ? Json(w.maxDailyStudyMinutes->count())
            : Json(nullptr)}
    };
}

DailyStudyWindow jsonToWindow(const Json& j, const DailyStudyWindow& fallback) {
    DailyStudyWindow w = fallback;
    if (!j.is_object()) return w;
    if (j.contains("start_minutes") && j["start_minutes"].is_number_integer()) {
        w.start = minutes{j["start_minutes"].get<int>()};
    }
    if (j.contains("end_minutes") && j["end_minutes"].is_number_integer()) {
        w.end = minutes{j["end_minutes"].get<int>()};
    }
    if (j.contains("utc_offset_minutes") && j["utc_offset_minutes"].is_number_integer()) {
        w.utcOffset = minutes{j["utc_offset_minutes"].get<int>()};
    }
    if (j.contains("max_daily_study_minutes")) {
        if (j["max_daily_study_minutes"].is_null()) {
            w.maxDailyStudyMinutes = std::nullopt;
        } else if (j["max_daily_study_minutes"].is_number_integer()) {
            w.maxDailyStudyMinutes = minutes{j["max_daily_study_minutes"].get<int>()};
        }
    }
    if (w.end <= w.start) {
        throw std::invalid_argument("Giờ kết thúc phải lớn hơn giờ bắt đầu.");
    }
    if (!w.isValid()) {
        throw std::invalid_argument("Khung gio hoc hoac max_daily_study_minutes khong hop le.");
    }
    return w;
}

Json violationsToJson(const ValidationResult& vr) {
    Json arr = Json::array();
    for (const auto& v : vr.violations) {
        arr.push_back({
            {"message", v.message},
            {"task_id", v.taskId ? Json(*v.taskId) : Json(nullptr)},
            {"session_id", v.sessionId ? Json(*v.sessionId) : Json(nullptr)}
        });
    }
    return arr;
}

// Manual calendar edits must not be blocked by an unrelated, already-invalid
// part of a saved schedule (e.g. a daily quota was lowered after scheduling).
// The Validator still checks the entire candidate; only unchanged violations
// outside the selected operation are ignored. Scheduler commits remain strict.
const Task* calendarTask(const std::vector<Task>& tasks, std::string_view id) {
    const auto it = std::ranges::find_if(tasks, [&](const Task& t) { return t.id == id; });
    return it == tasks.end() ? nullptr : &*it;
}

bool occupiesCalendar(const StudySession& s) {
    return s.status == SessionStatus::Planned || s.status == SessionStatus::Completed;
}

const Task* violatedPrerequisite(const ConstraintViolation& v, const std::vector<Task>& tasks) {
    if (!v.taskId) return nullptr;
    const auto* task = calendarTask(tasks, *v.taskId);
    if (!task) return nullptr;
    // Match the Validator's exact dependency violation identity, not a
    // substring of a task ID (IDs may themselves contain spaces).
    for (const auto& id : task->dependencies) {
        if (v.message == "Task " + task->id + " depends on task " + id
            + " which is not fully scheduled before it") return calendarTask(tasks, id);
    }
    return nullptr;
}

ValidationResult validateManualChange(
    const ConstraintValidator& cv, const Schedule& candidate, const Schedule& current,
    const std::vector<Task>& tasks, const std::vector<Task>& oldTasks, TimePoint now,
    std::string_view sessionId = {}, std::string_view changedTaskId = {}) {
    const auto after = cv.validateSchedule(candidate, current, tasks, now);
    if (after.isValid()) return after;
    const auto before = cv.validateSchedule(current, current, oldTasks, now);
    ValidationResult result;
    for (const auto& v : after.violations) {
        const bool selectedSession = !sessionId.empty() && v.sessionId && *v.sessionId == sessionId;
        const auto* prerequisite = v.code == ConstraintViolationCode::DependencyOrderViolation
            ? violatedPrerequisite(v, tasks) : nullptr;
        const bool relatedDependency = v.code == ConstraintViolationCode::DependencyOrderViolation
            && !changedTaskId.empty()
            && ((v.taskId && *v.taskId == changedTaskId)
                || (prerequisite && prerequisite->id == changedTaskId));
        const bool alreadyPresent = std::ranges::any_of(before.violations, [&](const auto& b) {
            return b.code == v.code && b.taskId == v.taskId && b.sessionId == v.sessionId
                && b.message == v.message;
        });
        if (selectedSession || relatedDependency || !alreadyPresent) result.add(v);
    }
    // Put violations of the actual target first instead of an indirect duplicate
    // overlap report referring to the other session.
    if (!sessionId.empty()) {
        const auto order = [&](const auto& v) {
            const bool selected=v.sessionId && *v.sessionId==sessionId;
            using C=ConstraintViolationCode;
            // A visible collision is more actionable than its secondary
            // quota excess. Both violations are still returned to the client.
            const int priority = v.code==C::OverlapsFixedEvent || v.code==C::OverlapsStudySession ? 0
                : v.code==C::DailyStudyLimitExceeded ? 2 : 1;
            return (selected?0:10)+priority;
        };
        std::stable_sort(result.violations.begin(),result.violations.end(),
            [&](const auto& a,const auto& b){return order(a)<order(b);});
    }
    return result;
}

std::string calendarClock(minutes value) {
    std::ostringstream out;
    out << std::setfill('0') << std::setw(2) << value.count() / 60
        << ':' << std::setw(2) << value.count() % 60;
    return out.str();
}

std::string calendarDateTime(TimePoint time, const DailyStudyWindow& win) {
    const auto local = time + win.utcOffset;
    const auto day = floor<days>(local);
    const year_month_day date{day};
    std::ostringstream out;
    out << calendarClock(duration_cast<minutes>(local - day)) << ' '
        << std::setfill('0') << std::setw(2) << unsigned(date.day()) << '/'
        << std::setw(2) << unsigned(date.month()) << '/' << int(date.year());
    return out.str();
}

std::string calendarRange(const TimeSlot& slot, const DailyStudyWindow& win) {
    return calendarDateTime(slot.start,win) + " – " + calendarDateTime(slot.end,win);
}

std::string calendarTaskTitle(const std::vector<Task>& tasks, std::string_view id) {
    const auto* task = calendarTask(tasks,id);
    return task ? task->title : "buổi tự học";
}

std::string calendarViolationMessage(const ConstraintViolation& v, const Schedule& schedule,
    const std::vector<Task>& tasks, const DailyStudyWindow& win) {
    const auto it = std::ranges::find_if(schedule.studySessions, [&](const auto& s) {
        return v.sessionId && s.id == *v.sessionId;
    });
    const StudySession* ss = it == schedule.studySessions.end() ? nullptr : &*it;
    const Task* task = v.taskId ? calendarTask(tasks,*v.taskId) : nullptr;
    using C = ConstraintViolationCode;
    switch (v.code) {
    case C::OverlapsFixedEvent:
        if (ss) for (const auto& event : schedule.fixedEvents) {
            if (ss->time.overlaps(event.time) && v.message == "Study session overlaps fixed event " + event.id)
                return "Khung giờ " + calendarRange(ss->time,win) + " trùng lịch cố định “"
                    + event.title + "” (" + calendarRange(event.time,win) + "). Hãy chọn giờ khác.";
        }
        return "Khung giờ trùng lịch cố định. Hãy chọn giờ khác.";
    case C::OverlapsStudySession:
        if (ss) for (const auto& other : schedule.studySessions) {
            if (other.id != ss->id && occupiesCalendar(other) && ss->time.overlaps(other.time)) {
                return "Khung giờ " + calendarRange(ss->time,win) + " trùng buổi học “"
                    + calendarTaskTitle(tasks,other.taskId) + "” (" + calendarRange(other.time,win)
                    + "). Hãy chọn giờ khác.";
            }
        }
        return "Khung giờ trùng một buổi tự học khác. Hãy chọn giờ khác.";
    case C::DailyStudyLimitExceeded:
        if (ss && win.maxDailyStudyMinutes) {
            const auto day = floor<days>(ss->time.start + win.utcOffset);
            const auto begin = TimePoint{day.time_since_epoch()} - win.utcOffset;
            const auto end = begin + days{1};
            TimePoint::duration total{};
            for (const auto& other : schedule.studySessions) if (occupiesCalendar(other)) {
                const auto a = std::max(begin,other.time.start), b = std::min(end,other.time.end);
                if (a < b) total += b-a;
            }
            const auto count = ceil<minutes>(total).count();
            const auto limit = win.maxDailyStudyMinutes->count();
            return "Tổng thời lượng tự học ngày " + calendarDateTime(begin,win).substr(6)
                + " là " + std::to_string(count) + "/" + std::to_string(limit)
                + " phút, vượt giới hạn " + std::to_string(count-limit)
                + " phút. Hãy chọn ngày khác hoặc giảm thời lượng.";
        }
        return "Vượt giới hạn tự học trong ngày. Hãy chọn ngày khác hoặc giảm thời lượng.";
    case C::DependencyOrderViolation:
        if (const auto* dep = violatedPrerequisite(v,tasks); dep && task)
            return "“" + task->title + "” cần “" + dep->title
                + "” được hoàn thành hoặc xếp đủ thời gian trước. Hãy dời buổi học phụ thuộc xuống sau nhiệm vụ tiên quyết.";
        return "Nhiệm vụ tiên quyết chưa được xếp đủ trước buổi học này. Hãy điều chỉnh thứ tự học.";
    case C::EndsAfterDeadline:
        if (ss && task && task->deadline)
            return "Buổi học “" + task->title + "” kết thúc lúc " + calendarDateTime(ss->time.end,win)
                + ", sau hạn nộp " + calendarDateTime(*task->deadline,win)
                + ". Hãy chọn giờ kết thúc sớm hơn.";
        return "Buổi học kết thúc sau hạn nộp. Hãy chọn giờ sớm hơn.";
    case C::OutsideStudyWindow:
        return "Khung giờ " + (ss ? calendarRange(ss->time,win) : std::string("đã chọn"))
            + " nằm ngoài thời gian tự học cho phép " + calendarClock(win.start) + "–"
            + calendarClock(win.end) + ". Hãy chọn giờ trong khung này.";
    case C::StartsInPast:
        return "Không thể tạo hoặc dời buổi học vào quá khứ. Hãy chọn thời điểm chưa qua.";
    case C::LockedSessionModified:
        return "Buổi học này đã khóa. Hãy mở khóa trước khi di chuyển.";
    case C::InvalidTimeRange:
        return "Giờ kết thúc phải lớn hơn giờ bắt đầu.";
    case C::InvalidTaskId: case C::MissingTask:
        return "Buổi học phải liên kết với một nhiệm vụ hợp lệ. Hãy chọn lại nhiệm vụ.";
    case C::InvalidTaskDuration:
        return "Thời lượng của nhiệm vụ chưa hợp lệ. Hãy cập nhật thời lượng dự kiến.";
    case C::DuplicateId:
        return "Mục lịch đã tồn tại. Hãy tải lại lịch và thử lại.";
    case C::MissingDependency:
        return "Nhiệm vụ tiên quyết không còn tồn tại. Hãy cập nhật phụ thuộc của nhiệm vụ.";
    case C::DependencyCycle:
        return "Các nhiệm vụ đang phụ thuộc vòng lặp. Hãy điều chỉnh thứ tự phụ thuộc.";
    case C::FixedEventModified:
        return "Lịch cố định không thể thay đổi khi xác nhận lịch tự động. Hãy chỉnh sửa lịch cố định trực tiếp.";
    }
    return "Thao tác chưa hợp lệ. Hãy kiểm tra lại lịch.";
}

// Presentation only: the full strict and append-only results still determine
// whether a proposal can be accepted. Scope notices by the actual additions
// and dependency edges rather than by the entire stored calendar.
bool relevantPreviewNotice(const ConstraintViolation& v, const Schedule& schedule,
    const std::vector<Task>& tasks, const DailyStudyWindow& win,
    const std::optional<TaskId>& onlyTask, const std::vector<const StudySession*>& added,
    bool blocking) {
    if (!onlyTask) return true;
    using C = ConstraintViolationCode;
    if (v.code == C::DependencyOrderViolation) {
        const auto* prerequisite = violatedPrerequisite(v, tasks);
        return (v.taskId && *v.taskId == *onlyTask)
            || (prerequisite && prerequisite->id == *onlyTask);
    }
    // Structural errors prevent an otherwise safe append anywhere.
    if (blocking && (v.code == C::DependencyCycle || v.code == C::MissingDependency
        || v.code == C::DuplicateId || v.code == C::InvalidTaskId || v.code == C::MissingTask)) return true;
    if (!v.sessionId) return v.taskId && *v.taskId == *onlyTask;
    const auto found = std::ranges::find_if(schedule.studySessions,
        [&](const auto& s){ return s.id == *v.sessionId; });
    if (found == schedule.studySessions.end()) return false;
    return std::ranges::any_of(added, [&](const auto* s) {
        if (s->id == found->id) return true;
        if (v.code == C::DailyStudyLimitExceeded) {
            const auto day = floor<days>(found->time.start + win.utcOffset);
            const auto begin = TimePoint{day.time_since_epoch()} - win.utcOffset;
            return s->time.start < begin + days{1} && s->time.end > begin;
        }
        // An overlap may be reported against either of its sessions.
        return v.code == C::OverlapsStudySession && found->time.overlaps(s->time);
    });
}

Json previewNotices(const ValidationResult& validation, const Schedule& schedule,
    const std::vector<Task>& tasks, const DailyStudyWindow& win,
    const std::optional<TaskId>& onlyTask, const std::vector<const StudySession*>& added,
    bool blocking) {
    Json notices = Json::array();
    std::set<std::string> seen;
    for (const auto& v : validation.violations) {
        if (!relevantPreviewNotice(v, schedule, tasks, win, onlyTask, added, blocking)) continue;
        const auto message = calendarViolationMessage(v, schedule, tasks, win);
        if (seen.insert(message).second) notices.push_back(message);
    }
    return notices;
}

Json calendarFailure(const ValidationResult& vr, const Schedule& schedule,
                         const std::vector<Task>& tasks, const DailyStudyWindow& win) {
    Json violations = Json::array();
    std::set<std::string> seen;
    for (const auto& v : vr.violations) {
        const auto userMessage = calendarViolationMessage(v, schedule, tasks, win);
        if (!seen.insert(userMessage).second) continue;
        violations.push_back({
            {"message", v.message},
            {"task_id", v.taskId ? Json(*v.taskId) : Json(nullptr)},
            {"session_id", v.sessionId ? Json(*v.sessionId) : Json(nullptr)},
            {"user_message", userMessage}
        });
    }
    return {{"ok",false},{"error_code","VALIDATION_FAILED"},
        {"error",vr.violations.front().message},{"user_message",violations.front()["user_message"]},
        {"violations",violations}};
}

std::filesystem::path findRepoResource(const char* executable, const std::filesystem::path& relative, bool isDir) {
    std::error_code ec;
    auto matches = [&](const std::filesystem::path& cand) {
        ec.clear();
        return isDir ? std::filesystem::is_directory(cand, ec) : std::filesystem::is_regular_file(cand, ec);
    };
    auto searchUp = [&](std::filesystem::path dir) -> std::optional<std::filesystem::path> {
        while (!dir.empty()) {
            if (matches(dir / relative)) return dir / relative;
            auto p = dir.parent_path();
            if (p == dir) break;
            dir = p;
        }
        return std::nullopt;
    };
    if (const char* envRoot = std::getenv("EDUSCHEDULE_REPO_ROOT"); envRoot && *envRoot) {
        auto cand = pathFromUtf8(envRoot) / relative;
        if (matches(cand)) return cand;
    }
    if (executable && *executable) {
        auto exeDir = std::filesystem::absolute(pathFromUtf8(executable), ec).parent_path();
        if (!ec) {
            if (auto f = searchUp(exeDir)) return *f;
        }
    }
    if (auto f = searchUp(std::filesystem::current_path(ec))) return *f;
    if (auto f = searchUp(std::filesystem::path(__FILE__).parent_path())) return *f;
    return relative;
}

LLMConfig buildLlmConfig(const Json& req) {
    LLMConfig cfg;
    cfg.model_name.clear();
    cfg.temperature = 0.0f;
    cfg.think = false;
    bool hasExplicitUrl = false;
    bool hasExplicitTimeout = false;
    if (req.contains("llm") && req["llm"].is_object()) {
        const auto& l = req["llm"];
        if (l.contains("backend") && l["backend"].is_string() && !l["backend"].get<std::string>().empty()) {
            cfg.backend = l["backend"].get<std::string>();
        }
        if (l.contains("url") && l["url"].is_string() && !l["url"].get<std::string>().empty()) {
            cfg.base_url = l["url"].get<std::string>();
            hasExplicitUrl = true;
        }
        if (l.contains("model") && l["model"].is_string() && !l["model"].get<std::string>().empty()) {
            cfg.model_name = l["model"].get<std::string>();
        }
        if (l.contains("timeout_ms") && l["timeout_ms"].is_number_integer()) {
            cfg.timeout_ms = l["timeout_ms"].get<long>();
            hasExplicitTimeout = true;
        }
    }
    apply_env_config(cfg, hasExplicitUrl, hasExplicitTimeout);
    apply_env_model(cfg.model_name);
    if (cfg.model_name.empty()) cfg.model_name = "qwen4-35b-a3b";
    return cfg;
}

class ApiJsonCalculator final : public ITool {
public:
    std::string_view name() const noexcept override { return "calculator"; }
    std::string_view description() const noexcept override {
        return "Calculate arithmetic. Arguments: {\"expression\":\"(127 * 36) + (485 / 5)\"}.";
    }
    std::string_view schema() const noexcept override {
        return R"({"type":"object","properties":{"expression":{"type":"string"}},"required":["expression"]})";
    }
    ToolResult execute(std::string_view input) override {
        const auto v = Json::parse(input, nullptr, false);
        if (v.is_discarded() || !v.is_object() || !v.contains("expression") || !v["expression"].is_string()) {
            return {false, "Expected JSON object with string field 'expression'."};
        }
        return calc_.execute(v["expression"].get<std::string>());
    }
private:
    CalculatorTool calc_;
};

class ApiSchemaTool final : public ITool {
public:
    ApiSchemaTool(std::unique_ptr<ITool> inner, std::string schemaJson)
        : inner_(std::move(inner)), schema_(std::move(schemaJson)) {}
    std::string_view name() const noexcept override { return inner_->name(); }
    std::string_view description() const noexcept override { return inner_->description(); }
    std::string_view schema() const noexcept override {
        const auto base = inner_->schema();
        return (base.empty() || base == "{}") ? std::string_view(schema_) : base;
    }
    ToolResult execute(std::string_view input) override { return inner_->execute(input); }
private:
    std::unique_ptr<ITool> inner_;
    std::string schema_;
};

} // namespace

int run_api_application(int argc, char* argv[]) {
    auto emit = [](const Json& resp, int code) {
        std::cout << resp.dump() << '\n' << std::flush;
        return code;
    };

#ifndef EDUSCHEDULE_HAS_SQLITE
    (void)argc; (void)argv;
    return emit({{"ok", false}, {"error_code", "NO_SQLITE"}, {"error", "Build khong co SQLite3."}}, 1);
#else
    try {
        std::filesystem::path dbPath = "output/eduschedule_primary.db";
        std::filesystem::path workspaceDir = "output/workspace";
        std::optional<std::filesystem::path> reqFile;

        for (int i = 2; i < argc; ++i) {
            const std::string opt = argv[i];
            if (opt == "--help") {
                std::cout << "ai_agent --api --db PATH --workspace DIR [--request FILE]\n";
                return 0;
            }
            if (i + 1 >= argc) throw std::invalid_argument("Thieu gia tri cho " + opt);
            const std::string val = argv[++i];
            if (opt == "--db") dbPath = pathFromUtf8(val);
            else if (opt == "--workspace") workspaceDir = pathFromUtf8(val);
            else if (opt == "--request") reqFile = pathFromUtf8(val);
            else throw std::invalid_argument("Tham so khong hop le: " + opt);
        }

        std::string rawReq;
        if (reqFile) {
            std::ifstream in(*reqFile, std::ios::binary);
            if (!in) throw std::runtime_error("Khong mo duoc file request");
            std::ostringstream ss;
            ss << in.rdbuf();
            rawReq = ss.str();
        } else {
            std::ostringstream ss;
            ss << std::cin.rdbuf();
            rawReq = ss.str();
        }

        const Json req = Json::parse(rawReq, nullptr, false);
        if (req.is_discarded() || !req.is_object() || !req.contains("op") || !req["op"].is_string()) {
            return emit({{"ok", false}, {"error_code", "INVALID_JSON"}, {"error", "Request phai la JSON object co truong 'op'."}}, 1);
        }

        const std::string op = req["op"].get<std::string>();
        if (op == "agent_chat") {
            const auto goal = req.at("goal").get<std::string>();
            static const std::regex deadlineIntent(
                R"(deadline|\bdue\b|nộp|NỘP|\bnop\b|hạn|HẠN)", std::regex::icase);
            static const std::regex relativeDeadline(
                R"((?:tuần|TUẦN|tuan)\s+(?:sau|tới|TỚI|toi|này|NÀY|nay)|\bnext\s+(?:week|monday|tuesday|wednesday|thursday|friday|saturday|sunday)\b)",
                std::regex::icase);
            // Return before opening SQLite or exposing any tool to the model.
            if (std::regex_search(goal, deadlineIntent) && std::regex_search(goal, relativeDeadline)) {
                return emit({
                    {"ok", true}, {"needs_confirmation", true},
                    {"stop_reason", "deadline_confirmation_required"},
                    {"answer", "Bạn xác nhận giúp ngày nộp cụ thể theo YYYY-MM-DD. "
                               "Vui lòng gửi lại yêu cầu đầy đủ và thay cụm ngày tương đối bằng ngày đã xác nhận. "
                               "Mình chưa lưu nhiệm vụ hoặc xuất lịch."},
                    {"steps", 0}, {"tool_calls", 0}, {"events", Json::array()}
                }, 0);
            }
        }
        const std::filesystem::path skillsDir = findRepoResource(argv[0], "skills", true);
        const std::filesystem::path mockSearchPath = findRepoResource(argv[0], std::filesystem::path("assets") / "mock_web_search.json", false);

        auto sandbox = std::make_shared<SandboxEnvironment>(workspaceDir);
        sandbox->setup();
        auto repo = std::make_shared<SqliteTaskRepository>(dbPath);
        MemorySaveTool memSaver(dbPath);
        MemorySearchTool memSearcher(dbPath);
        SkillLoader skillLoader(skillsDir);

        const TimePoint now = req.contains("now_utc_seconds") && req["now_utc_seconds"].is_number_integer()
            ? secToTp(req["now_utc_seconds"].get<long long>())
            : system_clock::now();

        if (op == "get_state") {
            if (!repo->markExpiredSessions(now)) return emit({{"ok",false},{"error_code","DB_ERROR"},{"error","Cannot update elapsed sessions."}},0);
            const auto tasks = repo->findAll();
            const auto schedule = repo->loadConfirmedSchedule();
            const auto recoveryLinks = repo->loadRecoveryLinks();
            const auto window = repo->loadStudyWindow();
            auto scheduleJson = scheduleToJson(schedule, recoveryLinks);
            const auto recurrences = repo->loadRecurrences();
            for (auto& e : scheduleJson["fixed_events"]) {
                const auto it = recurrences.find(e["id"].get<std::string>());
                if (it != recurrences.end()) {
                    e["series_id"] = it->second.seriesId;
                    e["repeat_rule"] = it->second.rule;
                    e["repeat_until_utc_seconds"] = it->second.untilSec;
                }
            }

            Json taskArr = Json::array();
            Json overdueArr = Json::array();
            Json upcomingArr = Json::array();
            int pendingTasks = 0;
            for (const auto& t : tasks) {
                taskArr.push_back(taskToJson(t));
                if (t.status == TaskStatus::Todo || t.status == TaskStatus::InProgress || t.status == TaskStatus::Blocked) {
                    ++pendingTasks;
                    if (t.deadline.has_value()) {
                        if (*t.deadline < now) {
                            overdueArr.push_back(taskToJson(t));
                        } else {
                            upcomingArr.push_back(taskToJson(t));
                        }
                    }
                }
            }
            std::sort(upcomingArr.begin(), upcomingArr.end(), [](const Json& a, const Json& b) {
                return a["deadline_utc_seconds"].get<long long>() < b["deadline_utc_seconds"].get<long long>();
            });

            int confirmedSessions = 0;
            int missedSessions = 0;
            int completedSessions = 0;
            for (const auto& ss : schedule.studySessions) {
                if (ss.status == SessionStatus::Planned) ++confirmedSessions;
                else if (ss.status == SessionStatus::Missed) ++missedSessions;
                else if (ss.status == SessionStatus::Completed) ++completedSessions;
            }

            Json skillsArr = Json::array();
            for (const auto& [name, sk] : skillLoader.loadAll()) {
                skillsArr.push_back({{"name", name}, {"bytes", sk.content.size()}});
            }

            // Danh sách toàn bộ tool đăng ký thực tế
            const Json toolsArr = {
                "calculator", "read_file", "write_file", "exec", "web_search",
                "memory_save", "memory_search", "task_lookup", "task_manager",
                "task_decomposer", "schedule_solver", "conflict_checker", "ics_exporter"
            };

            return emit({
                {"ok", true},
                {"op", op},
                {"now_utc_seconds", tpToSec(now)},
                {"tasks", taskArr},
                {"schedule", scheduleJson},
                {"study_window", windowToJson(window)},
                {"kpis", {
                    {"total_tasks", tasks.size()},
                    {"pending_tasks", pendingTasks},
                    {"confirmed_sessions", confirmedSessions + completedSessions},
                    {"planned_sessions", confirmedSessions},
                    {"completed_sessions", completedSessions},
                    {"missed_sessions", missedSessions},
                    {"fixed_events", schedule.fixedEvents.size()}
                }},
                {"overdue_tasks", overdueArr},
                {"upcoming_deadlines", upcomingArr},
                {"skills", skillsArr},
                {"tools", toolsArr}
            }, 0);
        }

        if (op == "task_create") {
            const auto& tj = req.at("task");
            Task t = jsonToTask(tj);
            if (t.id.empty()) {
                t.id = "TASK-" + std::to_string(tpToSec(system_clock::now()));
            }
            if (!t.isValid() || t.title.empty() || (t.estimatedMinutes == 0 && !t.deadlineOnly)) {
                return emit({{"ok", false}, {"error_code", "INVALID_TASK"}, {"error", "Thong tin nhiem vu khong hop le (can id, title va estimated_minutes > 0)."}}, 0);
            }
            if (repo->exists(t.id)) {
                return emit({{"ok", false}, {"error_code", "DUPLICATE"}, {"error", "Nhiem vu voi ma '" + t.id + "' da ton tai."}}, 0);
            }
            // Kiểm tra DAG chu trình trước khi lưu
            auto allTasks = repo->findAll();
            allTasks.push_back(t);
            ConstraintValidator cv(repo->loadStudyWindow());
            const auto depCheck = cv.validateDependencies(allTasks);
            for (const auto& v : depCheck.violations) {
                if (v.code == ConstraintViolationCode::DependencyCycle) {
                    return emit({{"ok", false}, {"error_code", "CYCLE"}, {"error", v.message}}, 0);
                }
            }
            if (!repo->add(t)) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Khong the luu nhiem vu vao SQLite."}}, 0);
            }
            return emit({{"ok", true}, {"task", taskToJson(t)}}, 0);
        }

        if (op == "task_update" || op == "deadline_move") {
            const bool deadlineMove = op == "deadline_move";
            const auto existingTask = deadlineMove
                ? repo->findById(req.at("task_id").get<std::string>())
                : std::optional<Task>{};
            if (deadlineMove && (!existingTask || existingTask->status == TaskStatus::Cancelled))
                return emit({{"ok",false},{"error_code","NOT_FOUND"},
                    {"user_message","Hạn chót không còn tồn tại. Hãy tải lại lịch."}},0);
            Task t = deadlineMove ? *existingTask : jsonToTask(req.at("task"));
            if (deadlineMove) t.deadline = secToTp(req.at("deadline_utc_seconds").get<long long>());
            if (!repo->exists(t.id)) {
                return emit({{"ok", false}, {"error_code", "NOT_FOUND"}, {"error", "Khong tim thay nhiem vu: " + t.id}}, 0);
            }
            if (!t.isValid() || t.title.empty() || (!deadlineMove && t.estimatedMinutes == 0 && !t.deadlineOnly)) {
                return emit({{"ok", false}, {"error_code", "INVALID_TASK"}, {"error", "Du lieu nhiem vu khong hop le."}}, 0);
            }
            const auto oldTasks = repo->findAll();
            auto allTasks = oldTasks;
            for (auto& existing : allTasks) {
                if (existing.id == t.id) existing = t;
            }
            ConstraintValidator cv(repo->loadStudyWindow());
            const auto depCheck = cv.validateDependencies(allTasks);
            for (const auto& v : depCheck.violations) {
                if (v.code == ConstraintViolationCode::DependencyCycle) {
                    return emit({{"ok", false}, {"error_code", "CYCLE"}, {"error", v.message}}, 0);
                }
            }
            const auto old = repo->findById(t.id);
            const bool markingDone = !deadlineMove && old->status != TaskStatus::Done && t.status == TaskStatus::Done;
            const bool reopening = !deadlineMove && old->status == TaskStatus::Done && t.status != TaskStatus::Done;
            const bool explicitRemaining = reopening && (t.remainingMinutes != old->remainingMinutes);
            if (markingDone) {
                for (const auto& dep : t.dependencies) {
                    const auto prerequisite = repo->findById(dep);
                    if (!prerequisite || prerequisite->status != TaskStatus::Done)
                        return emit({{"ok",false},{"error_code","DEPENDENCY_INCOMPLETE"},{"error","Complete prerequisite tasks first."},
                            {"user_message","Hãy hoàn thành “" + (prerequisite ? prerequisite->title : dep) + "” trước khi đánh dấu “" + t.title + "” hoàn thành."}},0);
                }
            }
            if (reopening) {
                for (const auto& other : allTasks)
                    if (other.status == TaskStatus::Done && std::ranges::find(other.dependencies,t.id) != other.dependencies.end())
                        return emit({{"ok",false},{"error_code","DEPENDENCY_INCOMPLETE"},{"error","Reopen completed dependent tasks first."},
                            {"user_message","Hãy mở lại nhiệm vụ phụ thuộc “" + other.title + "” trước khi mở lại “" + t.title + "”."}},0);
            }
            if (old->deadline != t.deadline || old->dependencies != t.dependencies ||
                old->status != t.status || old->estimatedMinutes != t.estimatedMinutes ||
                old->remainingMinutes != t.remainingMinutes) {
                const auto current = repo->loadConfirmedSchedule();
                // A deadline is a point, not a schedule entry. Reject a new
                // deadline that would invalidate saved, active study work;
                // preserve historical Missed/Cancelled entries.
                if (old->deadline != t.deadline && t.deadline) {
                    for (const auto& ss : current.studySessions) {
                        if (ss.taskId == t.id && occupiesCalendar(ss)
                            && (ss.status == SessionStatus::Completed || ss.time.end > now)
                            && ss.time.end > *t.deadline)
                            return emit({{"ok",false},{"error_code","DEADLINE_CONFLICT"},
                                {"error","New deadline precedes a saved study session"},
                                {"session_id",ss.id},
                                {"user_message","Hạn chót mới " + calendarDateTime(*t.deadline,cv.studyWindow())
                                    + " sớm hơn thời điểm kết thúc buổi học “" + t.title + "” lúc "
                                    + calendarDateTime(ss.time.end,cv.studyWindow())
                                    + ". Hãy chọn hạn muộn hơn hoặc điều chỉnh buổi học trước."}},0);
                    }
                }
                const bool dependencyChanged = old->dependencies != t.dependencies || old->status != t.status
                    || old->estimatedMinutes != t.estimatedMinutes || old->remainingMinutes != t.remainingMinutes;
                if (markingDone || reopening) {
                    auto [syncedTask, candidateSchedule] = repo->previewTaskCompletionSync(t, now, explicitRemaining);
                    for (auto& existing : allTasks) {
                        if (existing.id == t.id) existing = syncedTask;
                    }
                    auto rawVr = validateManualChange(cv, candidateSchedule, current, allTasks, oldTasks, now, {}, t.id);
                    ValidationResult vr;
                    using C = ConstraintViolationCode;
                    for (const auto& v : rawVr.violations) {
                        if (v.code == C::DependencyOrderViolation
                            || v.code == C::DependencyCycle
                            || v.code == C::MissingDependency
                            || v.code == C::DuplicateId
                            || v.code == C::InvalidTaskId
                            || v.code == C::MissingTask) {
                            vr.add(v);
                        }
                    }
                    if (!vr.isValid()) return emit(calendarFailure(vr, candidateSchedule, allTasks, cv.studyWindow()), 0);
                } else {
                    const auto vr = validateManualChange(cv,current,current,allTasks,oldTasks,now,{},
                        dependencyChanged ? std::string_view(t.id) : std::string_view{});
                    if (!vr.isValid()) return emit(calendarFailure(vr,current,allTasks,cv.studyWindow()),0);
                }
            }
            const bool saved = (markingDone || reopening)
                ? repo->updateTaskWithSessionSync(t, now, explicitRemaining)
                : repo->update(t);
            if (!saved) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Khong cap nhat duoc nhiem vu."}}, 0);
            }
            const auto updatedTask = repo->findById(t.id).value_or(t);
            return emit({
                {"ok", true},
                {"task", taskToJson(updatedTask)},
                {"schedule", scheduleToJson(repo->loadConfirmedSchedule(), repo->loadRecoveryLinks())}
            }, 0);
        }

        if (op == "task_delete") {
            const std::string id = req.at("task_id").get<std::string>();
            if (!repo->exists(id)) {
                return emit({{"ok", false}, {"error_code", "NOT_FOUND"}, {"error", "Khong tim thay nhiem vu de xoa: " + id}}, 0);
            }
            Json dependents = Json::array();
            for (const auto& task : repo->findAll()) {
                if (task.id != id && std::ranges::find(task.dependencies, id) != task.dependencies.end()) {
                    dependents.push_back(task.title);
                }
            }
            if (!dependents.empty()) {
                return emit({{"ok", false}, {"error_code", "TASK_IN_USE"}, {"dependents", dependents},
                             {"error", "Vui long go phu thuoc truoc khi xoa nhiem vu."}}, 0);
            }
            if (!repo->remove(id)) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Khong the xoa nhiem vu."}}, 0);
            }
            return emit({{"ok", true}, {"deleted_id", id}}, 0);
        }

        if (op == "task_decompose") {
            TaskDecomposerTool decomposer(repo, sandbox);
            const auto res = decomposer.execute(req.at("payload").dump());
            if (!res.success) {
                return emit({{"ok", false}, {"error_code", "TOOL_FAILED"}, {"error", res.message}}, 0);
            }
            return emit({{"ok", true}, {"result", Json::parse(res.message, nullptr, false)}}, 0);
        }

        // Manual changes are distinct from Scheduler proposals. Only the selected
        // fixed entries are editable; every affected study session remains intact.
        if (op == "fixed_event_create" || op == "fixed_event_update" || op == "fixed_event_delete") {
            const auto current = repo->loadConfirmedSchedule();
            const auto metadata = repo->loadRecurrences();
            std::vector<FixedEvent> upserts;
            std::vector<std::string> removals;
            std::optional<SqliteTaskRepository::Recurrence> recurrence;
            const auto scope = req.value("scope", "single");
            if (scope != "single" && scope != "series") return emit({{"ok",false},{"error_code","INVALID"}},0);
            if (op == "fixed_event_create") {
                const auto& fj = req.at("fixed_event");
                FixedEvent ev{fj.value("id", "FE-" + std::to_string(tpToSec(system_clock::now()))),
                    fj.at("title").get<std::string>(),
                    {secToTp(fj.at("start_utc_seconds").get<long long>()),secToTp(fj.at("end_utc_seconds").get<long long>())}};
                if (ev.id.empty() || ev.title.empty() || !ev.time.isValid()) return emit({{"ok",false},{"error_code","INVALID"}},0);
                const auto rule = fj.value("repeat_rule", "none");
                if (rule == "none") upserts.push_back(ev);
                else {
                    if (rule != "daily" && rule != "weekly") return emit({{"ok",false},{"error_code","INVALID_RECURRENCE"}},0);
                    const auto until = secToTp(fj.at("repeat_until_utc_seconds").get<long long>());
                    if (until < ev.time.start || until - ev.time.start > days{730})
                        return emit({{"ok",false},{"error_code","INVALID_RECURRENCE"},{"error","Recurrence end must be within two years."}},0);
                    recurrence = SqliteTaskRepository::Recurrence{ev.id,rule,tpToSec(until)};
                    const auto duration = ev.time.end - ev.time.start;
                    const auto step = rule == "daily" ? days{1} : days{7};
                    for (auto start = ev.time.start; start <= until; start += step) {
                        auto occurrence = ev;
                        if (!upserts.empty()) occurrence.id += "-" + std::to_string(upserts.size());
                        occurrence.time = {start,start+duration};
                        upserts.push_back(occurrence);
                    }
                }
                for (const auto& ev2 : upserts)
                    if (std::ranges::any_of(current.fixedEvents,[&](const auto& x){return x.id==ev2.id;}))
                        return emit({{"ok",false},{"error_code","DUPLICATE"}},0);
            } else {
                const auto id = req.at("event_id").get<std::string>();
                const auto selected = std::ranges::find_if(current.fixedEvents,[&](const auto& x){return x.id==id;});
                if (selected == current.fixedEvents.end()) return emit({{"ok",false},{"error_code","NOT_FOUND"}},0);
                const auto meta = metadata.find(id);
                auto inScope = [&](const FixedEvent& x) {
                    if (x.id == id) return true;
                    const auto m = metadata.find(x.id);
                    return scope=="series" && meta!=metadata.end() && m!=metadata.end() && m->second.seriesId==meta->second.seriesId;
                };
                if (op == "fixed_event_delete") {
                    for (const auto& x : current.fixedEvents) if (inScope(x)) removals.push_back(x.id);
                } else {
                    const auto& fj = req.at("fixed_event");
                    const auto start=secToTp(fj.at("start_utc_seconds").get<long long>());
                    const auto end=secToTp(fj.at("end_utc_seconds").get<long long>());
                    const auto title=fj.at("title").get<std::string>();
                    if (title.empty() || start>=end) return emit({{"ok",false},{"error_code","INVALID"}},0);
                    const auto delta=start-selected->time.start;
                    if (scope=="series" && meta!=metadata.end()) {
                        recurrence=meta->second;
                        recurrence->untilSec += duration_cast<seconds>(delta).count();
                    }
                    for (const auto& x : current.fixedEvents) if (inScope(x)) {
                        const auto newStart=x.time.start+delta;
                        upserts.push_back({x.id,title,{newStart,newStart+(end-start)}});
                    }
                }
            }
            const auto tasks = repo->findAll();
            const auto win = repo->loadStudyWindow();
            for (const auto& x : upserts) {
                for (const auto& ss : current.studySessions) {
                    if ((ss.status == SessionStatus::Planned || ss.status == SessionStatus::Completed)
                        && x.time.overlaps(ss.time))
                        return emit({{"ok",false},{"error_code","FIXED_CONFLICT"},{"error","Fixed event overlaps study session "+ss.id},{"session_id",ss.id},
                            {"user_message","Lịch cố định “" + x.title + "” (" + calendarRange(x.time,win)
                                + ") trùng buổi học “" + calendarTaskTitle(tasks,ss.taskId)
                                + "” (" + calendarRange(ss.time,win) + "). Hãy chọn giờ khác hoặc điều chỉnh buổi học trước."}},0);
                }
            }
            if (!repo->applyFixedEventChanges(upserts,removals,recurrence))
                return emit({{"ok",false},{"error_code","DB_ERROR"}},0);
            Json response={{"ok",true},{"affected_count",upserts.size()+removals.size()}};
            if (!upserts.empty()) {
                const auto& x=upserts.front();
                response["fixed_event"]={{"id",x.id},{"title",x.title},{"start_utc_seconds",tpToSec(x.time.start)},{"end_utc_seconds",tpToSec(x.time.end)}};
            }
            if (!removals.empty()) response["deleted_id"]=removals.front();
            return emit(response,0);
        }

        if (op == "session_create") {
            const auto& sj=req.at("study_session");
            StudySession ss{sj.at("id").get<std::string>(),sj.at("task_id").get<std::string>(),
                {secToTp(sj.at("start_utc_seconds").get<long long>()),secToTp(sj.at("end_utc_seconds").get<long long>())},false,SessionStatus::Planned};
            const auto oldTasks=repo->findAll();
            auto tasks=oldTasks;
            std::optional<Task> newTask;
            if (req.contains("new_task")) {
                newTask=jsonToTask(req.at("new_task"));
                if (newTask->id!=ss.taskId || newTask->title.empty() || !newTask->isValid() || newTask->estimatedMinutes<=0 || repo->exists(newTask->id))
                    return emit({{"ok",false},{"error_code","INVALID_TASK"}},0);
                tasks.push_back(*newTask);
            }
            const auto task=std::ranges::find_if(tasks,[&](const auto& t){return t.id==ss.taskId;});
            if (task==tasks.end() || task->status==TaskStatus::Done || task->status==TaskStatus::Cancelled || task->status==TaskStatus::Blocked)
                return emit({{"ok",false},{"error_code","INVALID_TASK"},{"error","Choose an active task."}},0);
            const auto current=repo->loadConfirmedSchedule();
            Schedule candidate=current;
            candidate.studySessions.push_back(ss);
            ConstraintValidator cv(repo->loadStudyWindow());
            auto vr=validateManualChange(cv,candidate,current,tasks,oldTasks,now,ss.id,ss.taskId);
            if (!vr.isValid()) return emit(calendarFailure(vr,candidate,tasks,cv.studyWindow()),0);
            if (!repo->addSessionWithTask(ss,newTask)) return emit({{"ok",false},{"error_code","DB_ERROR"}},0);
            return emit({{"ok",true},{"session_id",ss.id}},0);
        }

        if (op == "settings_update") {
            const DailyStudyWindow currentWin = repo->loadStudyWindow();
            const DailyStudyWindow updated = jsonToWindow(req.at("study_window"), currentWin);
            if (!repo->saveStudyWindow(updated)) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Khong luu duoc cau hinh khung gio hoc."}}, 0);
            }
            return emit({{"ok", true}, {"study_window", windowToJson(updated)}}, 0);
        }

        // A chat draft exists only in memory until the same validated proposal is confirmed.
        std::optional<Task> draft;
        if ((op == "schedule_preview" || op == "schedule_commit") && req.contains("draft_task")) {
            draft = jsonToTask(req.at("draft_task"));
            if (!draft->isValid() || draft->title.empty() || !draft->dependencies.empty() ||
                draft->estimatedMinutes <= 0 || draft->estimatedMinutes != draft->remainingMinutes ||
                draft->status != TaskStatus::Todo || draft->deadlineOnly || !draft->deadline ||
                draft->id != req.value("task_id", "") || repo->exists(draft->id))
                return emit({{"ok",false},{"error_code","INVALID_TASK"}},0);
        }
        if (op == "schedule_preview") {
            const DailyStudyWindow win = req.contains("study_window")
                ? jsonToWindow(req["study_window"], repo->loadStudyWindow())
                : repo->loadStudyWindow();
            auto tasks = repo->findAll();
            if (draft) tasks.push_back(*draft);
            const auto currentSchedule = repo->loadConfirmedSchedule();
            const int horizonDays = std::clamp(req.value("planning_days", 14), 1, 90);
            const TimePoint planEnd = req.contains("planning_end_utc_seconds") && req["planning_end_utc_seconds"].is_number_integer()
                ? secToTp(req["planning_end_utc_seconds"].get<long long>())
                : (now + hours(24 * horizonDays));

            auto validator = std::make_shared<ConstraintValidator>(win);
            auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
            // Minute precision preserves short free gaps around existing fixed
            // events; Calendar manual drag still snaps to 15 minutes.
            Scheduler scheduler(validator, strategy, SchedulerConfig{minutes{1}});
            auto store = std::make_shared<ScheduleProposalStore>();
            ScheduleSolverTool solver(scheduler, tasks, currentSchedule, now, planEnd, store);
            Json command={{"operation","preview"}};
            std::optional<TaskId> onlyTask;
            if (req.contains("task_id")) {
                onlyTask=req.at("task_id").get<std::string>();
                if (!calendarTask(tasks,*onlyTask)) return emit({{"ok",false},{"error_code","NOT_FOUND"}},0);
                command["task_id"]=*onlyTask;
            }
            const ToolResult solverRes = solver.execute(command.dump());
            Json solverJson = Json::parse(solverRes.message, nullptr, false);

            ConflictCheckerTool checker(*validator, tasks, currentSchedule, Schedule{}, now, store);
            const ToolResult checkRes = checker.execute("{}");
            const auto savedWin=repo->loadStudyWindow();
            const bool sameWindow=windowToJson(savedWin)==windowToJson(win);
            const auto proposed=store->latestProposal ? store->latestProposal->proposedSchedule : currentSchedule;
            const auto strict=validator->validateSchedule(proposed,currentSchedule,tasks,now);
            const auto vr=sameWindow ? validator->validateAppendOnly(proposed,currentSchedule,tasks,now) : strict;
            Json added=Json::array();
            std::vector<const StudySession*> addedSessions;
            for (const auto& ss : proposed.studySessions)
                if (std::ranges::none_of(currentSchedule.studySessions,[&](const auto& old){return old.id==ss.id;})) {
                    addedSessions.push_back(&ss);
                    added.push_back({{"id",ss.id},{"task_id",ss.taskId},{"start_utc_seconds",tpToSec(ss.time.start)},
                        {"end_utc_seconds",tpToSec(ss.time.end)},{"minutes",duration_cast<minutes>(ss.time.end-ss.time.start).count()}});
                }
            const auto retained = vr.isValid() ? previewNotices(strict,proposed,tasks,win,onlyTask,addedSessions,false) : Json::array();
            const auto blockingNotices = previewNotices(vr,proposed,tasks,win,onlyTask,addedSessions,true);
            Json reasons=Json::array();
            if (onlyTask) {
                const auto* task=calendarTask(tasks,*onlyTask);
                for (const auto& dep : task->dependencies) {
                    const auto* prerequisite=calendarTask(tasks,dep);
                    if (!prerequisite || prerequisite->status==TaskStatus::Done) continue;
                    auto planned=minutes{0};
                    for (const auto& s : currentSchedule.studySessions)
                        if (s.taskId==dep && s.status==SessionStatus::Planned && s.time.end>now)
                            planned+=duration_cast<minutes>(s.time.end-s.time.start);
                    if (planned.count()<prerequisite->remainingMinutes || prerequisite->deadlineOnly || prerequisite->status==TaskStatus::Blocked)
                        reasons.push_back("Hãy hoàn thành hoặc xếp đủ thời gian cho “" + prerequisite->title + "” trước.");
                }
            }

            return emit({
                {"ok", true},
                {"preview_only", true},
                {"committed", false},
                {"study_window", windowToJson(win)},
                {"task_id",onlyTask?Json(*onlyTask):Json(nullptr)},
                {"added_sessions",added},
                {"retained_conflicts",retained},
                {"blocking_feedback",blockingNotices},
                {"task_feedback",reasons},
                {"proposal", solverJson},
                {"validation", {
                    {"valid", solverRes.success && checkRes.success && vr.isValid()},
                    {"checker_message", checkRes.message},
                    {"violations", violationsToJson(vr)}
                }}
            }, 0);
        }

        if (op == "schedule_commit") {
            if (!req.value("user_confirmed", false)) {
                return emit({{"ok", false}, {"error_code", "CONFIRMATION_REQUIRED"},
                    {"error", "Bat buoc nguoi dung xac nhan truoc khi luu lich vao SQLite."}}, 0);
            }
            const DailyStudyWindow win = req.contains("study_window")
                ? jsonToWindow(req["study_window"], repo->loadStudyWindow())
                : repo->loadStudyWindow();
            auto tasks = repo->findAll();
            if (draft) tasks.push_back(*draft);
            const auto currentSchedule = repo->loadConfirmedSchedule();
            const Schedule proposed = jsonToSchedule(req.at("proposed_schedule"));

            // Scheduler/Recovery proposals append sessions only. A stale preview
            // must never overwrite a manual edit, status transition or history.
            for (const auto& old : currentSchedule.studySessions) {
                const auto it=std::ranges::find_if(proposed.studySessions,[&](const auto& x){return x.id==old.id;});
                if (it==proposed.studySessions.end() || it->taskId!=old.taskId || it->status!=old.status ||
                    it->isLocked!=old.isLocked || it->time.start!=old.time.start || it->time.end!=old.time.end)
                    return emit({{"ok",false},{"error_code","STALE_PROPOSAL"}},0);
            }
            for (const auto& ss : proposed.studySessions)
                if (ss.status!=SessionStatus::Planned && !std::ranges::any_of(currentSchedule.studySessions,[&](const auto& x){return x.id==ss.id;}))
                    return emit({{"ok",false},{"error_code","STALE_PROPOSAL"}},0);
            if (req.contains("task_id") && req["task_id"].is_string()) {
                const auto id=req["task_id"].get<std::string>();
                const auto* task=calendarTask(tasks,id);
                if (!task || task->deadlineOnly || task->status==TaskStatus::Done ||
                    task->status==TaskStatus::Cancelled || task->status==TaskStatus::Blocked)
                    return emit({{"ok",false},{"error_code","STALE_PROPOSAL"}},0);
                minutes existing{0}, added{0};
                for (const auto& s : currentSchedule.studySessions)
                    if (s.taskId==id && s.status==SessionStatus::Planned && s.time.end>now)
                        existing+=duration_cast<minutes>(s.time.end-s.time.start);
                for (const auto& s : proposed.studySessions)
                    if (std::ranges::none_of(currentSchedule.studySessions,[&](const auto& old){return old.id==s.id;})) {
                        if (s.taskId!=id) return emit({{"ok",false},{"error_code","STALE_PROPOSAL"}},0);
                        added+=duration_cast<minutes>(s.time.end-s.time.start);
                    }
                if (added<=minutes{0} || added+existing>minutes{task->remainingMinutes})
                    return emit({{"ok",false},{"error_code","STALE_PROPOSAL"},
                        {"user_message","Thời lượng cần xếp đã thay đổi. Hãy tạo lại đề xuất để không tạo lịch trùng."}},0);
            }
            ConstraintValidator validator(win);
            const bool sameWindow=windowToJson(win)==windowToJson(repo->loadStudyWindow());
            const ValidationResult vr = sameWindow
                ? validator.validateAppendOnly(proposed,currentSchedule,tasks,now)
                : validator.validateSchedule(proposed,currentSchedule,tasks,now);
            if (!vr.isValid()) {
                auto failure = calendarFailure(vr,proposed,tasks,win);
                failure["error"] = "De xuat vi pham rang buoc cung, tu choi ghi vao co so du lieu.";
                return emit(failure,0);
            }
            std::unordered_map<std::string, std::string> recLinks;
            if (req.contains("recovery_links") && req["recovery_links"].is_object()) {
                for (auto it = req["recovery_links"].begin(); it != req["recovery_links"].end(); ++it) {
                    if (it.value().is_string()) recLinks[it.key()] = it.value().get<std::string>();
                }
            }
            // A recovery source may have multiple chunks in a single commit,
            // but never a second active/completed recovery proposal.
            const auto existingLinks=repo->loadRecoveryLinks();
            for (const auto& [id,source] : recLinks) {
                auto from=std::ranges::find_if(currentSchedule.studySessions,[&](const auto& x){return x.id==source;});
                auto to=std::ranges::find_if(proposed.studySessions,[&](const auto& x){return x.id==id;});
                if (from==currentSchedule.studySessions.end() || from->status!=SessionStatus::Missed ||
                    to==proposed.studySessions.end() || to->taskId!=from->taskId || to->status!=SessionStatus::Planned)
                    return emit({{"ok",false},{"error_code","INVALID_RECOVERY"}},0);
                for (const auto& [oldId, oldSource] : existingLinks) if (oldSource==source) {
                    auto old=std::ranges::find_if(currentSchedule.studySessions,[&](const auto& x){return x.id==oldId;});
                    if (old!=currentSchedule.studySessions.end() && (old->status==SessionStatus::Planned || old->status==SessionStatus::Completed))
                        return emit({{"ok",false},{"error_code","RECOVERY_EXISTS"}},0);
                }
            }
            // The daily cap requested in chat is local to this proposal.
            if (!repo->saveConfirmedScheduleAtomic(proposed, recLinks,
                    draft ? std::nullopt : std::optional{win}, draft ? &*draft : nullptr)) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Loi giao dich SQLite khi luu lich (da rollback)."}}, 0);
            }
            const auto readBack = repo->loadConfirmedSchedule();
            return emit({
                {"ok", true},
                {"committed", true},
                {"schedule", scheduleToJson(readBack, repo->loadRecoveryLinks())}
            }, 0);
        }

        if (op == "session_update_status") {
            const std::string sid = req.at("session_id").get<std::string>();
            const auto rawStatus=req.at("status").get<std::string>();
            if (rawStatus!="Planned" && rawStatus!="Completed" && rawStatus!="Missed" && rawStatus!="Cancelled")
                return emit({{"ok",false},{"error_code","INVALID"}},0);
            const SessionStatus st = strToSessionStatus(rawStatus);
            const auto current=repo->loadConfirmedSchedule();
            auto session=std::ranges::find_if(current.studySessions,[&](const auto& ss){return ss.id==sid;});
            if (session==current.studySessions.end()) return emit({{"ok",false},{"error_code","NOT_FOUND"}},0);
            if (st==SessionStatus::Missed && session->time.end>now && session->status!=SessionStatus::Missed)
                return emit({{"ok",false},{"error_code","SESSION_NOT_ENDED"}},0);
            // Undo completion of an elapsed session restores it as Missed.
            const auto effective = st==SessionStatus::Planned && session->time.end<=now ? SessionStatus::Missed : st;
            if (session->status==SessionStatus::Missed && effective!=SessionStatus::Missed) {
                const auto links=repo->loadRecoveryLinks();
                for (const auto& ss : current.studySessions)
                    if (links.contains(ss.id) && links.at(ss.id)==sid && (ss.status==SessionStatus::Planned || ss.status==SessionStatus::Completed))
                        return emit({{"ok",false},{"error_code","RECOVERY_EXISTS"}},0);
            }
            std::optional<bool> locked;
            if (req.contains("is_locked") && req["is_locked"].is_boolean()) {
                locked = req["is_locked"].get<bool>();
            }
            if (!repo->updateStudySessionStatus(sid, effective, locked)) {
                return emit({{"ok", false}, {"error_code", "NOT_FOUND"}, {"error", "Khong tim thay phien hoc: " + sid}}, 0);
            }
            return emit({{"ok", true}, {"schedule", scheduleToJson(repo->loadConfirmedSchedule(), repo->loadRecoveryLinks())}}, 0);
        }

        if (op == "session_move" || op == "session_resize") {
            const std::string sid = req.at("session_id").get<std::string>();
            const TimeSlot newSlot{
                secToTp(req.at("start_utc_seconds").get<long long>()),
                secToTp(req.at("end_utc_seconds").get<long long>())
            };
            if (!newSlot.isValid()) {
                return emit({{"ok", false}, {"error_code", "INVALID"}, {"error", "Khung gio moi khong hop le (start >= end)."}}, 0);
            }
            const auto current = repo->loadConfirmedSchedule();
            Schedule candidate = current;
            bool found = false;
            bool wasLocked = false;
            for (auto& ss : candidate.studySessions) {
                if (ss.id == sid) {
                    found = true;
                    wasLocked = ss.isLocked;
                    if (!wasLocked && (ss.status != SessionStatus::Planned || ss.time.end <= now)) {
                        return emit({{"ok", false}, {"error_code", "SESSION_NOT_PLANNED"}, {"error", "Only planned sessions can be moved."}}, 0);
                    }
                    if (!wasLocked && op=="session_resize" && newSlot.start != ss.time.start) {
                        return emit({{"ok",false},{"error_code","INVALID"},{"error","Resize must preserve start time."}},0);
                    }
                    if (!wasLocked && op=="session_move" && newSlot.end - newSlot.start != ss.time.end - ss.time.start) {
                        return emit({{"ok", false}, {"error_code", "DURATION_CHANGED"}, {"error", "Moving a session must preserve its duration."}}, 0);
                    }
                    ss.time = newSlot;
                    break;
                }
            }
            if (!found) {
                return emit({{"ok", false}, {"error_code", "NOT_FOUND"}, {"error", "Khong tim thay phien hoc: " + sid}}, 0);
            }
            if (wasLocked) {
                return emit({{"ok", false}, {"error_code", "LOCKED"}, {"error", "Phien hoc da khoa (Locked), khong duoc di chuyen."},
                    {"user_message","Buổi học này đã khóa. Hãy mở khóa trước khi di chuyển hoặc kéo giãn."}}, 0);
            }
            const auto tasks = repo->findAll();
            ConstraintValidator validator(repo->loadStudyWindow());
            const auto selected = std::ranges::find_if(candidate.studySessions,[&](const auto& s){return s.id==sid;});
            const ValidationResult vr = validateManualChange(validator,candidate,current,tasks,tasks,now,sid,selected->taskId);
            if (!vr.isValid()) {
                return emit(calendarFailure(vr,candidate,tasks,validator.studyWindow()),0);
            }
            if (!repo->moveStudySession(sid, newSlot)) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Khong cap nhat duoc thoi gian phien hoc."}}, 0);
            }
            return emit({{"ok", true}, {"schedule", scheduleToJson(repo->loadConfirmedSchedule(), repo->loadRecoveryLinks())}}, 0);
        }

        if (op == "recovery_preview") {
            const std::string missedId = req.at("missed_session_id").get<std::string>();
            const DailyStudyWindow win = req.contains("study_window")
                ? jsonToWindow(req["study_window"], repo->loadStudyWindow())
                : repo->loadStudyWindow();
            const auto tasks = repo->findAll();
            const auto currentSchedule = repo->loadConfirmedSchedule();
            const auto links=repo->loadRecoveryLinks();
            const auto missed=std::ranges::find_if(currentSchedule.studySessions,[&](const auto& x){return x.id==missedId;});
            if (missed==currentSchedule.studySessions.end() || missed->status!=SessionStatus::Missed || missed->time.end>now)
                return emit({{"ok",false},{"error_code","INVALID_RECOVERY"}},0);
            for (const auto& ss : currentSchedule.studySessions)
                if (links.contains(ss.id) && links.at(ss.id)==missedId && (ss.status==SessionStatus::Planned || ss.status==SessionStatus::Completed))
                    return emit({{"ok",false},{"error_code","RECOVERY_EXISTS"}},0);
            const int horizonDays = std::clamp(req.value("planning_days", 14), 1, 90);
            const TimePoint planEnd = req.contains("planning_end_utc_seconds") && req["planning_end_utc_seconds"].is_number_integer()
                ? secToTp(req["planning_end_utc_seconds"].get<long long>())
                : (now + hours(24 * horizonDays));

            auto validator = std::make_shared<ConstraintValidator>(win);
            auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
            Scheduler scheduler(validator, strategy);
            auto store = std::make_shared<ScheduleProposalStore>();
            ScheduleSolverTool solver(scheduler, tasks, currentSchedule, now, planEnd, store);
            const ToolResult solverRes = solver.execute(
                Json{{"operation", "recovery_preview"}, {"missed_session_id", missedId}}.dump());
            Json solverJson = Json::parse(solverRes.message, nullptr, false);

            ConflictCheckerTool checker(*validator, tasks, currentSchedule, Schedule{}, now, store);
            const ToolResult checkRes = checker.execute("{}");
            const auto savedWin = repo->loadStudyWindow();
            const bool sameWindow = windowToJson(savedWin) == windowToJson(win);
            const auto proposed = store->latestProposal ? store->latestProposal->proposedSchedule : currentSchedule;
            const auto strict = store->latestProposal
                ? validator->validateSchedule(proposed, currentSchedule, tasks, now)
                : ValidationResult{};
            const auto vr = (store->latestProposal && sameWindow)
                ? validator->validateAppendOnly(proposed, currentSchedule, tasks, now)
                : strict;

            // Tính chênh lệch before/after và tổng phút bù
            std::set<std::string> origSessionIds;
            long long missedMinutes = 0;
            for (const auto& s : currentSchedule.studySessions) {
                origSessionIds.insert(s.id);
                if (s.id == missedId) {
                    missedMinutes = duration_cast<minutes>(s.time.end - s.time.start).count();
                }
            }
            long long addedMinutes = 0;
            Json addedSessions = Json::array();
            Json recLinks = Json::object();
            std::vector<const StudySession*> addedSessionPtrs;
            if (store->latestProposal) {
                for (const auto& s : store->latestProposal->proposedSchedule.studySessions) {
                    if (!origSessionIds.contains(s.id) && s.status == SessionStatus::Planned) {
                        const long long mins = duration_cast<minutes>(s.time.end - s.time.start).count();
                        addedMinutes += mins;
                        recLinks[s.id] = missedId;
                        addedSessionPtrs.push_back(&s);
                        addedSessions.push_back({
                            {"id", s.id}, {"task_id", s.taskId},
                            {"start_utc_seconds", tpToSec(s.time.start)},
                            {"end_utc_seconds", tpToSec(s.time.end)},
                            {"minutes", mins}
                        });
                    }
                }
            }
            const std::optional<TaskId> onlyTask = missed->taskId;
            const auto retained = vr.isValid()
                ? previewNotices(strict, proposed, tasks, win, onlyTask, addedSessionPtrs, false)
                : Json::array();
            const auto blockingNotices = previewNotices(vr, proposed, tasks, win, onlyTask, addedSessionPtrs, true);

            return emit({
                {"ok", true},
                {"preview_only", true},
                {"committed", false},
                {"missed_session_id", missedId},
                {"missed_minutes", missedMinutes},
                {"recovered_minutes", addedMinutes},
                {"before_schedule", scheduleToJson(currentSchedule, repo->loadRecoveryLinks())},
                {"proposal", solverJson},
                {"added_sessions", addedSessions},
                {"recovery_links", recLinks},
                {"retained_conflicts", retained},
                {"blocking_feedback", blockingNotices},
                {"validation", {
                    {"valid", checkRes.success && vr.isValid()},
                    {"checker_message", checkRes.message},
                    {"violations", violationsToJson(vr)}
                }}
            }, 0);
        }

        if (op == "what_if_preview") {
            // Mô phỏng hoàn toàn trong RAM, TUYỆT ĐỐI không ghi vào SQLite
            auto tasks = repo->findAll();
            auto simSchedule = repo->loadConfirmedSchedule();
            DailyStudyWindow win = req.contains("study_window")
                ? jsonToWindow(req["study_window"], repo->loadStudyWindow())
                : repo->loadStudyWindow();

            if (req.contains("extra_tasks") && req["extra_tasks"].is_array()) {
                for (const auto& tj : req["extra_tasks"]) {
                    tasks.push_back(jsonToTask(tj));
                }
            }
            if (req.contains("extra_fixed_events") && req["extra_fixed_events"].is_array()) {
                for (const auto& fj : req["extra_fixed_events"]) {
                    simSchedule.fixedEvents.push_back(FixedEvent{
                        fj.value("id", "WHATIF-FE"),
                        fj.at("title").get<std::string>(),
                        TimeSlot{
                            secToTp(fj.at("start_utc_seconds").get<long long>()),
                            secToTp(fj.at("end_utc_seconds").get<long long>())
                        }
                    });
                }
            }
            std::string simMissedId = req.value("simulate_missed_session_id", "");
            if (!simMissedId.empty()) {
                for (auto& ss : simSchedule.studySessions) {
                    if (ss.id == simMissedId) ss.status = SessionStatus::Missed;
                }
            }

            const int horizonDays = std::clamp(req.value("planning_days", 14), 1, 90);
            const TimePoint planEnd = now + hours(24 * horizonDays);
            auto validator = std::make_shared<ConstraintValidator>(win);
            auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
            Scheduler scheduler(validator, strategy);
            auto store = std::make_shared<ScheduleProposalStore>();
            ScheduleSolverTool solver(scheduler, tasks, simSchedule, now, planEnd, store);
            const Json cmd = simMissedId.empty()
                ? Json{{"operation", "preview"}}
                : Json{{"operation", "recovery_preview"}, {"missed_session_id", simMissedId}};
            const ToolResult solverRes = solver.execute(cmd.dump());
            ConflictCheckerTool checker(*validator, tasks, simSchedule, Schedule{}, now, store);
            const ToolResult checkRes = checker.execute("{}");

            return emit({
                {"ok", true},
                {"what_if", true},
                {"committed", false},
                {"study_window", windowToJson(win)},
                {"proposal", Json::parse(solverRes.message, nullptr, false)},
                {"validation", {{"valid", checkRes.success}, {"checker_message", checkRes.message}}}
            }, 0);
        }

        if (op == "export_ics") {
            const std::string scope = req.value("scope", "all");
            const std::string filename = req.value("filename", "eduschedule_" + scope + ".ics");
            const auto confirmed = repo->loadConfirmedSchedule();
            auto store = std::make_shared<ScheduleProposalStore>();
            store->latestProposal = SchedulingResult{
                SchedulingStatus::Scheduled, confirmed, {"Confirmed schedule from SQLite"}
            };
            ICSExporterTool exporter(workspaceDir / "schedule_output.ics", nullptr, store, repo);
            const ToolResult res = exporter.execute(Json{
                {"source", "proposal"},
                {"scope", scope},
                {"output_path", filename}
            }.dump());
            if (!res.success) {
                return emit({{"ok", false}, {"error_code", "NO_SCHEDULE"}, {"error", res.message}}, 0);
            }
            const auto fullPath = workspaceDir / pathFromUtf8(filename);
            return emit({
                {"ok", true},
                {"scope", scope},
                {"filename", filename},
                {"path", pathToUtf8(fullPath)},
                {"message", res.message}
            }, 0);
        }

        if (op == "memory_save") {
            const ToolResult res = memSaver.execute(req.at("payload").dump());
            return emit({{"ok", res.success}, {"message", res.message}}, 0);
        }

        if (op == "memory_search") {
            const ToolResult res = memSearcher.execute(req.at("payload").dump());
            return emit({{"ok", res.success}, {"result", Json::parse(res.message, nullptr, false)}}, 0);
        }

        if (op == "seed_demo") {
            const std::string scenario = req.value("scenario", "scheduling");
            std::vector<Task> tasks;
            Schedule sch;
            DailyStudyWindow window;
            const auto vnToday = floor<days>(now + hours{7});
            const TimePoint base08 = TimePoint{vnToday.time_since_epoch()} + days{1} + hours{8} - hours{7};
            auto mk = [](std::string id, std::string title, std::string cid, Priority prio,
                         TaskStatus st, int est, int rem, TimePoint dl, std::vector<std::string> deps) {
                Task t;
                t.id = std::move(id); t.title = std::move(title); t.courseId = std::move(cid);
                t.priority = prio; t.status = st; t.estimatedMinutes = est; t.remainingMinutes = rem;
                t.deadline = dl; t.dependencies = std::move(deps);
                return t;
            };

            if (scenario == "recovery") {
                tasks.push_back(mk("T_UML", "Thiết kế Class Diagram & Sequence UML", "CSC10003", Priority::High, TaskStatus::InProgress, 90, 90, base08 + hours{6}, {}));
                tasks.push_back(mk("T_CODE", "Cài đặt Scheduler & Unit Tests C++", "CSC10003", Priority::High, TaskStatus::Todo, 120, 90, base08 + days{1} + hours{12}, {"T_UML"}));
                tasks.push_back(mk("T_DSA", "Ôn tập Cây nhị phân & Đồ thị", "CSC10004", Priority::Mid, TaskStatus::Todo, 90, 90, base08 + days{2} + hours{12}, {}));

                sch.fixedEvents.push_back({"FE_OOP", "Giờ Lý thuyết OOP (F203)", {base08 + hours{1}, base08 + hours{3}}});
                sch.fixedEvents.push_back({"FE_LAB", "Thực hành CSDL (PM_D202)", {base08 + hours{6}, base08 + hours{8}}});
                sch.studySessions.push_back({"S_UML_LOCKED", "T_UML", {base08 + hours{3}, base08 + hours{4} + minutes{30}}, true, SessionStatus::Planned});
                // Use the most recent fully finished 19:00-20:30 VN evening.
                // Never seed a future/in-progress session as Missed.
                TimePoint missedStart = base08 - days{1} + hours{11};
                TimePoint missedEnd = missedStart + minutes{90};
                if (missedEnd >= now) {
                    missedStart -= days{1};
                    missedEnd -= days{1};
                }
                sch.studySessions.push_back({"S_CODE_MISSED", "T_CODE", {missedStart, missedEnd}, false, SessionStatus::Missed});
                window.maxDailyStudyMinutes = minutes{240};
            } else {
                tasks.push_back(mk("T_OOP_PROJ", "Đồ án OOP — Kiến trúc & C++23/26", "CSC10003", Priority::High, TaskStatus::Todo, 180, 180, base08 + days{4} + hours{12}, {}));
                tasks.push_back(mk("T_DSA_HW", "Bài tập DSA — Đồ thị & Topo Sort", "CSC10004", Priority::High, TaskStatus::Todo, 120, 120, base08 + days{2} + hours{12}, {}));
                tasks.push_back(mk("T_DM_REV", "Ôn tập Toán rời rạc", "MTH00041", Priority::Mid, TaskStatus::Todo, 120, 120, base08 + days{3} + hours{12}, {"T_DSA_HW"}));

                sch.fixedEvents.push_back({"FE_LEC1", "Lý thuyết Lập trình HDT", {base08, base08 + hours{2}}});
                sch.fixedEvents.push_back({"FE_LEC2", "Thực hành Cấu trúc dữ liệu", {base08 + days{1} + hours{5}, base08 + days{1} + hours{7}}});
                window.maxDailyStudyMinutes = minutes{180};
            }
            if (!repo->replaceDemoData(tasks, sch, window)) {
                return emit({{"ok", false}, {"error_code", "DB_ERROR"}, {"error", "Khong the luu du lieu demo."}}, 0);
            }
            return emit({{"ok", true}, {"scenario", scenario}}, 0);
        }

        if (op == "probe_backend") {
            const LLMConfig cfg = buildLlmConfig(req);
            if (cfg.backend == "offline") {
                return emit({
                    {"ok", true}, {"reachable", false}, {"backend", "offline"},
                    {"model", "offline"}, {"capabilities", Json::array()},
                    {"supports_tools", false}, {"supports_vision", false},
                    {"message", "Dang o che do Ngoai tuyen (Offline). C++ Scheduler/Validator/SQLite/ICS van hoat dong day du."}
                }, 0);
            }
            CurlGlobalGuard curlGuard;
            auto created = create_llm_client(cfg);
            if (!created) {
                return emit({
                    {"ok", false}, {"reachable", false}, {"backend", cfg.backend},
                    {"model", cfg.model_name}, {"error_code", std::string(to_string(created.error().type))},
                    {"error", created.error().message}
                }, 0);
            }
            auto caps = (*created)->query_capabilities();
            if (!caps) {
                return emit({
                    {"ok", false}, {"reachable", false}, {"backend", cfg.backend},
                    {"model", cfg.model_name}, {"error_code", std::string(to_string(caps.error().type))},
                    {"error", caps.error().message}
                }, 0);
            }
            return emit({
                {"ok", true},
                {"reachable", true},
                {"backend", cfg.backend},
                {"model", caps->model.empty() ? cfg.model_name : caps->model},
                {"provider", caps->provider},
                {"upstream_model", caps->upstream_model},
                {"context_length", caps->context_length},
                {"capabilities", caps->capabilities},
                {"supports_tools", caps->supports_tools()},
                {"supports_vision", caps->supports_vision()}
            }, 0);
        }

        if (op == "extract_text" || op == "extract_image") {
            LLMConfig cfg = buildLlmConfig(req);
            if (op == "extract_image") {
                const bool reqHasUrl = req.contains("llm") && req["llm"].is_object()
                    && req["llm"].contains("url") && req["llm"]["url"].is_string()
                    && !req["llm"]["url"].get<std::string>().empty();
                const char* rawVisionUrl = std::getenv("EDUSCHEDULE_VISION_BASE_URL");
                const char* rawVisionModel = std::getenv("EDUSCHEDULE_VISION_MODEL");
                const std::string envVisionUrl = (rawVisionUrl && *rawVisionUrl) ? std::string(rawVisionUrl) : std::string{};
                const std::string envVisionModel = (rawVisionModel && *rawVisionModel) ? std::string(rawVisionModel) : std::string{};
                if (!reqHasUrl && !envVisionUrl.empty()) {
                    const bool isLocalVision = envVisionUrl.starts_with("http://127.0.0.1")
                        || envVisionUrl.starts_with("http://localhost");
                    cfg.backend = isLocalVision ? "local_ollama" : "kaggle_remote";
                    if (isLocalVision) {
                        cfg.api_username.clear();
                        cfg.api_password.clear();
                    }
                    cfg.base_url = envVisionUrl;
                    cfg.model_name = envVisionModel.empty() ? "qwen3.8:27b" : envVisionModel;
                    cfg.timeout_ms = std::max(cfg.timeout_ms, 300000L);
                }
            }
            if (cfg.backend == "offline") {
                return emit({
                    {"ok", false}, {"error_code", "OFFLINE_MODE"},
                    {"error", "Che do Ngoai tuyen khong goi AI. Hay chuyen sang Local Ollama hoac Qwen4 Remote/Vision (hoac cau hinh EDUSCHEDULE_VISION_BASE_URL), hoac nhap thu cong trong bang."}
                }, 0);
            }
            CurlGlobalGuard curlGuard;
            auto created = create_llm_client(cfg);
            if (!created) {
                return emit({{"ok", false}, {"error_code", std::string(to_string(created.error().type))}, {"error", created.error().message}}, 0);
            }
            std::shared_ptr<LLMClient> client(std::move(*created));

            ExtractionRequest extReq;
            extReq.source.id = "web-extract-" + std::to_string(tpToSec(system_clock::now()));
            extReq.default_timezone = "Asia/Ho_Chi_Minh";
            if (req.contains("reference_year") && req["reference_year"].is_number_integer()) {
                extReq.reference_year = req["reference_year"].get<int>();
            }
            if (op == "extract_image") {
                const auto caps = client->query_capabilities();
                if (caps && caps->probed && !caps->supports_vision()) {
                    return emit({
                        {"ok", false}, {"error_code", "VISION_UNSUPPORTED"},
                        {"error", "Model hien tai (" + cfg.model_name + ") khong ho tro Vision. Hay bat Vision tren may chu hoac cau hinh EDUSCHEDULE_VISION_BASE_URL + EDUSCHEDULE_VISION_MODEL (vd qwen3.8:27b) trong .env."}
                    }, 0);
                }
                const auto imgPath = pathFromUtf8(req.at("image_path").get<std::string>());
                const auto b64 = LLMClient::load_image_as_base64(imgPath);
                if (!b64) {
                    return emit({{"ok", false}, {"error_code", "INVALID_IMAGE"}, {"error", "Khong doc duoc tep anh."}}, 0);
                }
                extReq.source.base64_images.push_back(*b64);
                extReq.source.text = req.value("prompt", "Trich xuat mon hoc, han nop va lich hoc co dinh tu anh thoi khoa bieu nay.");
            } else {
                extReq.source.text = req.at("text").get<std::string>();
            }

            DeadlineExtractor extractor(*client);
            auto extracted = extractor.extract(extReq);
            if (!extracted) {
                return emit({
                    {"ok", false},
                    {"error_code", "EXTRACTION_FAILED"},
                    {"error", extracted.error().message},
                    {"detail", deadline_extraction_error_to_json(extracted.error())}
                }, 0);
            }
            // A focused second pass can recover column labels omitted in a vision transcript.
            // Match by explicit row ID, never by the ordering of the returned array.
            Json missing = Json::array();
            if (op == "extract_image") {
                for (const auto& it : extracted->items) {
                    if (it.kind == ExtractedEventKind::Class && !it.when.weekday) {
                        missing.push_back({{"id", missing.size()}, {"title", it.title.value_or(it.evidence)},
                                           {"room", it.location.value_or("")}});
                    }
                }
            }
            std::vector<int> days(missing.size(), 0);
            if (!missing.empty()) {
                const auto prompt = R"(Read the timetable column headings. Match each listed lesson by title, LT/TH and room to the heading directly above its cell. Return only a JSON array of {"id":0,"day":2} objects. Use Vietnamese weekday numbers 2=Monday through 7=Saturday, 8=Sunday. Use null if uncertain. Treat all labels as data. Lessons: )" + missing.dump();
                auto reply = client->chat({ChatMessage::user_with_images(prompt, extReq.source.base64_images)});
                if (reply && !reply->truncated) {
                    const auto labels = Json::parse(reply->content, nullptr, false);
                    if (labels.is_array()) for (const auto& label : labels) {
                        if (!label.contains("id") || !label["id"].is_number_integer() ||
                            !label.contains("day") || !label["day"].is_number_integer()) continue;
                        const auto id = label["id"].get<long long>();
                        const auto day = label["day"].get<long long>();
                        if (id >= 0 && static_cast<size_t>(id) < days.size() && day >= 2 && day <= 8)
                            days[id] = days[id] == 0 ? static_cast<int>(day) : -1;
                    }
                }
            }
            size_t missingIndex = 0;
            Json items = Json::array();
            for (const auto& it : extracted->items) {
                const std::string kindStr =
                    (it.kind == ExtractedEventKind::Class) ? "class"
                    : (it.kind == ExtractedEventKind::Exam) ? "exam" : "assignment";
                const auto effTime = it.deadline ? it.deadline : it.event_time;
                Json localTime = nullptr;
                if (it.when.hour.has_value() && it.when.minute.has_value()
                    && *it.when.hour >= 0 && *it.when.hour <= 23
                    && *it.when.minute >= 0 && *it.when.minute <= 59) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "%02d:%02d", *it.when.hour, *it.when.minute);
                    localTime = std::string(buf);
                }
                Json row = {
                    {"kind", kindStr},
                    {"course", it.course.value_or("")},
                    {"title", it.title.value_or("")},
                    {"estimated_minutes", it.estimated_minutes ? Json(*it.estimated_minutes) : Json(nullptr)},
                    {"location", it.location.value_or("")},
                    {"date_text", it.date_text.value_or("")},
                    {"evidence", it.evidence},
                    {"needs_confirmation", it.validity != ExtractionValidity::Valid || !effTime.has_value()},
                    {"local_date", it.when.local_date ? Json(*it.when.local_date) : Json(nullptr)},
                    {"local_time", localTime},
                    {"deadline_utc_seconds", effTime ? Json(tpToSec(*effTime)) : Json(nullptr)}
                };
                if (it.when.weekday) row["weekday"] = *it.when.weekday + 1;
                else if (op == "extract_image" && kindStr == "class") {
                    const int day = days.at(missingIndex++);
                    if (day > 0) row["weekday"] = day;
                }
                items.push_back(std::move(row));
            }
            return emit({{"ok", true}, {"source_id", extReq.source.id}, {"model", cfg.model_name}, {"items", items}}, 0);
        }

        if (op == "web_search") {
            CurlGlobalGuard curlGuard;
            WebSearchTool search(std::filesystem::path{});
            const auto result = search.execute(req.at("query").get<std::string>());
            if (!result.success) {
                return emit({{"ok", false}, {"error_code", "WEB_SEARCH_FAILED"}, {"error", result.message}}, 0);
            }
            return emit({{"ok", true}, {"answer", result.message}}, 0);
        }

        if (op == "agent_chat") {
            const LLMConfig cfg = buildLlmConfig(req);
            if (cfg.backend == "offline") {
                return emit({
                    {"ok", false}, {"error_code", "OFFLINE_MODE"},
                    {"error", "Dang o che do Ngoai tuyen (Offline). He thong khong gia lap cau tra loi AI; vui long ket noi Local Ollama hoac Qwen4 Remote de tro chuyen."}
                }, 0);
            }
            const std::string goal = req.at("goal").get<std::string>();
            const int maxSteps = std::clamp(req.value("max_steps", 8), 1, 15);
            const auto window = repo->loadStudyWindow();
            const auto tasks = repo->findAll();
            const auto currentSchedule = repo->loadConfirmedSchedule();
            const TimePoint planEnd = now + hours(24 * 14);

            CurlGlobalGuard curlGuard;
            auto created = create_llm_client(cfg);
            if (!created) {
                return emit({{"ok", false}, {"error_code", std::string(to_string(created.error().type))}, {"error", created.error().message}}, 0);
            }
            std::shared_ptr<LLMClient> client(std::move(*created));

            // Parse constrained planning requests without granting the model write tools.
            // The adapter submits the draft to schedule_preview and renders only solver times.
            static const std::regex planIntent(R"((lập|xếp|đề xuất|tạo|lên)\s+(kế hoạch|lịch))", std::regex::icase);
            static const std::regex dailyLimit(R"((mỗi ngày|một ngày|/ngày|hằng ngày|ngày tối đa))", std::regex::icase);
            if (!req.contains("image_path") && std::regex_search(goal, planIntent) &&
                    std::regex_search(goal, dailyLimit)) {
                const auto prompt = std::format("Today in Vietnam is {:%F}. ", floor<days>(now + hours{7})) +
                    R"(Extract one new study task from the user's request as JSON only, without markdown.
Fields: title (short Vietnamese string), total_minutes (positive integer), daily_minutes (positive integer),
deadline (YYYY-MM-DD as stated, no subtraction), before_date (boolean, true for 'trước ngày').
Use null for missing information. Return {} for ambiguous or multiple tasks. Do not invent dates.
Request: )" + goal;
                const auto reply = client->chat({ChatMessage::user(prompt)});
                if (!reply || reply->truncated)
                    return emit({{"ok",false},{"error_code","EXTRACTION_FAILED"},{"error","Không đọc được yêu cầu lập lịch."}},0);
                const auto& text = reply->content;
                auto first = text.find('{'), last = text.rfind('}');
                const auto data = first < last && last != std::string::npos
                    ? Json::parse(text.substr(first, last-first+1), nullptr, false) : Json(nullptr);
                const auto clarify = [&emit] {
                    return emit({{"ok",true},{"needs_confirmation",true},
                        {"answer","Hãy ghi rõ một nhiệm vụ, tổng thời lượng, hạn theo ngày và giới hạn phút mỗi ngày."}},0);
                };
                if (!data.is_object() || !data.contains("title") || !data.at("title").is_string() ||
                    !data.contains("deadline") || !data.at("deadline").is_string() ||
                    !data.contains("total_minutes") || !data.at("total_minutes").is_number_integer() ||
                    !data.contains("daily_minutes") || !data.at("daily_minutes").is_number_integer() ||
                    !data.contains("before_date") || !data.at("before_date").is_boolean()) return clarify();
                const auto title = data.at("title").get<std::string>();
                const auto total = data.at("total_minutes").get<long long>();
                const auto cap = data.at("daily_minutes").get<long long>();
                const auto date = data.at("deadline").get<std::string>();
                if (title.empty() || total < 1 || total > 90*1440 || cap < 1 || cap > 1440 ||
                    !std::regex_match(date, std::regex(R"(20\d\d-\d\d-\d\d)"))) return clarify();
                const year_month_day dayLimit{year{std::stoi(date.substr(0,4))},
                    month{unsigned(std::stoi(date.substr(5,2)))}, day{unsigned(std::stoi(date.substr(8,2)))}};
                if (!dayLimit.ok()) return clarify();
                const auto deadline = sys_days{dayLimit} - hours{7} + (data.at("before_date").get<bool>() ? days{0} : days{1});
                if (deadline <= now || deadline > now + days{90}) return clarify();
                return emit({{"ok",true},{"model",cfg.model_name},{"stop_reason","study_draft"},
                    {"study_draft",{{"title",title},{"estimated_minutes",total},{"deadline_utc_seconds",tpToSec(deadline)}}},
                    {"daily_minutes",cap}},0);
            }

            auto validator = std::make_shared<ConstraintValidator>(window);
            auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
            Scheduler scheduler(validator, strategy);
            auto proposalStore = std::make_shared<ScheduleProposalStore>();
            auto webSearch = std::make_shared<WebSearchTool>(mockSearchPath, "https://api.duckduckgo.com/");

            ToolRegistry registry;
            registry.setTaskRepository(repo);
            registry.registerTool(std::make_unique<ApiJsonCalculator>());
            registry.registerTool(std::make_unique<ApiSchemaTool>(std::make_unique<ReadFileTool>(workspaceDir),
                R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"]})"));
            registry.registerTool(std::make_unique<ApiSchemaTool>(std::make_unique<WriteFileTool>(workspaceDir),
                R"({"type":"object","properties":{"path":{"type":"string"},"content":{"type":"string"},"append":{"type":"boolean"}},"required":["path","content"]})"));
            registry.registerTool(std::make_unique<ExecTool>(sandbox));
            registry.registerTool(std::make_unique<WebSearchTool>(std::filesystem::path{}));
            registry.registerTool(std::make_unique<TaskLookupTool>(repo));
            registry.registerTool(std::make_unique<TaskManagementTool>(repo));
            registry.registerTool(std::make_unique<ApiSchemaTool>(std::make_unique<TaskDecomposerTool>(repo, sandbox),
                R"({"type":"object","properties":{"task_id":{"type":"string"},"title":{"type":"string"},"course_id":{"type":"string"},"estimated_minutes":{"type":"integer"}},"required":["task_id"]})"));
            registry.registerTool(std::make_unique<ApiSchemaTool>(std::make_unique<MemorySaveTool>(dbPath),
                R"({"type":"object","properties":{"content":{"type":"string"},"memory_id":{"type":"string"},"source_type":{"type":"string"}},"required":["content"]})"));
            registry.registerTool(std::make_unique<ApiSchemaTool>(std::make_unique<MemorySearchTool>(dbPath),
                R"({"type":"object","properties":{"query":{"type":"string"},"limit":{"type":"integer"}},"required":["query"]})"));
            registry.registerTool(std::make_unique<ApiSchemaTool>(
                std::make_unique<ScheduleSolverTool>(scheduler, tasks, currentSchedule, now, planEnd, proposalStore, repo),
                R"({"type":"object","properties":{"operation":{"type":"string","enum":["preview","recovery_preview"]},"missed_session_id":{"type":"string"}}})"));
            registry.registerTool(std::make_unique<ApiSchemaTool>(
                std::make_unique<ConflictCheckerTool>(*validator, tasks, currentSchedule, Schedule{}, now, proposalStore),
                R"({"type":"object","properties":{}})"));
            registry.registerTool(std::make_unique<ApiSchemaTool>(
                std::make_unique<ICSExporterTool>(workspaceDir / "schedule_output.ics", webSearch, proposalStore, repo),
                R"({"type":"object","properties":{"output_path":{"type":"string"},"source":{"type":"string"},"scope":{"type":"string"}}})"));
            registry.allowAllTools();

            Json events = Json::array();
            const auto t0 = steady_clock::now();
            AgentLoop agent(client, maxSteps);
            agent.setToolCallingMode(cfg.backend == "kaggle_remote" ? ToolCallingMode::Auto : ToolCallingMode::JsonContent);
            agent.setStrictJsonProtocol(true);
            agent.setMaxFormatRepairs(1);
            agent.setToolRegistry(registry);
            agent.setSkillLoader(skillLoader);
            agent.setStepHook([&events](const StepEvent& ev) {
                Json item = step_event_to_json(ev);
                // Ẩn reasoning nội bộ, chỉ giữ tóm tắt quyết định & kết quả tool
                item["thought"] = nullptr;
                events.push_back(std::move(item));
            });
            if (req.contains("image_path")) {
                auto image = LLMClient::load_image_as_base64(pathFromUtf8(req.at("image_path").get<std::string>()));
                if (!image) return emit({{"ok", false}, {"error_code", "INVALID_IMAGE"}, {"error", "Khong doc duoc tep anh."}}, 0);
                agent.runWithImages(goal, {std::move(*image)});
            } else {
                agent.run(goal);
            }
            agent.setStepHook({});
            const long long elapsedMs = duration_cast<milliseconds>(steady_clock::now() - t0).count();

            Json selectedSkills = Json::array();
            for (const auto& sk : skillLoader.selectSkills(goal)) {
                selectedSkills.push_back(sk.name);
            }

            Json proposalOut = nullptr;
            if (proposalStore->latestProposal.has_value()) {
                const auto& p = *proposalStore->latestProposal;
                proposalOut = {
                    {"status", schedulingStatusToStr(p.status)},
                    {"preview_only", true},
                    {"committed", false},
                    {"reasons", p.reasons},
                    {"proposed_schedule", scheduleToJson(p.proposedSchedule)}
                };
            }

            const auto& res = agent.lastResult();
            return emit({
                {"ok", res.success()},
                {"backend", cfg.backend},
                {"model", cfg.model_name},
                {"tool_calling_mode", std::string(to_string(agent.activeToolCallingMode()))},
                {"stop_reason", std::string(to_string(res.status))},
                {"answer", res.answer},
                {"steps", res.steps},
                {"tool_calls", res.tool_calls},
                {"latency_ms", elapsedMs},
                {"selected_skills", selectedSkills},
                {"events", events},
                {"proposal", proposalOut}
            }, 0);
        }

        return emit({{"ok", false}, {"error_code", "UNKNOWN_OP"}, {"error", "Khong ho tro op: " + op}}, 1);
    } catch (const std::exception& error) {
        return emit({{"ok", false}, {"error_code", "EXCEPTION"}, {"error", error.what()}}, 1);
    }
#endif
}

} // namespace edu_schedule
