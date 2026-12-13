#pragma once

#include "trajectory.h"
#include "r15_evaluation.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef EDUSCHEDULE_EVAL_HAS_SQLITE
#include <sqlite3.h>
#endif

namespace edu_schedule {

// Kỳ vọng kiểm chứng file đầu ra thực tế trên đĩa (R16).
struct FileExpectation {
    std::filesystem::path path;
    bool must_exist = true;
    std::vector<std::string> required_substrings;
    std::vector<std::string> forbidden_substrings;
};

// Kỳ vọng kiểm chứng bản ghi thực tế trong cơ sở dữ liệu SQLite (R16).
struct DbExpectation {
    std::filesystem::path db_path;
    std::string table;
    std::string column;    // Rỗng nếu chỉ kiểm tra tổng số dòng của bảng
    std::string contains;  // Chuỗi con cần khớp qua LIKE (dùng Prepared Statement)
    int min_rows = 1;
};

// Định nghĩa một bài toán đánh giá chuẩn trong tasks.json (mục VII.7.2).
struct BenchmarkTask {
    std::string id;
    std::string description;
    std::string instruction;
    std::string eval_type;       // "keyword", "functional", hoặc "vlm"
    std::string eval_script;     // Lệnh kiểm tra kết quả (nếu dùng functional)
    std::vector<std::string> expected_keywords; // Các từ khóa bắt buộc phải có
    int max_steps = 10;
    std::string difficulty;      // "easy", "medium" hoặc "hard"
    std::vector<FileExpectation> expected_files;
    std::vector<DbExpectation> expected_db;
    std::string expected_image;  // Ảnh kỳ vọng trong bằng chứng VLM (R16)
};

// Kết quả chấm điểm bài làm của Agent.
struct EvaluationResult {
    bool passed = false;
    double score = 0.0;          // Điểm số chuẩn hóa từ 0.0 đến 1.0
    std::string feedback;
    std::string failure_reason;
};

namespace eval_detail {

inline bool containsIgnoreCase(std::string_view source, std::string_view target) {
    if (target.empty()) return true;
    const auto it = std::search(
        source.begin(), source.end(),
        target.begin(), target.end(),
        [](char ch1, char ch2) {
            return std::tolower(static_cast<unsigned char>(ch1)) ==
                   std::tolower(static_cast<unsigned char>(ch2));
        }
    );
    return it != source.end();
}

inline std::string join(const std::vector<std::string>& list, std::string_view delimiter) {
    std::string res;
    for (std::size_t i = 0; i < list.size(); ++i) {
        res += list[i];
        if (i + 1 < list.size()) res += delimiter;
    }
    return res;
}

inline bool isSafeSqlIdentifier(std::string_view ident) noexcept {
    if (ident.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(ident.front());
    if (!(std::isalpha(first) || first == '_')) return false;
    for (char ch : ident) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (!(std::isalnum(u) || u == '_')) return false;
    }
    return true;
}

inline std::filesystem::path resolvePath(const std::filesystem::path& baseDir,
                                         const std::filesystem::path& target) {
    if (target.is_absolute() || baseDir.empty()) return target;
    return baseDir / target;
}

inline std::string verifyFileExpectation(const std::filesystem::path& baseDir,
                                         const FileExpectation& spec) {
    if (spec.path.empty()) return "File check failed: empty path";
    const auto fullPath = resolvePath(baseDir, spec.path);
    std::error_code ec;
    const bool exists = std::filesystem::exists(fullPath, ec);
    if (ec) return "File check failed for '" + fullPath.string() + "': " + ec.message();

    if (!spec.must_exist) {
        return exists ? ("Unexpected file exists: " + fullPath.string()) : "";
    }
    if (!exists || !std::filesystem::is_regular_file(fullPath, ec)) {
        return "Missing expected file: " + fullPath.string();
    }

    std::ifstream in(fullPath, std::ios::binary);
    if (!in.is_open()) {
        return "Cannot open expected file: " + fullPath.string();
    }
    const std::string content((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());

    for (const auto& req : spec.required_substrings) {
        if (content.find(req) == std::string::npos) {
            return "File '" + fullPath.string() + "' missing required text: " + req;
        }
    }
    for (const auto& bad : spec.forbidden_substrings) {
        if (!bad.empty() && content.find(bad) != std::string::npos) {
            return "File '" + fullPath.string() + "' contains forbidden text: " + bad;
        }
    }
    return {};
}

inline std::string verifyDbExpectation(const std::filesystem::path& baseDir,
                                       const DbExpectation& spec) {
    if (spec.db_path.empty()) return "DB check failed: empty db_path";
    if (!isSafeSqlIdentifier(spec.table)) {
        return "DB check failed: invalid table identifier '" + spec.table + "'";
    }
    if (!spec.column.empty() && !isSafeSqlIdentifier(spec.column)) {
        return "DB check failed: invalid column identifier '" + spec.column + "'";
    }

    const auto fullPath = resolvePath(baseDir, spec.db_path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(fullPath, ec)) {
        return "Missing expected SQLite database: " + fullPath.string();
    }

#ifdef EDUSCHEDULE_EVAL_HAS_SQLITE
    struct DbCloser {
        void operator()(sqlite3* db) const noexcept {
            if (db != nullptr) sqlite3_close_v2(db);
        }
    };
    struct StmtFinalizer {
        void operator()(sqlite3_stmt* stmt) const noexcept {
            if (stmt != nullptr) sqlite3_finalize(stmt);
        }
    };

    sqlite3* rawDb = nullptr;
    if (sqlite3_open_v2(fullPath.string().c_str(), &rawDb, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        const std::string err = rawDb ? sqlite3_errmsg(rawDb) : "cannot open database";
        if (rawDb != nullptr) sqlite3_close_v2(rawDb);
        return "Cannot open SQLite database '" + fullPath.string() + "': " + err;
    }
    std::unique_ptr<sqlite3, DbCloser> db(rawDb);

    // Kiểm tra bảng tồn tại qua Prepared Statement.
    {
        sqlite3_stmt* rawStmt = nullptr;
        const char* checkTableSql =
            "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?1 LIMIT 1;";
        if (sqlite3_prepare_v2(db.get(), checkTableSql, -1, &rawStmt, nullptr) != SQLITE_OK) {
            return std::string("DB check prepare failed: ") + sqlite3_errmsg(db.get());
        }
        std::unique_ptr<sqlite3_stmt, StmtFinalizer> stmt(rawStmt);
        sqlite3_bind_text(stmt.get(), 1, spec.table.c_str(),
                          static_cast<int>(spec.table.size()), SQLITE_TRANSIENT);
        if (sqlite3_step(stmt.get()) != SQLITE_ROW) {
            return "Missing expected table '" + spec.table + "' in " + fullPath.string();
        }
    }

    // Đếm số bản ghi khớp điều kiện bằng Prepared Statement để tránh SQL Injection.
    std::string countSql = "SELECT COUNT(*) FROM " + spec.table;
    if (!spec.column.empty()) {
        countSql += " WHERE CAST(" + spec.column + " AS TEXT) LIKE ?1";
    }
    countSql += ";";

    sqlite3_stmt* rawCount = nullptr;
    if (sqlite3_prepare_v2(db.get(), countSql.c_str(), -1, &rawCount, nullptr) != SQLITE_OK) {
        return std::string("DB query failed on table '") + spec.table + "': " + sqlite3_errmsg(db.get());
    }
    std::unique_ptr<sqlite3_stmt, StmtFinalizer> countStmt(rawCount);

    if (!spec.column.empty()) {
        const std::string pattern = "%" + spec.contains + "%";
        sqlite3_bind_text(countStmt.get(), 1, pattern.c_str(),
                          static_cast<int>(pattern.size()), SQLITE_TRANSIENT);
    }

    if (sqlite3_step(countStmt.get()) != SQLITE_ROW) {
        return std::string("DB step failed on table '") + spec.table + "': " + sqlite3_errmsg(db.get());
    }
    const int matchedRows = sqlite3_column_int(countStmt.get(), 0);
    if (matchedRows < spec.min_rows) {
        return "DB check failed on table '" + spec.table + "': matched "
             + std::to_string(matchedRows) + " row(s), expected >= "
             + std::to_string(spec.min_rows);
    }
    return {};
#else
    return "SQLite verification unavailable in this build for: " + fullPath.string();
#endif
}

} // namespace eval_detail

// Interface thuần ảo đại diện cho "Giám khảo chấm thi" (Strategy Pattern).
class IEvaluator {
public:
    virtual ~IEvaluator() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    // Chấm điểm dựa trên vết tích suy luận (Trajectory) và đề bài (BenchmarkTask).
    [[nodiscard]] virtual EvaluationResult evaluate(
        const Trajectory& trajectory,
        const BenchmarkTask& task
    ) const = 0;
};

// Giám khảo chấm dựa trên sự xuất hiện của từ khóa mong đợi.
class KeywordEvaluator : public IEvaluator {
public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "KeywordEvaluator";
    }

    [[nodiscard]] EvaluationResult evaluate(
        const Trajectory& trajectory,
        const BenchmarkTask& task
    ) const override {
        if (!trajectory.isSuccess()) {
            return {false, 0.0, "Agent did not complete", trajectory.getErrorMessage().empty()
                ? "Agent did not complete" : trajectory.getErrorMessage()};
        }
        if (task.expected_keywords.empty()) {
            return {trajectory.isSuccess(), trajectory.isSuccess() ? 1.0 : 0.0, "Không có yêu cầu từ khóa.", ""};
        }

        const std::string& answer = trajectory.getFinalAnswer();
        int matched = 0;
        std::vector<std::string> missing;

        for (const auto& keyword : task.expected_keywords) {
            if (eval_detail::containsIgnoreCase(answer, keyword)) {
                ++matched;
            } else {
                missing.push_back(keyword);
            }
        }

        const double score = static_cast<double>(matched) / static_cast<double>(task.expected_keywords.size());
        const bool passed = (matched == static_cast<int>(task.expected_keywords.size()));

        EvaluationResult result;
        result.passed = passed;
        result.score = score;
        if (passed) {
            result.feedback = "Đạt toàn bộ từ khóa yêu cầu (" + std::to_string(matched) + "/" +
                              std::to_string(task.expected_keywords.size()) + ")";
        } else {
            result.feedback = "Chưa đạt đủ từ khóa (" + std::to_string(matched) + "/" +
                              std::to_string(task.expected_keywords.size()) + ")";
            result.failure_reason = "Thiếu từ khóa: " + eval_detail::join(missing, ", ");
        }
        return result;
    }
};

// Giám khảo chấm dựa trên tính năng thực tế: oracle R15 (BM-05..08) và kiểm chứng file/DB tổng quát (R16).
class FunctionalEvaluator : public IEvaluator {
    std::filesystem::path root_ = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
public:
    FunctionalEvaluator() = default;
    explicit FunctionalEvaluator(const std::filesystem::path& repoRoot) : root_(repoRoot) {}

    [[nodiscard]] std::string_view name() const noexcept override {
        return "FunctionalEvaluator";
    }

    [[nodiscard]] EvaluationResult evaluate(
        const Trajectory& trajectory,
        const BenchmarkTask& task
    ) const override {
        if (!trajectory.isSuccess()) {
            return {false, 0.0, "Agent kết thúc với trạng thái thất bại.",
                    trajectory.getErrorMessage().empty() ? "Agent did not complete" : trajectory.getErrorMessage()};
        }

        if (static_cast<int>(trajectory.stepCount()) > task.max_steps) {
            return {false, 0.0, "Vượt quá số bước cho phép (" + std::to_string(task.max_steps) + ")", "Exceeded max steps"};
        }

        if (task.id == "BM-05" && task.eval_type == "functional") {
            const auto reason = bm05::check(trajectory, root_);
            if (!reason.empty()) return {false, 0.0, "BM-05 failed", reason};
            return {true, 1.0, "BM-05 verified", ""};
        }
        if (task.eval_type == "functional" && (task.id == "BM-06" || task.id == "BM-07" || task.id == "BM-08")) {
            try {
                r15::check(trajectory, task.id, root_);
                return {true, 1.0, task.id + " verified", ""};
            } catch (const std::exception& error) {
                return {false, 0.0, task.id + " failed", error.what()};
            }
        }

        // R16: Kiểm chứng artifact thực tế (file, nội dung file, bản ghi SQLite) kèm từ khóa nếu có.
        if (!task.expected_files.empty() || !task.expected_db.empty()) {
            std::size_t totalChecks = task.expected_files.size() + task.expected_db.size()
                                    + task.expected_keywords.size();
            std::size_t passedChecks = 0;
            std::vector<std::string> failures;

            for (const auto& fileSpec : task.expected_files) {
                const std::string err = eval_detail::verifyFileExpectation(root_, fileSpec);
                if (err.empty()) ++passedChecks;
                else failures.push_back(err);
            }

            for (const auto& dbSpec : task.expected_db) {
                const std::string err = eval_detail::verifyDbExpectation(root_, dbSpec);
                if (err.empty()) ++passedChecks;
                else failures.push_back(err);
            }

            const std::string& answer = trajectory.getFinalAnswer();
            for (const auto& keyword : task.expected_keywords) {
                if (eval_detail::containsIgnoreCase(answer, keyword)) {
                    ++passedChecks;
                } else {
                    failures.push_back("Missing keyword in answer: " + keyword);
                }
            }

            const bool allPassed = failures.empty();
            const double score = totalChecks > 0
                ? static_cast<double>(passedChecks) / static_cast<double>(totalChecks)
                : 0.0;

            return {
                allPassed,
                score,
                allPassed
                    ? ("Đạt kiểm chứng chức năng (" + std::to_string(passedChecks) + "/"
                       + std::to_string(totalChecks) + ")")
                    : ("Trượt kiểm chứng chức năng (" + std::to_string(passedChecks) + "/"
                       + std::to_string(totalChecks) + ")"),
                allPassed ? "" : eval_detail::join(failures, "; ")
            };
        }

        return {false, 0.0, "Unsupported functional task", "No functional oracle for " + task.id};
    }
};

// Giám khảo thẩm định kết quả từ mô hình thị giác (Vision / Strategy Pattern — R16).
// Yêu cầu có bằng chứng thị giác trong trajectory, khớp ảnh kỳ vọng (nếu khai báo)
// và chứa đủ thông tin kỳ vọng trong đáp án hoặc dữ liệu trích xuất từ ảnh.
class VLMEvaluator : public IEvaluator {
public:
    [[nodiscard]] std::string_view name() const noexcept override {
        return "VLMEvaluator";
    }

    [[nodiscard]] EvaluationResult evaluate(
        const Trajectory& trajectory,
        const BenchmarkTask& task
    ) const override {
        if (!trajectory.isSuccess()) {
            return {false, 0.0, "Agent kết thúc với trạng thái thất bại.",
                    trajectory.getErrorMessage().empty() ? "Visual extraction failed" : trajectory.getErrorMessage()};
        }

        if (static_cast<int>(trajectory.stepCount()) > task.max_steps) {
            return {false, 0.0, "Vượt quá số bước cho phép (" + std::to_string(task.max_steps) + ")",
                    "Exceeded max steps"};
        }

        const std::string& answer = trajectory.getFinalAnswer();
        if (answer.find_first_not_of(" \t\r\n") == std::string::npos) {
            return {false, 0.0, "Không trích xuất được thông tin thị giác.", "Empty final answer"};
        }

        bool hasVisualEvidence = false;
        bool imageMatched = task.expected_image.empty();
        std::string observedImage;
        std::string combinedEvidence = answer;

        for (const auto& step : trajectory.getSteps()) {
            if (!step.evidence || !step.evidence->is_object()) continue;
            const auto& ev = *step.evidence;
            const bool hasImageField = ev.contains("image") && ev["image"].is_string()
                                    && !ev["image"].get_ref<const std::string&>().empty();
            const bool hasFingerprint = ev.contains("image_fingerprint");
            const bool hasExtraction = ev.contains("extraction") && ev["extraction"].is_object();

            if (hasImageField || hasFingerprint || hasExtraction) {
                hasVisualEvidence = true;
                if (hasImageField) {
                    observedImage = ev["image"].get<std::string>();
                    if (!task.expected_image.empty() && observedImage == task.expected_image) {
                        imageMatched = true;
                    }
                }
                if (hasExtraction) {
                    combinedEvidence += "\n" + ev["extraction"].dump();
                }
            }
        }

        if (!hasVisualEvidence) {
            return {false, 0.0, "Thiếu bằng chứng thị giác trong trajectory.",
                    "Missing visual evidence in trajectory steps"};
        }

        if (!imageMatched) {
            return {false, 0.0, "Ảnh bằng chứng không khớp đề bài.",
                    "Expected image '" + task.expected_image + "', got '" + observedImage + "'"};
        }

        if (task.expected_keywords.empty()) {
            return {true, 1.0, "Thị giác máy tính trích xuất hợp lệ và có bằng chứng ảnh.", ""};
        }

        std::size_t matched = 0;
        std::vector<std::string> missing;
        for (const auto& keyword : task.expected_keywords) {
            if (eval_detail::containsIgnoreCase(combinedEvidence, keyword)) {
                ++matched;
            } else {
                missing.push_back(keyword);
            }
        }

        const double score = static_cast<double>(matched) / static_cast<double>(task.expected_keywords.size());
        const bool passed = missing.empty();
        return {
            passed,
            score,
            passed
                ? ("Đạt trích xuất thị giác (" + std::to_string(matched) + "/"
                   + std::to_string(task.expected_keywords.size()) + ")")
                : ("Thiếu thông tin trích xuất từ ảnh (" + std::to_string(matched) + "/"
                   + std::to_string(task.expected_keywords.size()) + ")"),
            passed ? "" : ("Thiếu trường/từ khóa thị giác: " + eval_detail::join(missing, ", "))
        };
    }
};

} // namespace edu_schedule
