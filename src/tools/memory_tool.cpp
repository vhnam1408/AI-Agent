#include "memory_tool.h"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace edu_schedule {

namespace {

// Deleter tự động đóng kết nối SQLite khi con trỏ unique_ptr ra khỏi phạm vi (RAII)
struct SqliteDbDeleter {
    void operator()(sqlite3* db) const noexcept {
        if (db != nullptr) {
            sqlite3_close_v2(db);
        }
    }
};

// Deleter tự động giải phóng câu lệnh Prepared Statement (RAII)
struct SqliteStmtDeleter {
    void operator()(sqlite3_stmt* stmt) const noexcept {
        if (stmt != nullptr) {
            sqlite3_finalize(stmt);
        }
    }
};

using SqliteDbPtr = std::unique_ptr<sqlite3, SqliteDbDeleter>;
using SqliteStmtPtr = std::unique_ptr<sqlite3_stmt, SqliteStmtDeleter>;

// Hàm tiện ích: Cắt bỏ khoảng trắng thừa ở hai đầu chuỗi
std::string trim(std::string_view s) {
    const auto start = s.find_first_not_of(" \t\n\r");
    if (start == std::string_view::npos) return "";
    const auto end = s.find_last_not_of(" \t\n\r");
    return std::string(s.substr(start, end - start + 1));
}

// Hàm tiện ích: Tạo mã memory_id tự động duy nhất (kết hợp mili-giây và bộ đếm đơn điệu)
std::string generateMemoryId() {
    static std::atomic<std::uint64_t> counter{0};
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
    const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
    return "mem_" + std::to_string(nowMs) + "_" + std::to_string(seq);
}

// Case-folding trung thực cho ASCII và bộ chữ in hoa tiếng Việt chuẩn UTF-8 NFC.
// Không sử dụng ICU; các ký tự Unicode ngoài bảng ASCII + tiếng Việt NFC được giữ nguyên byte UTF-8.
std::string foldAsciiAndVietnameseUtf8(std::string_view input) {
    static const std::unordered_map<std::string_view, std::string_view> kVnUpperToLower = {
        {"\xC3\x80", "\xC3\xA0"}, {"\xC3\x81", "\xC3\xA1"}, {"\xC3\x82", "\xC3\xA2"}, {"\xC3\x83", "\xC3\xA3"},
        {"\xC3\x88", "\xC3\xA8"}, {"\xC3\x89", "\xC3\xA9"}, {"\xC3\x8A", "\xC3\xAA"},
        {"\xC3\x8C", "\xC3\xAC"}, {"\xC3\x8D", "\xC3\xAD"},
        {"\xC3\x92", "\xC3\xB2"}, {"\xC3\x93", "\xC3\xB3"}, {"\xC3\x94", "\xC3\xB4"}, {"\xC3\x95", "\xC3\xB5"},
        {"\xC3\x99", "\xC3\xB9"}, {"\xC3\x9A", "\xC3\xBA"}, {"\xC3\x9D", "\xC3\xBD"},
        {"\xC4\x82", "\xC4\x83"}, {"\xC4\x90", "\xC4\x91"}, {"\xC4\xA8", "\xC4\xA9"},
        {"\xC5\xA8", "\xC5\xA9"}, {"\xC6\xA0", "\xC6\xA1"}, {"\xC6\xAF", "\xC6\xB0"},
        {"\xE1\xBA\xA0", "\xE1\xBA\xA1"}, {"\xE1\xBA\xA2", "\xE1\xBA\xA3"}, {"\xE1\xBA\xA4", "\xE1\xBA\xA5"},
        {"\xE1\xBA\xA6", "\xE1\xBA\xA7"}, {"\xE1\xBA\xA8", "\xE1\xBA\xA9"}, {"\xE1\xBA\xAA", "\xE1\xBA\xAB"},
        {"\xE1\xBA\xAC", "\xE1\xBA\xAD"}, {"\xE1\xBA\xAE", "\xE1\xBA\xAF"}, {"\xE1\xBA\xB0", "\xE1\xBA\xB1"},
        {"\xE1\xBA\xB2", "\xE1\xBA\xB3"}, {"\xE1\xBA\xB4", "\xE1\xBA\xB5"}, {"\xE1\xBA\xB6", "\xE1\xBA\xB7"},
        {"\xE1\xBA\xB8", "\xE1\xBA\xB9"}, {"\xE1\xBA\xBA", "\xE1\xBA\xBB"}, {"\xE1\xBA\xBC", "\xE1\xBA\xBD"},
        {"\xE1\xBA\xBE", "\xE1\xBA\xBF"}, {"\xE1\xBB\x80", "\xE1\xBB\x81"}, {"\xE1\xBB\x82", "\xE1\xBB\x83"},
        {"\xE1\xBB\x84", "\xE1\xBB\x85"}, {"\xE1\xBB\x86", "\xE1\xBB\x87"}, {"\xE1\xBB\x88", "\xE1\xBB\x89"},
        {"\xE1\xBB\x8A", "\xE1\xBB\x8B"}, {"\xE1\xBB\x8C", "\xE1\xBB\x8D"}, {"\xE1\xBB\x8E", "\xE1\xBB\x8F"},
        {"\xE1\xBB\x90", "\xE1\xBB\x91"}, {"\xE1\xBB\x92", "\xE1\xBB\x93"}, {"\xE1\xBB\x94", "\xE1\xBB\x95"},
        {"\xE1\xBB\x96", "\xE1\xBB\x97"}, {"\xE1\xBB\x98", "\xE1\xBB\x99"}, {"\xE1\xBB\x9A", "\xE1\xBB\x9B"},
        {"\xE1\xBB\x9C", "\xE1\xBB\x9D"}, {"\xE1\xBB\x9E", "\xE1\xBB\x9F"}, {"\xE1\xBB\xA0", "\xE1\xBB\xA1"},
        {"\xE1\xBB\xA2", "\xE1\xBB\xA3"}, {"\xE1\xBB\xA4", "\xE1\xBB\xA5"}, {"\xE1\xBB\xA6", "\xE1\xBB\xA7"},
        {"\xE1\xBB\xA8", "\xE1\xBB\xA9"}, {"\xE1\xBB\xAA", "\xE1\xBB\xAB"}, {"\xE1\xBB\xAC", "\xE1\xBB\xAD"},
        {"\xE1\xBB\xAE", "\xE1\xBB\xAF"}, {"\xE1\xBB\xB0", "\xE1\xBB\xB1"}, {"\xE1\xBB\xB2", "\xE1\xBB\xB3"},
        {"\xE1\xBB\xB4", "\xE1\xBB\xB5"}, {"\xE1\xBB\xB6", "\xE1\xBB\xB7"}, {"\xE1\xBB\xB8", "\xE1\xBB\xB9"}
    };

    std::string out;
    out.reserve(input.size());
    std::size_t i = 0;
    while (i < input.size()) {
        const unsigned char b = static_cast<unsigned char>(input[i]);
        if (b < 0x80) {
            out.push_back(static_cast<char>(std::tolower(b)));
            ++i;
            continue;
        }
        std::size_t seqLen = 1;
        if ((b & 0xE0) == 0xC0) seqLen = 2;
        else if ((b & 0xF0) == 0xE0) seqLen = 3;
        else if ((b & 0xF8) == 0xF0) seqLen = 4;

        if (i + seqLen <= input.size()) {
            const std::string_view slice = input.substr(i, seqLen);
            if (const auto it = kVnUpperToLower.find(slice); it != kVnUpperToLower.end()) {
                out.append(it->second);
            } else {
                out.append(slice);
            }
            i += seqLen;
        } else {
            out.push_back(input[i++]);
        }
    }
    return out;
}

bool isTokenDelimiter(unsigned char ch) noexcept {
    if (ch >= 0x80) return false; // Giữ nguyên mọi byte UTF-8 đa byte trong token
    return !std::isalnum(ch);
}

std::string normalizeWhitespace(std::string_view folded) {
    std::string out;
    out.reserve(folded.size());
    bool inSpace = true;
    for (unsigned char ch : folded) {
        if (ch < 0x80 && std::isspace(ch)) {
            if (!inSpace) {
                out.push_back(' ');
                inSpace = true;
            }
        } else {
            out.push_back(static_cast<char>(ch));
            inSpace = false;
        }
    }
    if (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::vector<std::string> tokenizeOrdered(std::string_view folded) {
    std::vector<std::string> tokens;
    std::size_t i = 0;
    while (i < folded.size()) {
        while (i < folded.size() && isTokenDelimiter(static_cast<unsigned char>(folded[i]))) {
            ++i;
        }
        const std::size_t start = i;
        while (i < folded.size() && !isTokenDelimiter(static_cast<unsigned char>(folded[i]))) {
            ++i;
        }
        if (i > start) {
            tokens.emplace_back(folded.substr(start, i - start));
        }
    }
    return tokens;
}

std::vector<std::string> deduplicatePreserveOrder(const std::vector<std::string>& tokens) {
    std::vector<std::string> unique;
    std::unordered_set<std::string> seen;
    unique.reserve(tokens.size());
    for (const auto& t : tokens) {
        if (seen.insert(t).second) {
            unique.push_back(t);
        }
    }
    return unique;
}

bool isCommonStopword(std::string_view token) noexcept {
    static const std::unordered_set<std::string_view> kStops = {
        "la", "là", "cua", "của", "toi", "tôi", "ban", "bạn", "va", "và",
        "cho", "voi", "với", "khi", "nao", "nào", "the", "a", "an", "is",
        "are", "of", "to", "in", "on", "for", "my", "what", "when", "where"
    };
    return kStops.contains(token);
}

struct MemoryRow {
    std::int64_t rowid = 0;
    std::string memoryId;
    std::string content;
    std::string sourceType;
    std::string sourceId;
    std::string createdAtUtc;
};

struct ScoredMemory {
    MemoryRow row;
    double score = 0.0;
    std::size_t matchedTokens = 0;
};

ScoredMemory scoreCandidate(
    const MemoryRow& row,
    const std::string& normQuery,
    const std::vector<std::string>& queryTokensOrdered,
    const std::vector<std::string>& uniqueQueryTokens) {
    ScoredMemory result;
    result.row = row;

    const std::string foldedContent = foldAsciiAndVietnameseUtf8(row.content);
    const std::string normContent = normalizeWhitespace(foldedContent);
    const std::string combinedFolded =
        foldedContent + " " + foldAsciiAndVietnameseUtf8(row.sourceId)
        + " " + foldAsciiAndVietnameseUtf8(row.sourceType);
    const std::string normCombined = normalizeWhitespace(combinedFolded);

    bool exactOrSubstring = false;
    double score = 0.0;

    // 1. Khớp chính xác toàn chuỗi (sau chuẩn hóa chữ hoa/thường & khoảng trắng)
    if (normContent == normQuery) {
        score += 100.0;
        exactOrSubstring = true;
    } else if (!normQuery.empty() && normCombined.find(normQuery) != std::string::npos) {
        // 2. Khớp chuỗi con liên tiếp chuẩn hóa
        score += 50.0;
        exactOrSubstring = true;
    }

    // 3. Khớp đa từ khóa (có phân biệt khớp nguyên từ vs khớp tiền tố/chuỗi con)
    const auto docTokensVec = tokenizeOrdered(combinedFolded);
    const std::unordered_set<std::string> docTokenSet(docTokensVec.begin(), docTokensVec.end());

    std::size_t matchedTokens = 0;
    std::size_t meaningfulMatches = 0;
    std::size_t meaningfulQueryTokens = 0;
    std::size_t exactWordMatches = 0;
    std::size_t partialMatches = 0;

    for (const auto& qTok : uniqueQueryTokens) {
        const bool meaningful = !isCommonStopword(qTok) && qTok.size() >= 2;
        if (meaningful) ++meaningfulQueryTokens;

        if (docTokenSet.contains(qTok)) {
            ++matchedTokens;
            ++exactWordMatches;
            if (meaningful) ++meaningfulMatches;
        } else if (qTok.size() >= 3 && normCombined.find(qTok) != std::string::npos) {
            ++matchedTokens;
            ++partialMatches;
            if (meaningful) ++meaningfulMatches;
        }
    }

    // 4. Điểm thưởng cặp từ khóa liên tiếp (bigram) để ưu tiên từ khóa gần nhau
    std::size_t bigramHits = 0;
    if (queryTokensOrdered.size() >= 2) {
        for (std::size_t i = 0; i + 1 < queryTokensOrdered.size(); ++i) {
            const std::string pair = queryTokensOrdered[i] + " " + queryTokensOrdered[i + 1];
            if (normCombined.find(pair) != std::string::npos) {
                ++bigramHits;
            }
        }
    }

    const double totalQ = uniqueQueryTokens.empty()
        ? 1.0
        : static_cast<double>(uniqueQueryTokens.size());
    const double coverage = static_cast<double>(matchedTokens) / totalQ;

    // Ngưỡng liên quan tối thiểu khi không khớp nguyên chuỗi con
    if (!exactOrSubstring) {
        if (uniqueQueryTokens.empty() || matchedTokens == 0) {
            result.score = 0.0;
            result.matchedTokens = 0;
            return result;
        }
        // Chặn nhiễu nếu query có từ mang nghĩa nhưng chỉ khớp stopword
        if (meaningfulQueryTokens > 0 && meaningfulMatches == 0) {
            result.score = 0.0;
            result.matchedTokens = 0;
            return result;
        }
        if (uniqueQueryTokens.size() >= 3 && matchedTokens < 2 && coverage < 0.34) {
            result.score = 0.0;
            result.matchedTokens = 0;
            return result;
        }
    }

    score += 20.0 * coverage
           + 5.0 * static_cast<double>(exactWordMatches)
           + 2.0 * static_cast<double>(partialMatches)
           + 4.0 * static_cast<double>(bigramHits);

    result.score = score;
    result.matchedTokens = matchedTokens;
    return result;
}

// Hàm tiện ích: Mở kết nối tới file SQLite và bật ràng buộc khóa ngoại
SqliteDbPtr openDatabase(const std::filesystem::path& dbPath, std::string* errorMessage = nullptr) {
    if (dbPath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(dbPath.parent_path(), ec);
    }

    sqlite3* rawDb = nullptr;
    const auto u8Path = dbPath.u8string();
    const std::string pathStr(reinterpret_cast<const char*>(u8Path.data()), u8Path.size());
    if (sqlite3_open(pathStr.c_str(), &rawDb) != SQLITE_OK) {
        if (errorMessage != nullptr) {
            *errorMessage = rawDb ? sqlite3_errmsg(rawDb) : "Cannot open SQLite database";
        }
        if (rawDb != nullptr) sqlite3_close_v2(rawDb);
        return nullptr;
    }

    SqliteDbPtr db(rawDb);
    // Đồng bộ busy_timeout với SqliteTaskRepository để tránh lỗi SQLITE_BUSY khi dùng chung .db.
    sqlite3_busy_timeout(db.get(), 5000);

    // Quy tắc bắt buộc từ TASK-04: Bật khóa ngoại trên mỗi kết nối
    char* errMsg = nullptr;
    if (sqlite3_exec(db.get(), "PRAGMA foreign_keys = ON;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
        if (errorMessage != nullptr && errMsg != nullptr) {
            *errorMessage = errMsg;
        }
        sqlite3_free(errMsg);
        return nullptr;
    }

    return db;
}

// Schema SQL chuẩn từ tài liệu thiết kế TASK-04 của Ân
const char* kSchemaSql = R"SQL(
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
    deadline_utc        TEXT,
    created_at_utc      TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now')),
    updated_at_utc      TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now')),
    FOREIGN KEY (course_id) REFERENCES courses(course_id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS task_dependencies (
    parent_task_id TEXT NOT NULL,
    child_task_id  TEXT NOT NULL,
    PRIMARY KEY (parent_task_id, child_task_id),
    CHECK (parent_task_id <> child_task_id),
    FOREIGN KEY (parent_task_id) REFERENCES tasks(task_id) ON DELETE CASCADE,
    FOREIGN KEY (child_task_id) REFERENCES tasks(task_id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS memories (
    memory_id      TEXT PRIMARY KEY,
    content        TEXT NOT NULL,
    source_type    TEXT,
    source_id      TEXT,
    created_at_utc TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now'))
);

CREATE TABLE IF NOT EXISTS memory_embeddings (
    id              INTEGER PRIMARY KEY,
    memory_id       TEXT NOT NULL UNIQUE,
    model_name      TEXT NOT NULL,
    dimensions      INTEGER NOT NULL CHECK (dimensions > 0),
    embedding       BLOB NOT NULL,
    embedded_at_utc TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%SZ','now')),
    FOREIGN KEY (memory_id) REFERENCES memories(memory_id) ON DELETE CASCADE
);
)SQL";

} // namespace

// ============================================================================
// Hiện thực MemoryToolBase
// ============================================================================

MemoryToolBase::MemoryToolBase(std::filesystem::path dbPath)
    : dbPath_(std::move(dbPath)) {
    (void)initializeDatabase();
}

bool MemoryToolBase::initializeDatabase(std::string* errorMessage) {
    SqliteDbPtr db = openDatabase(dbPath_, errorMessage);
    if (!db) return false;

    char* errMsg = nullptr;
    if (sqlite3_exec(db.get(), kSchemaSql, nullptr, nullptr, &errMsg) != SQLITE_OK) {
        if (errorMessage != nullptr && errMsg != nullptr) {
            *errorMessage = errMsg;
        }
        sqlite3_free(errMsg);
        return false;
    }
    return true;
}

bool MemoryToolBase::hasTable(std::string_view tableName) const {
    SqliteDbPtr db = openDatabase(dbPath_);
    if (!db) return false;

    const char* sql = "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?1 LIMIT 1;";
    sqlite3_stmt* rawStmt = nullptr;
    if (sqlite3_prepare_v2(db.get(), sql, -1, &rawStmt, nullptr) != SQLITE_OK) {
        return false;
    }
    SqliteStmtPtr stmt(rawStmt);

    sqlite3_bind_text(stmt.get(), 1, tableName.data(), static_cast<int>(tableName.size()), SQLITE_TRANSIENT);
    return sqlite3_step(stmt.get()) == SQLITE_ROW;
}

// ============================================================================
// Hiện thực MemorySaveTool ("memory_save")
// ============================================================================

MemorySaveTool::MemorySaveTool(std::filesystem::path dbPath)
    : MemoryToolBase(std::move(dbPath)) {}

std::string_view MemorySaveTool::name() const noexcept {
    return "memory_save";
}

std::string_view MemorySaveTool::description() const noexcept {
    return "Save a study note or memory into SQLite. Input: plain text or JSON {\"content\": \"...\", \"memory_id\": \"...\", \"source_type\": \"...\", \"source_id\": \"...\"}.";
}

ToolResult MemorySaveTool::execute(std::string_view input) {
    const std::string trimmed = trim(input);
    if (trimmed.empty()) {
        return {false, "Error: Memory content cannot be empty."};
    }

    std::string memoryId;
    std::string content = trimmed;
    std::string sourceType = "note";
    std::string sourceId;

    // Nếu đầu vào là JSON thì bóc tách các trường tương ứng
    if (trimmed.starts_with('{')) {
        try {
            const auto j = nlohmann::json::parse(trimmed);
            content = trim(j.value("content", ""));
            memoryId = trim(j.value("memory_id", ""));
            sourceType = trim(j.value("source_type", "note"));
            sourceId = trim(j.value("source_id", ""));
        } catch (const std::exception& e) {
            return {false, std::string("Error parsing JSON input: ") + e.what()};
        }
    }

    if (content.empty()) {
        return {false, "Error: JSON field 'content' cannot be empty."};
    }
    if (memoryId.empty()) {
        memoryId = generateMemoryId();
    }

    std::string dbError;
    SqliteDbPtr db = openDatabase(dbPath_, &dbError);
    if (!db) {
        return {false, "Error opening SQLite database: " + dbError};
    }

    // Dùng Prepared Statement để lưu dữ liệu an toàn, chống SQL Injection
    const char* sql = R"SQL(
        INSERT INTO memories (memory_id, content, source_type, source_id)
        VALUES (?1, ?2, ?3, ?4)
        ON CONFLICT(memory_id) DO UPDATE SET
            content = excluded.content,
            source_type = excluded.source_type,
            source_id = excluded.source_id;
    )SQL";

    sqlite3_stmt* rawStmt = nullptr;
    if (sqlite3_prepare_v2(db.get(), sql, -1, &rawStmt, nullptr) != SQLITE_OK) {
        return {false, std::string("Error preparing SQL statement: ") + sqlite3_errmsg(db.get())};
    }
    SqliteStmtPtr stmt(rawStmt);

    sqlite3_bind_text(stmt.get(), 1, memoryId.c_str(), static_cast<int>(memoryId.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 2, content.c_str(), static_cast<int>(content.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 3, sourceType.c_str(), static_cast<int>(sourceType.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt.get(), 4, sourceId.c_str(), static_cast<int>(sourceId.size()), SQLITE_TRANSIENT);

    if (sqlite3_step(stmt.get()) != SQLITE_DONE) {
        return {false, std::string("Error saving memory: ") + sqlite3_errmsg(db.get())};
    }

    nlohmann::json resultJson = {
        {"saved", true},
        {"memory_id", memoryId},
        {"storage", "sqlite"}
    };
    return {true, resultJson.dump()};
}

// ============================================================================
// Hiện thực MemorySearchTool ("memory_search")
// ============================================================================

MemorySearchTool::MemorySearchTool(std::filesystem::path dbPath)
    : MemoryToolBase(std::move(dbPath)) {}

std::string_view MemorySearchTool::name() const noexcept {
    return "memory_search";
}

std::string_view MemorySearchTool::description() const noexcept {
    return "Search saved memories in SQLite using ranked keyword retrieval. Input: keyword string or JSON {\"query\": \"...\", \"limit\": 5, \"min_score\": 0.0}.";
}

ToolResult MemorySearchTool::execute(std::string_view input) {
    const std::string trimmed = trim(input);
    if (trimmed.empty()) {
        return {false, "Error: Search query cannot be empty."};
    }

    std::string query = trimmed;
    int limit = 10;
    double minScore = 0.0;

    // Nếu đầu vào là JSON thì đọc trường "query", "limit" và "min_score" với kiểm tra kiểu chặt chẽ
    if (trimmed.starts_with('{')) {
        const auto j = nlohmann::json::parse(trimmed, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            return {false, "Error parsing JSON input: expected a valid JSON object."};
        }
        if (!j.contains("query") || !j["query"].is_string()) {
            return {false, "Error: JSON field 'query' must be a non-empty string."};
        }
        query = trim(j["query"].get<std::string>());
        if (j.contains("limit")) {
            if (!j["limit"].is_number_integer()) {
                return {false, "Error: JSON field 'limit' must be a positive integer."};
            }
            limit = j["limit"].get<int>();
        }
        if (j.contains("min_score")) {
            if (!j["min_score"].is_number()) {
                return {false, "Error: JSON field 'min_score' must be a non-negative number."};
            }
            minScore = j["min_score"].get<double>();
        }
    }

    if (query.empty() || limit <= 0 || minScore < 0.0) {
        return {false, "Error: Search 'query' must be non-empty, 'limit' must be positive, and 'min_score' must be non-negative."};
    }

    std::string dbError;
    SqliteDbPtr db = openDatabase(dbPath_, &dbError);
    if (!db) {
        return {false, "Error opening SQLite database: " + dbError};
    }

    const std::string foldedQuery = foldAsciiAndVietnameseUtf8(query);
    const std::string normQuery = normalizeWhitespace(foldedQuery);
    const auto queryTokensOrdered = tokenizeOrdered(foldedQuery);
    const auto uniqueQueryTokens = deduplicatePreserveOrder(queryTokensOrdered);

    // Dùng Prepared Statement đọc bản ghi từ SQLite để xếp hạng theo độ liên quan từ khóa.
    const char* sql = R"SQL(
        SELECT rowid, memory_id, content, COALESCE(source_type, ''), COALESCE(source_id, ''), created_at_utc
        FROM memories
        ORDER BY created_at_utc DESC, rowid DESC;
    )SQL";

    sqlite3_stmt* rawStmt = nullptr;
    if (sqlite3_prepare_v2(db.get(), sql, -1, &rawStmt, nullptr) != SQLITE_OK) {
        return {false, std::string("Error preparing SQL statement: ") + sqlite3_errmsg(db.get())};
    }
    SqliteStmtPtr stmt(rawStmt);

    std::vector<ScoredMemory> scored;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        const auto getColText = [&](int col) -> std::string {
            const unsigned char* text = sqlite3_column_text(stmt.get(), col);
            return text ? reinterpret_cast<const char*>(text) : "";
        };

        MemoryRow row;
        row.rowid = sqlite3_column_int64(stmt.get(), 0);
        row.memoryId = getColText(1);
        row.content = getColText(2);
        row.sourceType = getColText(3);
        row.sourceId = getColText(4);
        row.createdAtUtc = getColText(5);

        ScoredMemory candidate = scoreCandidate(row, normQuery, queryTokensOrdered, uniqueQueryTokens);
        if (candidate.score > 0.0 && candidate.score >= minScore) {
            scored.push_back(std::move(candidate));
        }
    }

    // Xếp hạng tất định: điểm liên quan -> số từ khóa khớp -> mới hơn -> rowid -> memory_id
    std::stable_sort(scored.begin(), scored.end(), [](const ScoredMemory& a, const ScoredMemory& b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.matchedTokens != b.matchedTokens) return a.matchedTokens > b.matchedTokens;
        if (a.row.createdAtUtc != b.row.createdAtUtc) return a.row.createdAtUtc > b.row.createdAtUtc;
        if (a.row.rowid != b.row.rowid) return a.row.rowid > b.row.rowid;
        return a.row.memoryId < b.row.memoryId;
    });

    if (static_cast<int>(scored.size()) > limit) {
        scored.resize(static_cast<std::size_t>(limit));
    }

    nlohmann::json items = nlohmann::json::array();
    for (const auto& entry : scored) {
        items.push_back({
            {"memory_id", entry.row.memoryId},
            {"content", entry.row.content},
            {"source_type", entry.row.sourceType},
            {"source_id", entry.row.sourceId},
            {"created_at_utc", entry.row.createdAtUtc},
            {"score", entry.score}
        });
    }

    nlohmann::json resultJson = {
        {"query", query},
        {"count", items.size()},
        {"results", std::move(items)}
    };
    return {true, resultJson.dump()};
}

} // namespace edu_schedule
