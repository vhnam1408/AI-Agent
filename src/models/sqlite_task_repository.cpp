#include "sqlite_task_repository.h"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <charconv>
#include <chrono>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace edu_schedule {

namespace {

struct StmtDeleter {
    void operator()(sqlite3_stmt* stmt) const noexcept {
        if (stmt != nullptr) sqlite3_finalize(stmt);
    }
};
using StmtPtr = std::unique_ptr<sqlite3_stmt, StmtDeleter>;

bool execSql(sqlite3* db, const char* sql) noexcept {
    return db != nullptr && sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

// Roll back on a failed statement, failed commit, or exception.
struct WriteTransaction {
    sqlite3* db;
    const bool nested;
    bool active;

    explicit WriteTransaction(sqlite3* connection) noexcept
        : db(connection), nested(db && !sqlite3_get_autocommit(db)),
          active(execSql(db, nested ? "SAVEPOINT repo_write;" : "BEGIN IMMEDIATE;")) {}

    WriteTransaction(const WriteTransaction&) = delete;
    WriteTransaction& operator=(const WriteTransaction&) = delete;

    bool commit() noexcept {
        if (!active || !execSql(db, nested ? "RELEASE repo_write;" : "COMMIT;")) return false;
        active = false;
        return true;
    }

    ~WriteTransaction() {
        if (active) {
            (void)execSql(db, nested ? "ROLLBACK TO repo_write; RELEASE repo_write;" : "ROLLBACK;");
        }
    }
};

bool deleteSchedule(sqlite3* db) noexcept {
    return execSql(db, "DELETE FROM study_sessions; DELETE FROM fixed_events;");
}

int bindText(sqlite3_stmt* stmt, int index, std::string_view text) noexcept {
    const char* ptr = text.empty() ? "" : text.data();
    return sqlite3_bind_text(stmt, index, ptr, static_cast<int>(text.size()), SQLITE_TRANSIENT);
}

std::string colText(sqlite3_stmt* stmt, int col) {
    if (sqlite3_column_type(stmt, col) == SQLITE_NULL) return {};
    const auto* raw = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
    const int len = sqlite3_column_bytes(stmt, col);
    return (raw != nullptr && len > 0) ? std::string(raw, static_cast<std::size_t>(len)) : std::string{};
}

bool hasColumn(sqlite3* db, std::string_view colName) {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(tasks);", -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        if (colText(stmt.get(), 1) == colName) return true;
    }
    return false;
}

bool initSchema(sqlite3* db) {
    const char* sql = R"SQL(
CREATE TABLE IF NOT EXISTS courses (
    course_id   TEXT PRIMARY KEY,
    course_name TEXT NOT NULL,
    lecturer    TEXT
);
CREATE TABLE IF NOT EXISTS tasks (
    task_id             TEXT PRIMARY KEY,
    course_id           TEXT,
    title               TEXT NOT NULL,
    description         TEXT,
    priority            INTEGER NOT NULL DEFAULT 3 CHECK (priority BETWEEN 1 AND 5),
    status              TEXT NOT NULL DEFAULT 'To-do'
                        CHECK (status IN ('To-do', 'In-Progress', 'Done', 'Cancelled', 'Blocked')),
    estimated_duration  INTEGER CHECK (estimated_duration IS NULL OR estimated_duration >= 0),
    actual_duration     INTEGER CHECK (actual_duration IS NULL OR actual_duration >= 0),
    remaining_duration  INTEGER NOT NULL DEFAULT 0 CHECK (remaining_duration >= 0),
    deadline_utc        TEXT,
    dependencies_json   TEXT NOT NULL DEFAULT '[]',
    created_at_utc      TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now')),
    updated_at_utc      TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now')),
    FOREIGN KEY (course_id) REFERENCES courses(course_id) ON DELETE CASCADE
);
CREATE TABLE IF NOT EXISTS fixed_events (
    event_id          TEXT PRIMARY KEY,
    title             TEXT NOT NULL,
    start_utc_seconds INTEGER NOT NULL,
    end_utc_seconds   INTEGER NOT NULL CHECK (end_utc_seconds > start_utc_seconds),
    created_at_utc    TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now'))
);
CREATE TABLE IF NOT EXISTS study_sessions (
    session_id                 TEXT PRIMARY KEY,
    task_id                    TEXT NOT NULL,
    start_utc_seconds          INTEGER NOT NULL,
    end_utc_seconds            INTEGER NOT NULL CHECK (end_utc_seconds > start_utc_seconds),
    is_locked                  INTEGER NOT NULL DEFAULT 0,
    status                     TEXT NOT NULL DEFAULT 'Planned'
                               CHECK (status IN ('Planned', 'Completed', 'Missed', 'Cancelled')),
    recovered_from_session_id  TEXT,
    updated_at_utc             TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now')),
    FOREIGN KEY (task_id) REFERENCES tasks(task_id) ON DELETE CASCADE
);
CREATE TABLE IF NOT EXISTS app_settings (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
)SQL";
    if (!execSql(db, sql)) return false;

    // Bổ sung cột nếu tệp .db được tạo trước bởi MemoryToolBase (TASK-12)
    if (!hasColumn(db, "remaining_duration") &&
        !execSql(db, "ALTER TABLE tasks ADD COLUMN remaining_duration INTEGER NOT NULL DEFAULT 0;")) {
        return false;
    }
    if (!hasColumn(db, "dependencies_json") &&
        !execSql(db, "ALTER TABLE tasks ADD COLUMN dependencies_json TEXT NOT NULL DEFAULT '[]';")) {
        return false;
    }
    return true;
}

int priorityToSql(Priority p) noexcept {
    switch (p) {
    case Priority::Low:  return 1;
    case Priority::Mid:  return 3;
    case Priority::High: return 5;
    }
    return 3;
}

Priority priorityFromSql(int v) noexcept {
    if (v <= 2) return Priority::Low;
    if (v >= 4) return Priority::High;
    return Priority::Mid;
}

std::string_view statusToSql(TaskStatus s) noexcept {
    switch (s) {
    case TaskStatus::Todo:       return "To-do";
    case TaskStatus::InProgress: return "In-Progress";
    case TaskStatus::Done:       return "Done";
    case TaskStatus::Blocked:    return "Blocked";
    case TaskStatus::Cancelled:  return "Cancelled";
    }
    return "To-do";
}

TaskStatus statusFromSql(std::string_view s) noexcept {
    if (s == "In-Progress") return TaskStatus::InProgress;
    if (s == "Done")        return TaskStatus::Done;
    if (s == "Blocked")     return TaskStatus::Blocked;
    if (s == "Cancelled")   return TaskStatus::Cancelled;
    return TaskStatus::Todo;
}

bool ensureCourse(sqlite3* db, std::string_view courseId) {
    if (courseId.empty()) return true;
    sqlite3_stmt* raw = nullptr;
    const char* sql = "INSERT OR IGNORE INTO courses (course_id, course_name) VALUES (?1, ?1);";
    if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);
    return bindText(stmt.get(), 1, courseId) == SQLITE_OK && sqlite3_step(stmt.get()) == SQLITE_DONE;
}

std::optional<TimePoint> parseStoredDeadlineUtc(std::string_view raw) noexcept {
    if (raw.empty()) return std::nullopt;

    // 1. Hỗ trợ định dạng số nguyên (nanoseconds chuẩn hóa, hoặc tương thích ngược seconds/ms/us)
    long long numericVal = 0;
    const auto [ptr, ec] = std::from_chars(raw.data(), raw.data() + raw.size(), numericVal);
    if (ec == std::errc{} && ptr == raw.data() + raw.size()) {
        const long long absVal = numericVal < 0 ? -numericVal : numericVal;
        if (absVal < 100'000'000'000LL) {
            return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::seconds{numericVal})};
        }
        if (absVal < 100'000'000'000'000LL) {
            return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::milliseconds{numericVal})};
        }
        if (absVal < 100'000'000'000'000'000LL) {
            return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::microseconds{numericVal})};
        }
        return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::nanoseconds{numericVal})};
    }

    // 2. Hỗ trợ tương thích chuẩn ISO-8601 UTC ("YYYY-MM-DDTHH:MM:SSZ")
    if (raw.size() == 20 && raw[4] == '-' && raw[7] == '-'
        && (raw[10] == 'T' || raw[10] == ' ') && raw[13] == ':' && raw[16] == ':'
        && (raw[19] == 'Z' || raw[19] == 'z')) {
        auto parsePart = [](std::string_view slice, int& out) noexcept {
            const auto [p, e] = std::from_chars(slice.data(), slice.data() + slice.size(), out);
            return e == std::errc{} && p == slice.data() + slice.size();
        };
        int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
        if (parsePart(raw.substr(0, 4), y) && parsePart(raw.substr(5, 2), mo)
            && parsePart(raw.substr(8, 2), d) && parsePart(raw.substr(11, 2), h)
            && parsePart(raw.substr(14, 2), mi) && parsePart(raw.substr(17, 2), sec)) {
            const std::chrono::year_month_day ymd{
                std::chrono::year{y},
                std::chrono::month{static_cast<unsigned>(mo)},
                std::chrono::day{static_cast<unsigned>(d)}
            };
            if (ymd.ok() && h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && sec >= 0 && sec < 60) {
                return std::chrono::sys_days{ymd}
                     + std::chrono::hours{h}
                     + std::chrono::minutes{mi}
                     + std::chrono::seconds{sec};
            }
        }
    }
    return std::nullopt;
}

bool executeWrite(sqlite3* db, const char* sql, const Task& task, bool requireChanged) {
    WriteTransaction transaction(db);
    if (!transaction.active) return false;

    if (!ensureCourse(db, task.courseId)) return false;

    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);

    const std::string depsJson = nlohmann::json(task.dependencies).dump();
    bindText(stmt.get(), 1, task.id);
    if (task.courseId.empty()) sqlite3_bind_null(stmt.get(), 2);
    else bindText(stmt.get(), 2, task.courseId);
    bindText(stmt.get(), 3, task.title);
    sqlite3_bind_int(stmt.get(), 4, priorityToSql(task.priority));
    bindText(stmt.get(), 5, statusToSql(task.status));
    sqlite3_bind_int(stmt.get(), 6, task.estimatedMinutes);
    sqlite3_bind_int(stmt.get(), 7, task.remainingMinutes);
    if (task.deadline.has_value()) {
        // Chuẩn hóa đơn vị nanoseconds độc lập trình biên dịch, tương thích ngược hoàn toàn với DB hiện có.
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            task.deadline->time_since_epoch()).count();
        const std::string ticks = std::to_string(ns);
        bindText(stmt.get(), 8, ticks);
    } else {
        sqlite3_bind_null(stmt.get(), 8);
    }
    bindText(stmt.get(), 9, depsJson);

    if (sqlite3_step(stmt.get()) != SQLITE_DONE) return false;
    if (requireChanged && sqlite3_changes(db) <= 0) return false;

    return transaction.commit();
}

std::vector<Task> queryTasks(sqlite3* db, const char* suffixSql,
                             std::optional<std::string_view> arg = std::nullopt,
                             bool reportErrors = false) {
    std::vector<Task> result;
    if (db == nullptr) {
        if (reportErrors) throw std::runtime_error("SQLite task database is not open.");
        return result;
    }

    const std::string sql = std::string(
        "SELECT task_id, course_id, title, priority, status, "
        "estimated_duration, remaining_duration, deadline_utc, dependencies_json FROM tasks "
    ) + suffixSql;

    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &raw, nullptr) != SQLITE_OK) {
        if (reportErrors) throw std::runtime_error(sqlite3_errmsg(db));
        return result;
    }
    StmtPtr stmt(raw);

    if (arg.has_value() && bindText(stmt.get(), 1, *arg) != SQLITE_OK) return result;

    int stepResult;
    while ((stepResult = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        Task t;
        t.id = colText(stmt.get(), 0);
        t.courseId = colText(stmt.get(), 1);
        t.title = colText(stmt.get(), 2);
        t.priority = priorityFromSql(sqlite3_column_int(stmt.get(), 3));
        t.status = statusFromSql(colText(stmt.get(), 4));
        t.estimatedMinutes = sqlite3_column_int(stmt.get(), 5);
        t.remainingMinutes = sqlite3_column_int(stmt.get(), 6);

        if (sqlite3_column_type(stmt.get(), 7) != SQLITE_NULL) {
            t.deadline = parseStoredDeadlineUtc(colText(stmt.get(), 7));
        }

        const auto j = nlohmann::json::parse(colText(stmt.get(), 8), nullptr, false);
        if (j.is_array()) {
            for (const auto& item : j) {
                if (item.is_string()) t.dependencies.push_back(item.get<std::string>());
            }
        }
        result.push_back(std::move(t));
    }
    if (reportErrors && stepResult != SQLITE_DONE) {
        throw std::runtime_error(sqlite3_errmsg(db));
    }
    return result;
}

} // namespace

void SqliteTaskRepository::DbDeleter::operator()(sqlite3* db) const noexcept {
    if (db != nullptr) sqlite3_close_v2(db);
}

SqliteTaskRepository::SqliteTaskRepository(std::filesystem::path dbPath)
    : dbPath_(std::move(dbPath)) {
    const auto u8Path = dbPath_.u8string();
    const std::string pathStr(reinterpret_cast<const char*>(u8Path.data()), u8Path.size());
    if (pathStr != ":memory:" && dbPath_.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(dbPath_.parent_path(), ec);
    }

    sqlite3* raw = nullptr;
    if (sqlite3_open(pathStr.c_str(), &raw) != SQLITE_OK) {
        if (raw != nullptr) sqlite3_close_v2(raw);
        return;
    }

    db_.reset(raw);
    sqlite3_busy_timeout(db_.get(), 5000);
    if (!execSql(db_.get(), "PRAGMA foreign_keys = ON;") || !initSchema(db_.get())) {
        db_.reset();
    }
}

SqliteTaskRepository::~SqliteTaskRepository() = default;
SqliteTaskRepository::SqliteTaskRepository(SqliteTaskRepository&&) noexcept = default;
SqliteTaskRepository& SqliteTaskRepository::operator=(SqliteTaskRepository&&) noexcept = default;

bool SqliteTaskRepository::add(const Task& task) {
    if (!db_ || !task.isValid() || exists(task.id)) return false;
    const char* sql =
        "INSERT INTO tasks (task_id, course_id, title, priority, status, "
        "estimated_duration, remaining_duration, deadline_utc, dependencies_json) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9);";
    return executeWrite(db_.get(), sql, task, false);
}

std::optional<Task> SqliteTaskRepository::findById(std::string_view id) const {
    if (id.empty()) return std::nullopt;
    auto rows = queryTasks(db_.get(), "WHERE task_id = ?1 LIMIT 1;", id);
    if (rows.empty()) return std::nullopt;
    return std::move(rows.front());
}

std::vector<Task> SqliteTaskRepository::findAll() const {
    return queryTasks(db_.get(), "ORDER BY rowid ASC;", std::nullopt, true);
}

std::vector<Task> SqliteTaskRepository::findByCourse(std::string_view courseId) const {
    return queryTasks(db_.get(), "WHERE COALESCE(course_id, '') = ?1 ORDER BY rowid ASC;", courseId);
}

std::vector<Task> SqliteTaskRepository::findByStatus(TaskStatus status) const {
    return queryTasks(db_.get(), "WHERE status = ?1 ORDER BY rowid ASC;", statusToSql(status));
}

bool SqliteTaskRepository::update(const Task& task) {
    if (!db_ || !task.isValid() || !exists(task.id)) return false;
    const char* sql =
        "UPDATE tasks SET course_id = ?2, title = ?3, priority = ?4, status = ?5, "
        "estimated_duration = ?6, remaining_duration = ?7, deadline_utc = ?8, "
        "dependencies_json = ?9, updated_at_utc = strftime('%Y-%m-%dT%H:%M:%SZ','now') "
        "WHERE task_id = ?1;";
    return executeWrite(db_.get(), sql, task, true);
}

bool SqliteTaskRepository::remove(std::string_view id) {
    if (!db_ || id.empty()) return false;
    sqlite3_stmt* raw = nullptr;
    const char* sql = R"SQL(
        DELETE FROM tasks WHERE task_id = ?1 AND NOT EXISTS (
            SELECT 1 FROM tasks AS dependent,
                json_each(CASE WHEN json_valid(dependent.dependencies_json)
                               THEN dependent.dependencies_json ELSE '[]' END) AS dependency
            WHERE dependent.task_id <> ?1 AND dependency.type = 'text' AND dependency.value = ?1
        );
    )SQL";
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) {
        return false;
    }
    StmtPtr stmt(raw);
    bindText(stmt.get(), 1, id);
    return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_.get()) > 0;
}

bool SqliteTaskRepository::exists(std::string_view id) const noexcept {
    if (!db_ || id.empty()) return false;
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), "SELECT 1 FROM tasks WHERE task_id = ?1 LIMIT 1;", -1, &raw, nullptr) != SQLITE_OK) {
        return false;
    }
    StmtPtr stmt(raw);
    sqlite3_bind_text(stmt.get(), 1, id.data(), static_cast<int>(id.size()), SQLITE_STATIC);
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

std::size_t SqliteTaskRepository::count() const noexcept {
    if (!db_) return 0;
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), "SELECT COUNT(*) FROM tasks;", -1, &raw, nullptr) != SQLITE_OK) {
        return 0;
    }
    StmtPtr stmt(raw);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return 0;
    const sqlite3_int64 n = sqlite3_column_int64(stmt.get(), 0);
    return n > 0 ? static_cast<std::size_t>(n) : 0;
}

void SqliteTaskRepository::clear() noexcept {
    WriteTransaction transaction(db_.get());
    if (transaction.active && deleteSchedule(db_.get()) && execSql(db_.get(), "DELETE FROM tasks;")) {
        (void)transaction.commit();
    }
}

namespace {

std::string_view sessionStatusToSql(SessionStatus s) noexcept {
    switch (s) {
    case SessionStatus::Planned:   return "Planned";
    case SessionStatus::Completed: return "Completed";
    case SessionStatus::Missed:    return "Missed";
    case SessionStatus::Cancelled: return "Cancelled";
    }
    return "Planned";
}

SessionStatus sessionStatusFromSql(std::string_view s) noexcept {
    if (s == "Completed") return SessionStatus::Completed;
    if (s == "Missed")    return SessionStatus::Missed;
    if (s == "Cancelled") return SessionStatus::Cancelled;
    return SessionStatus::Planned;
}

long long tpToSec(TimePoint tp) noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(tp.time_since_epoch()).count();
}

TimePoint secToTp(long long sec) noexcept {
    return TimePoint{std::chrono::duration_cast<TimePoint::duration>(std::chrono::seconds{sec})};
}

} // namespace

bool SqliteTaskRepository::addFixedEvent(const FixedEvent& event) {
    if (!db_ || event.id.empty() || event.title.empty() || !event.time.isValid()) return false;
    const char* sql =
        "INSERT INTO fixed_events (event_id, title, start_utc_seconds, end_utc_seconds) "
        "VALUES (?1, ?2, ?3, ?4);";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);
    bindText(stmt.get(), 1, event.id);
    bindText(stmt.get(), 2, event.title);
    sqlite3_bind_int64(stmt.get(), 3, tpToSec(event.time.start));
    sqlite3_bind_int64(stmt.get(), 4, tpToSec(event.time.end));
    return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

bool SqliteTaskRepository::removeFixedEvent(std::string_view eventId) {
    if (!db_ || eventId.empty()) return false;
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), "DELETE FROM fixed_events WHERE event_id = ?1;", -1, &raw, nullptr) != SQLITE_OK) {
        return false;
    }
    StmtPtr stmt(raw);
    bindText(stmt.get(), 1, eventId);
    return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_.get()) > 0;
}

std::vector<FixedEvent> SqliteTaskRepository::loadFixedEvents() const {
    std::vector<FixedEvent> out;
    if (!db_) return out;
    sqlite3_stmt* raw = nullptr;
    const char* sql =
        "SELECT event_id, title, start_utc_seconds, end_utc_seconds "
        "FROM fixed_events ORDER BY start_utc_seconds ASC, event_id ASC;";
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return out;
    StmtPtr stmt(raw);
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        FixedEvent ev;
        ev.id = colText(stmt.get(), 0);
        ev.title = colText(stmt.get(), 1);
        ev.time = TimeSlot{
            secToTp(sqlite3_column_int64(stmt.get(), 2)),
            secToTp(sqlite3_column_int64(stmt.get(), 3))
        };
        out.push_back(std::move(ev));
    }
    return out;
}

std::vector<StudySession> SqliteTaskRepository::loadStudySessions() const {
    std::vector<StudySession> out;
    if (!db_) return out;
    sqlite3_stmt* raw = nullptr;
    const char* sql =
        "SELECT session_id, task_id, start_utc_seconds, end_utc_seconds, is_locked, status "
        "FROM study_sessions ORDER BY start_utc_seconds ASC, session_id ASC;";
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return out;
    StmtPtr stmt(raw);
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        StudySession s;
        s.id = colText(stmt.get(), 0);
        s.taskId = colText(stmt.get(), 1);
        s.time = TimeSlot{
            secToTp(sqlite3_column_int64(stmt.get(), 2)),
            secToTp(sqlite3_column_int64(stmt.get(), 3))
        };
        s.isLocked = sqlite3_column_int(stmt.get(), 4) != 0;
        s.status = sessionStatusFromSql(colText(stmt.get(), 5));
        out.push_back(std::move(s));
    }
    return out;
}

Schedule SqliteTaskRepository::loadConfirmedSchedule() const {
    Schedule sch;
    sch.fixedEvents = loadFixedEvents();
    sch.studySessions = loadStudySessions();
    return sch;
}

bool SqliteTaskRepository::saveConfirmedScheduleAtomic(
    const Schedule& schedule,
    const std::unordered_map<std::string, std::string>& recoveryLinks,
    std::optional<DailyStudyWindow> window)
{
    WriteTransaction transaction(db_.get());
    if (!transaction.active) return false;

    // Lưu snapshot các phiên recovery cũ (task_id + start + end + recovered_from) để chỉ kế thừa
    // liên kết khi đúng cùng phiên khôi phục cũ được giữ lại, tránh gán nhầm cho phiên mới trùng ID.
    struct PriorRecoveryRow {
        std::string taskId;
        long long startSec = 0;
        long long endSec = 0;
        std::string recoveredFrom;
    };
    std::unordered_map<std::string, PriorRecoveryRow> priorRecoveryRows;
    {
        sqlite3_stmt* raw = nullptr;
        const char* prevSql =
            "SELECT session_id, task_id, start_utc_seconds, end_utc_seconds, recovered_from_session_id "
            "FROM study_sessions WHERE recovered_from_session_id IS NOT NULL;";
        if (sqlite3_prepare_v2(db_.get(), prevSql, -1, &raw, nullptr) == SQLITE_OK) {
            StmtPtr prevStmt(raw);
            while (sqlite3_step(prevStmt.get()) == SQLITE_ROW) {
                priorRecoveryRows[colText(prevStmt.get(), 0)] = PriorRecoveryRow{
                    colText(prevStmt.get(), 1),
                    sqlite3_column_int64(prevStmt.get(), 2),
                    sqlite3_column_int64(prevStmt.get(), 3),
                    colText(prevStmt.get(), 4)
                };
            }
        }
    }

    if (!deleteSchedule(db_.get())) return false;
    for (const auto& event : schedule.fixedEvents) {
        if (!addFixedEvent(event)) return false;
    }

    {
        const char* ssSql =
            "INSERT INTO study_sessions (session_id, task_id, start_utc_seconds, end_utc_seconds, "
            "is_locked, status, recovered_from_session_id) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7);";
        sqlite3_stmt* raw = nullptr;
        if (sqlite3_prepare_v2(db_.get(), ssSql, -1, &raw, nullptr) != SQLITE_OK) return false;
        StmtPtr stmt(raw);
        for (const auto& ss : schedule.studySessions) {
            if (ss.id.empty() || ss.taskId.empty() || !ss.time.isValid()) return false;
            const long long startSec = tpToSec(ss.time.start);
            const long long endSec = tpToSec(ss.time.end);
            sqlite3_reset(stmt.get());
            sqlite3_clear_bindings(stmt.get());
            bindText(stmt.get(), 1, ss.id);
            bindText(stmt.get(), 2, ss.taskId);
            sqlite3_bind_int64(stmt.get(), 3, startSec);
            sqlite3_bind_int64(stmt.get(), 4, endSec);
            sqlite3_bind_int(stmt.get(), 5, ss.isLocked ? 1 : 0);
            bindText(stmt.get(), 6, sessionStatusToSql(ss.status));

            std::string resolvedRecoveryLink;
            if (const auto explicitIt = recoveryLinks.find(ss.id);
                explicitIt != recoveryLinks.end() && !explicitIt->second.empty()) {
                resolvedRecoveryLink = explicitIt->second;
            } else if (const auto priorIt = priorRecoveryRows.find(ss.id);
                       priorIt != priorRecoveryRows.end()
                       && priorIt->second.taskId == ss.taskId
                       && priorIt->second.startSec == startSec
                       && priorIt->second.endSec == endSec
                       && !priorIt->second.recoveredFrom.empty()) {
                resolvedRecoveryLink = priorIt->second.recoveredFrom;
            }

            if (!resolvedRecoveryLink.empty()) {
                bindText(stmt.get(), 7, resolvedRecoveryLink);
            } else {
                sqlite3_bind_null(stmt.get(), 7);
            }
            if (sqlite3_step(stmt.get()) != SQLITE_DONE) return false;
        }
    }

    if (window && !saveStudyWindow(*window)) return false;
    return transaction.commit();
}

bool SqliteTaskRepository::replaceDemoData(const std::vector<Task>& tasks, const Schedule& schedule,
                                           const DailyStudyWindow& window) {
    WriteTransaction transaction(db_.get());
    if (!transaction.active || !deleteSchedule(db_.get()) || !execSql(db_.get(), "DELETE FROM tasks;")) {
        return false;
    }
    for (const auto& task : tasks) {
        if (!add(task)) return false;
    }
    return saveConfirmedScheduleAtomic(schedule, {}, window) && transaction.commit();
}

bool SqliteTaskRepository::updateStudySessionStatus(
    std::string_view sessionId,
    SessionStatus status,
    std::optional<bool> isLocked)
{
    if (!db_ || sessionId.empty()) return false;
    const char* sql = isLocked.has_value()
        ? "UPDATE study_sessions SET status = ?2, is_locked = ?3, "
          "updated_at_utc = strftime('%Y-%m-%dT%H:%M:%SZ','now') WHERE session_id = ?1;"
        : "UPDATE study_sessions SET status = ?2, "
          "updated_at_utc = strftime('%Y-%m-%dT%H:%M:%SZ','now') WHERE session_id = ?1;";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);
    bindText(stmt.get(), 1, sessionId);
    bindText(stmt.get(), 2, sessionStatusToSql(status));
    if (isLocked.has_value()) {
        sqlite3_bind_int(stmt.get(), 3, *isLocked ? 1 : 0);
    }
    return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_.get()) > 0;
}

bool SqliteTaskRepository::moveStudySession(std::string_view sessionId, TimeSlot newSlot) {
    if (!db_ || sessionId.empty() || !newSlot.isValid()) return false;
    const char* sql =
        "UPDATE study_sessions SET start_utc_seconds = ?2, end_utc_seconds = ?3, "
        "updated_at_utc = strftime('%Y-%m-%dT%H:%M:%SZ','now') WHERE session_id = ?1;";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);
    bindText(stmt.get(), 1, sessionId);
    sqlite3_bind_int64(stmt.get(), 2, tpToSec(newSlot.start));
    sqlite3_bind_int64(stmt.get(), 3, tpToSec(newSlot.end));
    return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_.get()) > 0;
}

std::unordered_map<std::string, std::string> SqliteTaskRepository::loadRecoveryLinks() const {
    std::unordered_map<std::string, std::string> links;
    if (!db_) return links;
    sqlite3_stmt* raw = nullptr;
    const char* sql =
        "SELECT session_id, recovered_from_session_id FROM study_sessions "
        "WHERE recovered_from_session_id IS NOT NULL;";
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return links;
    StmtPtr stmt(raw);
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        links[colText(stmt.get(), 0)] = colText(stmt.get(), 1);
    }
    return links;
}

void SqliteTaskRepository::clearSchedule() noexcept {
    WriteTransaction transaction(db_.get());
    if (transaction.active && deleteSchedule(db_.get())) {
        (void)transaction.commit();
    }
}

bool SqliteTaskRepository::saveStudyWindow(const DailyStudyWindow& window) {
    if (!db_ || !window.isValid()) return false;
    nlohmann::json j = {
        {"start_minutes", window.start.count()},
        {"end_minutes", window.end.count()},
        {"utc_offset_minutes", window.utcOffset.count()},
        {"max_daily_study_minutes", window.maxDailyStudyMinutes
            ? nlohmann::json(window.maxDailyStudyMinutes->count())
            : nlohmann::json(nullptr)}
    };
    const char* sql =
        "INSERT INTO app_settings (key, value) VALUES ('study_window', ?1) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;";
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return false;
    StmtPtr stmt(raw);
    const std::string dumped = j.dump();
    bindText(stmt.get(), 1, dumped);
    return sqlite3_step(stmt.get()) == SQLITE_DONE;
}

DailyStudyWindow SqliteTaskRepository::loadStudyWindow() const {
    DailyStudyWindow win;
    if (!db_) return win;
    sqlite3_stmt* raw = nullptr;
    const char* sql = "SELECT value FROM app_settings WHERE key = 'study_window' LIMIT 1;";
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &raw, nullptr) != SQLITE_OK) return win;
    StmtPtr stmt(raw);
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        const auto parsed = nlohmann::json::parse(colText(stmt.get(), 0), nullptr, false);
        if (!parsed.is_discarded() && parsed.is_object()) {
            DailyStudyWindow candidate;
            candidate.start = std::chrono::minutes{parsed.value("start_minutes", 480)};
            candidate.end = std::chrono::minutes{parsed.value("end_minutes", 1320)};
            candidate.utcOffset = std::chrono::minutes{parsed.value("utc_offset_minutes", 420)};
            if (parsed.contains("max_daily_study_minutes") && parsed["max_daily_study_minutes"].is_number_integer()) {
                candidate.maxDailyStudyMinutes = std::chrono::minutes{parsed["max_daily_study_minutes"].get<int>()};
            }
            if (candidate.isValid()) {
                win = candidate;
            }
        }
    }
    return win;
}

} // namespace edu_schedule
