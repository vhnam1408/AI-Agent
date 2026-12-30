#include "models/sqlite_task_repository.h"
#include "tools/memory_tool.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace edu_schedule;

namespace {

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        std::exit(1);
    }
}

bool sameTask(const std::optional<Task>& a, const Task& b) {
    return a.has_value() &&
           a->id == b.id &&
           a->title == b.title &&
           a->courseId == b.courseId &&
           a->deadline == b.deadline &&
           a->estimatedMinutes == b.estimatedMinutes &&
           a->remainingMinutes == b.remainingMinutes &&
           a->priority == b.priority &&
           a->status == b.status &&
           a->dependencies == b.dependencies;
}

} // namespace

int main() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
    std::cout << "=== [TASK-20 Part A] Unit Test: SqliteTaskRepository ===\n";

    std::error_code ec;
    const auto dbPath = std::filesystem::temp_directory_path() / "eduschedule_task20_test.db";
    const auto sharedDbPath = std::filesystem::temp_directory_path() / "eduschedule_task20_shared.db";
    std::filesystem::remove(dbPath, ec);
    std::filesystem::remove(sharedDbPath, ec);

    const TimePoint baseDeadline = std::chrono::system_clock::now() + std::chrono::hours{24};

    const Task t1{"T1", "Thiết kế UML", "CS202", baseDeadline, 120, 90, Priority::High, TaskStatus::InProgress, {}};
    const Task t2{"T2", "Cài đặt SQLite Repo", "CS202", baseDeadline + std::chrono::hours{48}, 180, 180, Priority::Mid, TaskStatus::Todo, {"T1"}};
    const Task t3{"T3", "Ôn tập Giải tích", "MTH101", std::nullopt, 60, 0, Priority::Low, TaskStatus::Done, {}};

    // 1. Phiên 1: Validation, add, exists, count, findById
    {
        SqliteTaskRepository repo(dbPath);
        check(!repo.add(Task{}), "Phải từ chối Task có ID rỗng");
        check(!repo.add(Task{"BAD", "", "", std::nullopt, 30, 60, Priority::Mid, TaskStatus::Todo, {}}), "Phải từ chối remaining > estimated");

        const bool okAdd = repo.add(t1) && repo.add(t2) && repo.add(t3);
        check(okAdd && repo.count() == 3, "Thêm 3 Task hợp lệ thành công");
        check(!repo.add(t1), "Không cho phép thêm trùng ID");
        check(repo.exists("T1") && !repo.exists("NONE"), "Kiểm tra exists() chính xác");

        check(sameTask(repo.findById("T2"), t2), "findById() trả về đúng toàn bộ trường của Task");
    }
    std::cout << "  [PASS] 1. Validation & CRUD thêm mới / tra cứu\n";

    // 2. Phiên 2: Lưu trữ bền vững qua nhiều lần đóng/mở DB, lọc, sửa, xóa, chống SQL Injection
    check(std::filesystem::exists(dbPath), "Tệp .db phải tồn tại trên ổ cứng");
    {
        SqliteTaskRepository repo(dbPath);
        check(repo.count() == 3 && repo.findAll().size() == 3, "Dữ liệu bền vững sau khi mở lại tệp SQLite");
        check(repo.findByCourse("CS202").size() == 2, "findByCourse(CS202) trả về đúng 2 Task");
        check(repo.findByStatus(TaskStatus::Done).size() == 1, "findByStatus(Done) trả về đúng 1 Task");

        Task updated = t2;
        updated.title = "Hoàn thành TASK-20 Phần A";
        updated.status = TaskStatus::Done;
        updated.remainingMinutes = 0;
        const bool okUpdate = repo.update(updated);
        check(okUpdate && sameTask(repo.findById("T2"), updated), "update() cập nhật dữ liệu chính xác");
        check(!repo.update(Task{"GHOST", "", "", std::nullopt, 30, 30, Priority::Mid, TaskStatus::Todo, {}}), "update() từ chối ID lạ");

        Task dependent = updated;
        dependent.dependencies = {"T3"};
        check(repo.update(dependent), "Có thể lưu nhiệm vụ phụ thuộc T3");
        check(!repo.remove("T3") && sameTask(repo.findById("T2"), dependent) && repo.exists("T3"),
              "T05: chặn xóa task còn được tham chiếu và giữ nguyên quan hệ phụ thuộc");
        check(repo.update(updated), "Có thể bỏ phụ thuộc T3");
        const bool okRemove = repo.remove("T3");
        const bool okRemoveAgain = !repo.remove("T3");
        check(okRemove && okRemoveAgain && repo.count() == 2, "remove() xóa đúng Task");

        const Task sqli{"T'; DROP TABLE tasks;--", "Bảo mật ' OR '1'='1", "CS202", std::nullopt, 30, 15, Priority::Mid, TaskStatus::Todo, {}};
        const bool okSqli = repo.add(sqli);
        check(okSqli && sameTask(repo.findById(sqli.id), sqli), "Chống SQL Injection an toàn tuyệt đối");

        repo.clear();
        check(repo.count() == 0, "clear() làm sạch toàn bộ Task");
    }
    std::cout << "  [PASS] 2. Persistence, bộ lọc, update(), remove(), clear() & chống SQL Injection\n";

    // 3. Tương thích dùng chung tệp .db với MemorySaveTool (TASK-12) & đa hình ITaskRepository
    {
        MemorySaveTool memSave(sharedDbPath);
        const auto saveRes = memSave.execute("Ghi chú môn OOP");
        check(saveRes.success, "MemorySaveTool tạo DB trước thành công");

        std::unique_ptr<ITaskRepository> polyRepo = std::make_unique<SQLiteTaskRepository>(sharedDbPath);
        const bool okPoly = polyRepo->add(t1);
        check(okPoly && sameTask(polyRepo->findById("T1"), t1), "Đa hình ITaskRepository hoạt động tốt trên DB dùng chung");

        MemorySearchTool memSearch(sharedDbPath);
        const auto searchRes = memSearch.execute("OOP");
        check(searchRes.success && searchRes.message.find("OOP") != std::string::npos, "Bảng memories vẫn nguyên vẹn");
    }
    std::cout << "  [PASS] 3. Dùng chung tệp SQLite với MemoryTool & đa hình ITaskRepository\n";

    const TimePoint start{std::chrono::seconds{1800000000}};
    const TimeSlot original{start, start + std::chrono::hours{1}};
    const TimeSlot moved{original.end, original.end + std::chrono::minutes{30}};
    {
        SqliteTaskRepository repo(dbPath);
        check(repo.add(t1), "Create task for confirmed schedule");
        check(!repo.loadStudyWindow().maxDailyStudyMinutes, "Default window has no daily limit");
        DailyStudyWindow window;
        window.start = std::chrono::hours{9};
        window.maxDailyStudyMinutes = std::chrono::minutes{180};
        check(repo.saveStudyWindow(window), "Save study window");
        window.maxDailyStudyMinutes = std::chrono::minutes{0};
        check(!repo.saveStudyWindow(window), "Reject invalid limit");
        check(repo.addFixedEvent({"F1", "Lecture", original}), "Add fixed event");
        Schedule schedule = repo.loadConfirmedSchedule();
        schedule.studySessions.push_back({"S1", t1.id, moved});
        check(repo.saveConfirmedScheduleAtomic(schedule, {{"S1", "missed"}}), "Save recovery link");
        check(repo.saveConfirmedScheduleAtomic(schedule), "Replace schedule and retain recovery link");
        // Thay thế S1 bằng một phiên học mới (khác khung giờ) không truyền recoveryLinks -> không kế thừa nhầm link cũ
        Schedule reusedIdSchedule = schedule;
        reusedIdSchedule.studySessions.front().time = TimeSlot{moved.end, moved.end + std::chrono::hours{1}};
        check(repo.saveConfirmedScheduleAtomic(reusedIdSchedule), "Replace S1 with new time slot");
        check(repo.loadRecoveryLinks().empty(),
              "Khong duoc ke thua nham recovered_from_session_id khi trung session_id nhung khac phien");
        // Khôi phục lại schedule gốc kèm recovery link để kiểm tra bước đọc lại bên dưới
        check(repo.saveConfirmedScheduleAtomic(schedule, {{"S1", "missed"}}), "Restore recovery link");
        schedule.fixedEvents.clear();
        schedule.studySessions.push_back({"S2", "unknown", original});
        check(!repo.saveConfirmedScheduleAtomic(schedule), "Rollback on missing task");
        check(!repo.replaceDemoData({t2, t2}, {}, {}), "Rollback interrupted demo reset");
        check(repo.exists(t1.id) && !repo.exists(t2.id), "Keep original tasks after failed reset");
    }
    {
        SqliteTaskRepository repo(dbPath);
        const auto window = repo.loadStudyWindow();
        check(window.start == std::chrono::hours{9} && window.maxDailyStudyMinutes == std::chrono::minutes{180},
              "Study window persists across connections");
        const auto schedule = repo.loadConfirmedSchedule();
        check(schedule.fixedEvents.size() == 1 && schedule.fixedEvents.front().id == "F1" &&
              schedule.studySessions.size() == 1 && repo.loadRecoveryLinks().at("S1") == "missed",
              "Failed replacement preserves both tables and recovery links");
        check(repo.removeFixedEvent("F1"), "Remove fixed event");
        check(repo.moveStudySession("S1", original), "Move study session");
        check(repo.updateStudySessionStatus("S1", SessionStatus::Planned, true), "Lock study session");
        check(repo.updateStudySessionStatus("S1", SessionStatus::Completed), "Update status");
        const auto sessions = repo.loadStudySessions();
        check(sessions.size() == 1 && sessions.front().status == SessionStatus::Completed &&
              sessions.front().isLocked && sessions.front().time.start == start, "Keep lock and moved time");
        repo.clearSchedule();
        check(repo.loadStudySessions().empty() && repo.loadFixedEvents().empty() && repo.exists(t1.id),
              "Clearing schedule preserves tasks");
    }
    std::cout << "  [PASS] 4. Confirmed schedule, recovery, rollback and study window\n";

    std::filesystem::remove(dbPath, ec);
    std::filesystem::remove(sharedDbPath, ec);
    std::cout << "=== ALL SQLITE TASK REPOSITORY TESTS PASSED! ===\n";
    return 0;
}
