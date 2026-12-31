#pragma once

#include "TaskRepository.h"
#include "../scheduler/constraint_validator.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct sqlite3;

namespace edu_schedule {

// ============================================================================
// SqliteTaskRepository: Kho lưu trữ bền vững trên SQLite (Tasks, FixedEvents,
// StudySessions đã xác nhận & cấu hình StudyWindow)
//
// Cài đặt đầy đủ hợp đồng ITaskRepository để thay thế tương thích (Liskov) cho
// InMemoryTaskRepository mà không cần sửa đổi tầng nghiệp vụ hay các Tool khác:
// - Quản lý vòng đời kết nối sqlite3* và sqlite3_stmt* tự động bằng RAII.
// - Dùng prepared statements cho tham số truy vấn.
// - Đảm bảo toàn vẹn giao dịch (Transaction/Rollback) và khóa ngoại (Foreign Keys).
// ============================================================================
class SqliteTaskRepository final : public ITaskRepository {
public:
    explicit SqliteTaskRepository(std::filesystem::path dbPath = "eduschedule.db");
    ~SqliteTaskRepository() override;

    SqliteTaskRepository(const SqliteTaskRepository&) = delete;
    SqliteTaskRepository& operator=(const SqliteTaskRepository&) = delete;

    SqliteTaskRepository(SqliteTaskRepository&&) noexcept;
    SqliteTaskRepository& operator=(SqliteTaskRepository&&) noexcept;

    bool add(const Task& task) override;
    [[nodiscard]] std::optional<Task> findById(std::string_view id) const override;
    [[nodiscard]] std::vector<Task> findAll() const override;
    [[nodiscard]] std::vector<Task> findByCourse(std::string_view courseId) const override;
    [[nodiscard]] std::vector<Task> findByStatus(TaskStatus status) const override;
    bool update(const Task& task) override;
    bool remove(std::string_view id) override;
    [[nodiscard]] bool exists(std::string_view id) const noexcept override;
    [[nodiscard]] std::size_t count() const noexcept override;
    void clear() noexcept override;

    // ── Lưu trữ bền vững lịch đã xác nhận (FixedEvent & StudySession) ────────
    struct Recurrence {
        std::string seriesId;
        std::string rule;
        long long untilSec = 0;
    };
    [[nodiscard]] std::unordered_map<std::string, Recurrence> loadRecurrences() const;
    bool applyFixedEventChanges(const std::vector<FixedEvent>& upserts,
        const std::vector<std::string>& removals,
        std::optional<Recurrence> recurrence = std::nullopt);
    bool markExpiredSessions(TimePoint now);
    bool addSessionWithTask(const StudySession& session, std::optional<Task> newTask = std::nullopt);
    bool addFixedEvent(const FixedEvent& event);
    bool removeFixedEvent(std::string_view eventId);
    [[nodiscard]] std::vector<FixedEvent> loadFixedEvents() const;

    [[nodiscard]] std::vector<StudySession> loadStudySessions() const;
    [[nodiscard]] Schedule loadConfirmedSchedule() const;

    // Lưu nguyên tử (atomic transaction + rollback) toàn bộ lịch đã được ConstraintValidator xác minh.
    bool saveConfirmedScheduleAtomic(
        const Schedule& schedule,
        const std::unordered_map<std::string, std::string>& recoveryLinks = {},
        std::optional<DailyStudyWindow> window = std::nullopt,
        const Task* newTask = nullptr);

    bool replaceDemoData(const std::vector<Task>& tasks, const Schedule& schedule,
                         const DailyStudyWindow& window);

    bool updateStudySessionStatus(
        std::string_view sessionId,
        SessionStatus status,
        std::optional<bool> isLocked = std::nullopt);

    [[nodiscard]] std::pair<Task, Schedule> previewTaskCompletionSync(
        const Task& task, TimePoint now, bool preserveExplicitRemaining = false) const;
    bool updateTaskWithSessionSync(
        const Task& task, TimePoint now, bool preserveExplicitRemaining = false);

    bool moveStudySession(std::string_view sessionId, TimeSlot newSlot);
    [[nodiscard]] std::unordered_map<std::string, std::string> loadRecoveryLinks() const;
    void clearSchedule() noexcept;

    // ── Lưu trữ cấu hình khung giờ học & giới hạn phút/ngày ─────────────────
    bool saveStudyWindow(const DailyStudyWindow& window);
    [[nodiscard]] DailyStudyWindow loadStudyWindow() const;

private:
    struct DbDeleter {
        void operator()(sqlite3* db) const noexcept;
    };

    std::filesystem::path dbPath_;
    std::unique_ptr<sqlite3, DbDeleter> db_;
};

// Bí danh tương thích với tên gọi trong tài liệu thiết kế TaskRepository.h
using SQLiteTaskRepository = SqliteTaskRepository;

} // namespace edu_schedule
