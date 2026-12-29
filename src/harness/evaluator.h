#pragma once

#include "trajectory.h"
#include "r15_evaluation.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace edu_schedule {

// ============================================================================
// Declarative deterministic verification criteria for FunctionalEvaluator
// (No arbitrary shell execution from LLM output)
// ============================================================================
struct ExpectedFileCheck {
    std::string path;
    std::vector<std::string> must_contain;
    bool require_valid_ics = false;
};

struct ExpectedToolResultCheck {
    std::string tool_name;
    bool must_succeed = true;
    std::vector<std::string> must_contain;
    std::vector<std::string> json_fields_equals; // "key=value" or "nested.key=value"
};

struct FunctionalCriteria {
    std::vector<std::string> required_tools;
    std::vector<std::string> allowed_failed_tools;
    std::vector<std::string> required_answer_terms;
    std::vector<std::string> forbidden_answer_terms;
    std::optional<double> expected_numeric_value;
    double numeric_tolerance = 1e-6;
    std::vector<ExpectedFileCheck> expected_files;
    std::vector<ExpectedToolResultCheck> tool_result_checks;
    bool require_non_empty_answer = true;
    bool verify_schedule_proposal = false;
    std::optional<std::string> expected_schedule_status;
    std::optional<int> expected_recovered_minutes;
    std::optional<int> max_daily_study_minutes;
    std::string target_task_id;
    std::vector<std::string> required_preserved_session_ids;
    std::vector<std::string> required_preserved_fixed_event_ids;
    std::unordered_map<std::string, int> expected_unscheduled_missing_minutes;

    [[nodiscard]] bool hasAnyCheck() const noexcept {
        return !required_tools.empty()
            || !required_answer_terms.empty()
            || !forbidden_answer_terms.empty()
            || expected_numeric_value.has_value()
            || !expected_files.empty()
            || !tool_result_checks.empty()
            || verify_schedule_proposal
            || expected_schedule_status.has_value()
            || expected_recovered_minutes.has_value()
            || max_daily_study_minutes.has_value()
            || !required_preserved_session_ids.empty()
            || !required_preserved_fixed_event_ids.empty()
            || !expected_unscheduled_missing_minutes.empty();
    }
};

// ============================================================================
// BenchmarkTask: Định nghĩa một bài toán đánh giá chuẩn trong tasks.json
// Tuân thủ đúng format mô tả trong mục VII.7.2 của đề bài
// ============================================================================
struct BenchmarkTask {
    std::string id;
    std::string description;
    std::string instruction;
    std::string eval_type;       // "keyword", "functional", hoặc "vlm"
    std::string eval_script;     // Đường dẫn/nhãn oracle xác thực (không chạy shell tùy ý)
    std::vector<std::string> expected_keywords; // Các từ khóa bắt buộc phải có
    int max_steps = 10;
    std::string difficulty;      // "easy", "medium" hoặc "hard"
    std::filesystem::path workspace_dir; // Thư mục workspace cô lập cho mỗi lượt đánh giá
    std::string fixture;                 // Tệp fixture (nếu có)
    std::string image_path;              // Đường dẫn ảnh đầu vào (nếu là bài toán VLM/multimodal)
    FunctionalCriteria functional;       // Tiêu chí kiểm chứng tất định cho FunctionalEvaluator
    std::unordered_map<std::string, std::vector<std::string>> task_dependencies; // DAG gốc của task (từ setup)
    std::optional<Schedule> initial_schedule; // Lịch ban đầu để kiểm tra bảo toàn FixedEvent/StudySession
};

// ============================================================================
// EvaluationResult: Kết quả chấm điểm bài làm của Agent
// ============================================================================
struct EvaluationResult {
    bool passed = false;
    double score = 0.0;          // Điểm số chuẩn hóa từ 0.0 đến 1.0
    std::string feedback;
    std::string failure_reason;
};

// ============================================================================
// IEvaluator: Interface thuần ảo đại diện cho "Giám khảo chấm thi" (Strategy Pattern)
// Giúp dễ dàng thay thế giải thuật chấm điểm mà không cần sửa đổi Agent hay Runner
// ============================================================================
class IEvaluator {
public:
    virtual ~IEvaluator() = default;

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

    // Chấm điểm dựa trên vết tích suy luận (Trajectory) và đề bài (BenchmarkTask)
    [[nodiscard]] virtual EvaluationResult evaluate(
        const Trajectory& trajectory,
        const BenchmarkTask& task
    ) const = 0;
};

namespace eval_detail {

inline std::filesystem::path defaultRepoRoot() {
    return std::filesystem::path(__FILE__).parent_path().parent_path().parent_path();
}

inline std::string trimCopy(std::string_view s) {
    const auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return {};
    const auto end = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(start, end - start + 1));
}

inline char32_t decodeUtf8Codepoint(std::string_view s, std::size_t& i) noexcept {
    const unsigned char b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80U) {
        ++i;
        return b0;
    }
    if ((b0 & 0xE0U) == 0xC0U && i + 1 < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        if ((b1 & 0xC0U) == 0x80U) {
            const char32_t cp = (static_cast<char32_t>(b0 & 0x1FU) << 6) | static_cast<char32_t>(b1 & 0x3FU);
            if (cp >= 0x80U) {
                i += 2;
                return cp;
            }
        }
    } else if ((b0 & 0xF0U) == 0xE0U && i + 2 < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
        if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
            const char32_t cp = (static_cast<char32_t>(b0 & 0x0FU) << 12)
                | (static_cast<char32_t>(b1 & 0x3FU) << 6)
                | static_cast<char32_t>(b2 & 0x3FU);
            if (cp >= 0x800U) {
                i += 3;
                return cp;
            }
        }
    } else if ((b0 & 0xF8U) == 0xF0U && i + 3 < s.size()) {
        const unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
        const unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
        const unsigned char b3 = static_cast<unsigned char>(s[i + 3]);
        if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
            const char32_t cp = (static_cast<char32_t>(b0 & 0x07U) << 18)
                | (static_cast<char32_t>(b1 & 0x3FU) << 12)
                | (static_cast<char32_t>(b2 & 0x3FU) << 6)
                | static_cast<char32_t>(b3 & 0x3FU);
            if (cp >= 0x10000U && cp <= 0x10FFFFU) {
                i += 4;
                return cp;
            }
        }
    }
    ++i;
    return 0xFFFD0000U | b0; // Giữ phân biệt byte không hợp lệ UTF-8, luôn tiến i >= 1.
}

inline char32_t foldUnicodeLower(char32_t cp) noexcept {
    // ASCII A-Z
    if (cp >= U'A' && cp <= U'Z') return cp + 32;
    // Latin-1 Supplement: À..Ö (00C0..00D6) và Ø..Þ (00D8..00DE) — bao gồm À, Á, Â, Ã, È, É, Ê, Ì, Í, Ò, Ó, Ô, Õ, Ù, Ú, Ý
    if ((cp >= 0x00C0U && cp <= 0x00D6U) || (cp >= 0x00D8U && cp <= 0x00DEU)) return cp + 32;
    // Latin Extended-A: 0100..012E (chẵn -> lẻ: Ă/ă 0102/0103, Đ/đ 0110/0111, Ĩ/ĩ 0128/0129) và 014A..0176 (Ũ/ũ 0168/0169)
    if ((cp >= 0x0100U && cp <= 0x012EU) || (cp >= 0x014AU && cp <= 0x0176U)) {
        return (cp & 1U) == 0U ? (cp + 1U) : cp;
    }
    // Latin Extended-B cho tiếng Việt: Ơ/ơ (01A0/01A1), Ư/ư (01AF/01B0)
    if (cp == 0x01A0U) return 0x01A1U;
    if (cp == 0x01AFU) return 0x01B0U;
    // Latin Extended Additional (1E00..1EF9, gồm toàn bộ khối tiếng Việt 1EA0..1EF9: Ạ/ạ, Ấ/ấ, Ố/ố, Ế/ế, Ự/ự, Ỹ/ỹ...)
    if (cp >= 0x1E00U && cp <= 0x1EF9U) {
        return (cp & 1U) == 0U ? (cp + 1U) : cp;
    }
    return cp;
}

inline std::u32string toFoldedU32(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        out.push_back(foldUnicodeLower(decodeUtf8Codepoint(s, i)));
    }
    return out;
}

inline bool containsIgnoreCase(std::string_view source, std::string_view target) {
    if (target.empty()) return true;
    const std::u32string foldedSource = toFoldedU32(source);
    const std::u32string foldedTarget = toFoldedU32(target);
    return std::search(foldedSource.begin(), foldedSource.end(),
                       foldedTarget.begin(), foldedTarget.end()) != foldedSource.end();
}

inline std::string joinList(const std::vector<std::string>& list, std::string_view delimiter) {
    std::string res;
    for (std::size_t i = 0; i < list.size(); ++i) {
        res += list[i];
        if (i + 1 < list.size()) res += delimiter;
    }
    return res;
}

inline std::vector<double> extractNumbers(std::string_view text) {
    std::vector<double> values;
    std::size_t i = 0;
    while (i < text.size()) {
        const bool isSign = (text[i] == '-' || text[i] == '+')
            && (i + 1 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 1])));
        if (!std::isdigit(static_cast<unsigned char>(text[i])) && !isSign) {
            ++i;
            continue;
        }
        std::string token;
        if (isSign) {
            token.push_back(text[i++]);
        }
        bool seenDot = false;
        while (i < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            if (std::isdigit(c)) {
                token.push_back(static_cast<char>(c));
                ++i;
            } else if (c == ',' && i + 3 < text.size()
                       && std::isdigit(static_cast<unsigned char>(text[i + 1]))
                       && std::isdigit(static_cast<unsigned char>(text[i + 2]))
                       && std::isdigit(static_cast<unsigned char>(text[i + 3]))
                       && !seenDot) {
                // Bỏ qua dấu phẩy phân tách hàng nghìn kiểu 4,669
                ++i;
            } else if (c == '.' && !seenDot
                       && i + 1 < text.size()
                       && std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
                seenDot = true;
                token.push_back('.');
                ++i;
            } else {
                break;
            }
        }
        try {
            std::size_t idx = 0;
            const double val = std::stod(token, &idx);
            if (idx == token.size() && std::isfinite(val)) {
                values.push_back(val);
            }
        } catch (...) {
        }
    }
    return values;
}

inline bool containsNumber(std::string_view text, double expected, double tolerance) {
    const auto nums = extractNumbers(text);
    for (double v : nums) {
        if (std::fabs(v - expected) <= tolerance) {
            return true;
        }
    }
    return false;
}

inline std::string unfoldIcs(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ) {
        if (i + 2 < raw.size() && raw[i] == '\r' && raw[i + 1] == '\n'
            && (raw[i + 2] == ' ' || raw[i + 2] == '\t')) {
            i += 3;
        } else {
            out.push_back(raw[i++]);
        }
    }
    return out;
}

inline long long timePointToUtcSeconds(TimePoint tp) noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(tp.time_since_epoch()).count();
}

inline std::string_view sessionStatusToString(SessionStatus st) noexcept {
    switch (st) {
    case SessionStatus::Planned:   return "Planned";
    case SessionStatus::Completed: return "Completed";
    case SessionStatus::Missed:    return "Missed";
    case SessionStatus::Cancelled: return "Cancelled";
    }
    return "Planned";
}

inline bool checkJsonFieldEquals(const nlohmann::json& doc, std::string_view expr) {
    const auto eqPos = expr.find('=');
    if (eqPos == std::string_view::npos) return false;
    const std::string_view keyPath = expr.substr(0, eqPos);
    const std::string_view expectedVal = expr.substr(eqPos + 1);

    const nlohmann::json* cur = &doc;
    std::size_t pos = 0;
    while (pos < keyPath.size()) {
        const auto dot = keyPath.find('.', pos);
        const std::string key(
            keyPath.substr(pos, dot == std::string_view::npos ? std::string_view::npos : dot - pos));
        if (!cur->is_object() || !cur->contains(key)) return false;
        cur = &(*cur)[key];
        if (dot == std::string_view::npos) break;
        pos = dot + 1;
    }

    if (cur->is_string()) return cur->get<std::string>() == expectedVal;
    if (cur->is_boolean()) return (cur->get<bool>() ? "true" : "false") == expectedVal;
    if (cur->is_number_integer()) return std::to_string(cur->get<long long>()) == expectedVal;
    if (cur->is_null()) return expectedVal == "null";
    return cur->dump() == expectedVal;
}

} // namespace eval_detail

// ============================================================================
// KeywordEvaluator: Giám khảo chấm dựa trên sự xuất hiện của từ khóa mong đợi
// ============================================================================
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
            return {false, 0.0, "Agent did not complete",
                    trajectory.getErrorMessage().empty() ? "Agent did not complete" : trajectory.getErrorMessage()};
        }
        if (static_cast<int>(trajectory.stepCount()) > task.max_steps) {
            return {false, 0.0, "Vượt quá số bước cho phép (" + std::to_string(task.max_steps) + ")",
                    "Exceeded max steps"};
        }
        if (task.expected_keywords.empty()) {
            const bool hasAnswer = !eval_detail::trimCopy(trajectory.getFinalAnswer()).empty();
            return {hasAnswer, hasAnswer ? 1.0 : 0.0,
                    hasAnswer ? "Không có yêu cầu từ khóa." : "Final answer rỗng.",
                    hasAnswer ? "" : "Empty final answer"};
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
            result.failure_reason = "Thiếu từ khóa: " + eval_detail::joinList(missing, ", ");
        }
        return result;
    }
};

// ============================================================================
// FunctionalEvaluator: Giám khảo chấm dựa trên tiêu chí tất định thực chất:
// - R15 oracles (BM-05..BM-08) từ AI-Agent
// - Deterministic FunctionalCriteria (tool calls, tool outputs, số học,
//   artifact filesystem/ICS, lịch học & DAG/recovery) từ Demo-AI-Agent
// ============================================================================
class FunctionalEvaluator : public IEvaluator {
    std::filesystem::path root_ = eval_detail::defaultRepoRoot();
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
            return {false, 0.0, "Vượt quá số bước cho phép (" + std::to_string(task.max_steps) + ")",
                    "Exceeded max steps"};
        }

        // 0. R15 dedicated oracles (BM-05..BM-08) khi không dùng FunctionalCriteria tổng quát
        if (task.eval_type == "functional" && !task.functional.hasAnyCheck()) {
            if (task.id == "BM-05") {
                const auto reason = bm05::check(trajectory, root_);
                if (!reason.empty()) return {false, 0.0, "BM-05 failed", reason};
                return {true, 1.0, "BM-05 verified", ""};
            }
            if (task.id == "BM-06" || task.id == "BM-07" || task.id == "BM-08") {
                try {
                    r15::check(trajectory, task.id, root_);
                    return {true, 1.0, task.id + " verified", ""};
                } catch (const std::exception& error) {
                    return {false, 0.0, task.id + " failed", error.what()};
                }
            }
        }

        const auto& criteria = task.functional;
        const std::string answer = eval_detail::trimCopy(trajectory.getFinalAnswer());
        if (criteria.require_non_empty_answer && answer.empty()) {
            return {false, 0.0, "Agent không đưa ra câu trả lời cuối cùng.", "Empty final answer"};
        }

        const bool hasCriteria = criteria.hasAnyCheck() || !task.expected_keywords.empty();
        if (!hasCriteria) {
            return {false, 0.0,
                    "Unsupported functional task",
                    "No functional oracle for " + task.id};
        }

        int totalChecks = 0;
        int passedChecks = 0;
        std::vector<std::string> failures;

        auto recordCheck = [&](bool ok, std::string failureMsg) {
            ++totalChecks;
            if (ok) {
                ++passedChecks;
            } else {
                failures.push_back(std::move(failureMsg));
            }
        };

        const auto& steps = trajectory.getSteps();

        // 1. Kiểm tra mọi công cụ bắt buộc đã được gọi và đạt trạng thái hợp lệ
        const std::set<std::string> allowedFailures(
            criteria.allowed_failed_tools.begin(), criteria.allowed_failed_tools.end());
        for (const auto& reqTool : criteria.required_tools) {
            bool called = false;
            bool succeeded = false;
            for (const auto& step : steps) {
                if (step.action_type == "tool_call" && step.tool_name == reqTool) {
                    called = true;
                    if (step.tool_success) {
                        succeeded = true;
                    }
                }
            }
            const bool ok = called && (succeeded || allowedFailures.contains(reqTool));
            recordCheck(ok, !called
                ? ("Required tool not called: " + reqTool)
                : ("Required tool failed: " + reqTool));
        }

        // 2. Kiểm tra nội dung kết quả trả về từ từng công cụ
        for (const auto& tc : criteria.tool_result_checks) {
            bool matchedStep = false;
            std::string lastDetail = "Tool not called: " + tc.tool_name;
            for (const auto& step : steps) {
                if (step.action_type != "tool_call" || step.tool_name != tc.tool_name) continue;
                if (step.tool_success != tc.must_succeed) {
                    lastDetail = "Tool '" + tc.tool_name + "' success="
                        + (step.tool_success ? "true" : "false")
                        + " (expected " + (tc.must_succeed ? "true" : "false") + ")";
                    continue;
                }
                bool contentOk = true;
                for (const auto& needle : tc.must_contain) {
                    if (!eval_detail::containsIgnoreCase(step.tool_result, needle)) {
                        contentOk = false;
                        lastDetail = "Tool '" + tc.tool_name + "' output missing '" + needle + "'";
                        break;
                    }
                }
                if (contentOk && !tc.json_fields_equals.empty()) {
                    const auto parsed = nlohmann::json::parse(step.tool_result, nullptr, false);
                    if (parsed.is_discarded() || !parsed.is_object()) {
                        contentOk = false;
                        lastDetail = "Tool '" + tc.tool_name + "' output is not valid JSON object";
                    } else {
                        for (const auto& expr : tc.json_fields_equals) {
                            if (!eval_detail::checkJsonFieldEquals(parsed, expr)) {
                                contentOk = false;
                                lastDetail = "Tool '" + tc.tool_name + "' JSON assertion failed: " + expr;
                                break;
                            }
                        }
                    }
                }
                if (contentOk) {
                    matchedStep = true;
                    break;
                }
            }
            recordCheck(matchedStep, lastDetail);
        }

        // 3. Kiểm tra giá trị số tất định (ví dụ bài toán calculator)
        if (criteria.expected_numeric_value.has_value()) {
            const double expected = *criteria.expected_numeric_value;
            const bool inAnswer = eval_detail::containsNumber(answer, expected, criteria.numeric_tolerance);
            recordCheck(inAnswer, "Final answer missing expected numeric value: " + std::to_string(expected));

            const bool calcRequired = std::find(
                criteria.required_tools.begin(), criteria.required_tools.end(), "calculator")
                != criteria.required_tools.end();
            if (calcRequired) {
                bool inCalcOutput = false;
                for (const auto& step : steps) {
                    if (step.action_type == "tool_call" && step.tool_name == "calculator"
                        && step.tool_success
                        && eval_detail::containsNumber(step.tool_result, expected, criteria.numeric_tolerance)) {
                        inCalcOutput = true;
                        break;
                    }
                }
                recordCheck(inCalcOutput,
                    "Calculator tool output did not produce expected numeric value: " + std::to_string(expected));
            }
        }

        // 4. Kiểm tra các từ khóa / thuật ngữ bắt buộc & cấm trong final_answer
        for (const auto& term : criteria.required_answer_terms) {
            recordCheck(eval_detail::containsIgnoreCase(answer, term),
                        "Final answer missing required term: " + term);
        }
        for (const auto& kw : task.expected_keywords) {
            recordCheck(eval_detail::containsIgnoreCase(answer, kw),
                        "Final answer missing expected keyword: " + kw);
        }
        for (const auto& forbidden : criteria.forbidden_answer_terms) {
            recordCheck(!eval_detail::containsIgnoreCase(answer, forbidden),
                        "Final answer contains forbidden term: " + forbidden);
        }

        // 5. Kiểm tra artifact thực tế trên filesystem (file tạo ra, nội dung, chuẩn ICS)
        for (const auto& fc : criteria.expected_files) {
            const std::filesystem::path relPath(
                std::u8string_view(reinterpret_cast<const char8_t*>(fc.path.data()), fc.path.size()));
            const std::filesystem::path fullPath =
                (!task.workspace_dir.empty() && relPath.is_relative())
                    ? (task.workspace_dir / relPath)
                    : relPath;

            std::error_code ec;
            const bool exists = std::filesystem::exists(fullPath, ec)
                && std::filesystem::is_regular_file(fullPath, ec);
            recordCheck(exists, "Missing expected artifact file: " + fc.path);
            if (!exists) continue;

            std::ifstream in(fullPath, std::ios::binary);
            const std::string rawContent(
                (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            recordCheck(!rawContent.empty(), "Artifact file is empty: " + fc.path);

            const std::string searchable = fc.require_valid_ics
                ? eval_detail::unfoldIcs(rawContent)
                : rawContent;
            for (const auto& needle : fc.must_contain) {
                recordCheck(eval_detail::containsIgnoreCase(searchable, needle),
                            "Artifact '" + fc.path + "' missing content: " + needle);
            }

            if (fc.require_valid_ics) {
                bool icsOk = rawContent.starts_with("BEGIN:VCALENDAR\r\n")
                    && rawContent.ends_with("END:VCALENDAR\r\n")
                    && rawContent.find("\r\r\n") == std::string::npos
                    && searchable.find("BEGIN:VEVENT\r\n") != std::string::npos
                    && searchable.find("UID:") != std::string::npos
                    && searchable.find("DTSTART:") != std::string::npos
                    && searchable.find("DTEND:") != std::string::npos
                    && searchable.find("DTSTAMP:") != std::string::npos
                    && searchable.find("SUMMARY:") != std::string::npos
                    && searchable.find("END:VEVENT\r\n") != std::string::npos;
                // Kiểm tra độ dài mỗi dòng vật lý <= 75 octets (RFC 5545 §3.1)
                if (icsOk) {
                    std::size_t pos = 0;
                    while (pos < rawContent.size()) {
                        const auto crlf = rawContent.find("\r\n", pos);
                        if (crlf == std::string::npos || (crlf - pos) > 75) {
                            icsOk = false;
                            break;
                        }
                        pos = crlf + 2;
                    }
                }
                recordCheck(icsOk, "Artifact '" + fc.path + "' failed RFC 5545 ICS validation");
            }
        }

        // 6. Kiểm tra cấu trúc và ràng buộc cứng của kết quả schedule_solver (không tin lời tự nhận của LLM)
        const bool needScheduleCheck = criteria.verify_schedule_proposal
            || criteria.expected_schedule_status.has_value()
            || criteria.expected_recovered_minutes.has_value()
            || !criteria.required_preserved_session_ids.empty()
            || !criteria.required_preserved_fixed_event_ids.empty()
            || !criteria.expected_unscheduled_missing_minutes.empty();

        if (needScheduleCheck) {
            const Step* lastSolverStep = nullptr;
            for (const auto& step : steps) {
                if (step.action_type == "tool_call" && step.tool_name == "schedule_solver") {
                    lastSolverStep = &step;
                }
            }
            recordCheck(lastSolverStep != nullptr, "Missing schedule_solver tool call for schedule verification");
            if (lastSolverStep != nullptr) {
                const auto solverJson = nlohmann::json::parse(lastSolverStep->tool_result, nullptr, false);
                const bool validJson = !solverJson.is_discarded() && solverJson.is_object()
                    && solverJson.contains("proposed_schedule")
                    && solverJson["proposed_schedule"].is_object();
                recordCheck(validJson, "schedule_solver did not return a valid proposal JSON");

                if (validJson) {
                    recordCheck(solverJson.value("preview_only", false) && !solverJson.value("committed", true),
                                "schedule_solver proposal violated preview_only/committed=false invariant");

                    const std::string status = solverJson.value("status", "");
                    if (criteria.expected_schedule_status.has_value()) {
                        recordCheck(status == *criteria.expected_schedule_status,
                                    "Unexpected schedule status: got '" + status
                                    + "', expected '" + *criteria.expected_schedule_status + "'");
                    }

                    const auto& prop = solverJson["proposed_schedule"];
                    const auto& fixedEvents = prop.value("fixed_events", nlohmann::json::array());
                    const auto& sessions = prop.value("study_sessions", nlohmann::json::array());

                    std::unordered_map<std::string, const FixedEvent*> initialFixedById;
                    std::unordered_map<std::string, const StudySession*> initialSessionById;
                    if (task.initial_schedule.has_value()) {
                        for (const auto& origFe : task.initial_schedule->fixedEvents) {
                            initialFixedById[origFe.id] = &origFe;
                        }
                        for (const auto& origSs : task.initial_schedule->studySessions) {
                            initialSessionById[origSs.id] = &origSs;
                        }
                    }

                    auto checkFixedPreserved = [&](const std::string& reqFixedId) {
                        const nlohmann::json* matched = nullptr;
                        for (const auto& fe : fixedEvents) {
                            if (fe.is_object() && fe.value("id", "") == reqFixedId) {
                                matched = &fe;
                                break;
                            }
                        }
                        if (matched == nullptr) {
                            recordCheck(false, "Fixed event not preserved: " + reqFixedId);
                            return;
                        }
                        bool intact = true;
                        if (const auto it = initialFixedById.find(reqFixedId); it != initialFixedById.end()) {
                            const long long expStart = eval_detail::timePointToUtcSeconds(it->second->time.start);
                            const long long expEnd = eval_detail::timePointToUtcSeconds(it->second->time.end);
                            const bool hasIntTimes = matched->contains("start_utc_seconds")
                                && (*matched)["start_utc_seconds"].is_number_integer()
                                && matched->contains("end_utc_seconds")
                                && (*matched)["end_utc_seconds"].is_number_integer();
                            intact = hasIntTimes
                                && (*matched)["start_utc_seconds"].get<long long>() == expStart
                                && (*matched)["end_utc_seconds"].get<long long>() == expEnd;
                        }
                        recordCheck(intact, "Fixed event time range was modified: " + reqFixedId);
                    };

                    auto checkSessionPreserved = [&](const std::string& reqSessId) {
                        const nlohmann::json* matched = nullptr;
                        for (const auto& ss : sessions) {
                            if (ss.is_object() && ss.value("id", "") == reqSessId) {
                                matched = &ss;
                                break;
                            }
                        }
                        if (matched == nullptr) {
                            recordCheck(false, "Required session not preserved: " + reqSessId);
                            return;
                        }
                        bool intact = true;
                        if (const auto it = initialSessionById.find(reqSessId); it != initialSessionById.end()) {
                            const long long expStart = eval_detail::timePointToUtcSeconds(it->second->time.start);
                            const long long expEnd = eval_detail::timePointToUtcSeconds(it->second->time.end);
                            const bool hasFields = matched->contains("start_utc_seconds")
                                && (*matched)["start_utc_seconds"].is_number_integer()
                                && matched->contains("end_utc_seconds")
                                && (*matched)["end_utc_seconds"].is_number_integer()
                                && matched->contains("is_locked")
                                && (*matched)["is_locked"].is_boolean();
                            intact = hasFields
                                && (*matched)["start_utc_seconds"].get<long long>() == expStart
                                && (*matched)["end_utc_seconds"].get<long long>() == expEnd
                                && (*matched)["is_locked"].get<bool>() == it->second->isLocked
                                && matched->value("task_id", "") == it->second->taskId
                                && matched->value("status", "") == eval_detail::sessionStatusToString(it->second->status);
                        }
                        recordCheck(intact, "Required session attributes (time/lock/status) were modified: " + reqSessId);
                    };

                    // Kiểm tra bảo toàn FixedEvents (cả ID lẫn khung giờ start/end nguyên vẹn)
                    std::set<std::string> checkedFixedIds;
                    for (const auto& reqFixedId : criteria.required_preserved_fixed_event_ids) {
                        if (checkedFixedIds.insert(reqFixedId).second) {
                            checkFixedPreserved(reqFixedId);
                        }
                    }
                    if (criteria.verify_schedule_proposal && task.initial_schedule.has_value()) {
                        for (const auto& origFe : task.initial_schedule->fixedEvents) {
                            if (checkedFixedIds.insert(origFe.id).second) {
                                checkFixedPreserved(origFe.id);
                            }
                        }
                    }

                    // Kiểm tra bảo toàn Sessions (vd: S_CODE_MISSED, S_UML_LOCKED — cả start/end/is_locked/status)
                    std::set<std::string> checkedSessionIds;
                    for (const auto& reqSessId : criteria.required_preserved_session_ids) {
                        if (checkedSessionIds.insert(reqSessId).second) {
                            checkSessionPreserved(reqSessId);
                        }
                    }
                    if (criteria.verify_schedule_proposal && task.initial_schedule.has_value()) {
                        for (const auto& origSs : task.initial_schedule->studySessions) {
                            if (origSs.isLocked && checkedSessionIds.insert(origSs.id).second) {
                                checkSessionPreserved(origSs.id);
                            }
                        }
                    }

                    // Kiểm tra chặt chẽ cho kịch bản Infeasible (BUG-04):
                    // Không được bịa phiên học mới, phải có error.code == "NoValidSchedule",
                    // reasons không rỗng, và unscheduled_tasks khớp cấu hình (nếu có).
                    const bool checkingInfeasible =
                        (criteria.expected_schedule_status.has_value()
                         && *criteria.expected_schedule_status == "Infeasible")
                        || (criteria.verify_schedule_proposal && status == "Infeasible");
                    if (checkingInfeasible) {
                        std::size_t newSessionCount = 0;
                        for (const auto& ss : sessions) {
                            if (!ss.is_object()) {
                                ++newSessionCount;
                                continue;
                            }
                            const std::string sid = ss.value("id", "");
                            if (!initialSessionById.contains(sid)) {
                                ++newSessionCount;
                            }
                        }
                        recordCheck(newSessionCount == 0,
                                    "Infeasible schedule fabricated " + std::to_string(newSessionCount) + " new study session(s)");

                        const bool hasNoValidError = solverJson.contains("error")
                            && solverJson["error"].is_object()
                            && solverJson["error"].value("code", "") == "NoValidSchedule";
                        recordCheck(hasNoValidError,
                                    "Infeasible schedule_solver output missing error.code == 'NoValidSchedule'");

                        const bool hasReasons = solverJson.contains("reasons")
                            && solverJson["reasons"].is_array()
                            && !solverJson["reasons"].empty();
                        recordCheck(hasReasons, "Infeasible schedule_solver output has empty reasons");
                    }

                    // Đối chiếu unscheduled_tasks (missing_minutes) khi có cấu hình
                    if (!criteria.expected_unscheduled_missing_minutes.empty()) {
                        std::unordered_map<std::string, int> actualUnscheduled;
                        bool unscheduledValid = solverJson.contains("unscheduled_tasks")
                            && solverJson["unscheduled_tasks"].is_array();
                        if (unscheduledValid) {
                            for (const auto& ut : solverJson["unscheduled_tasks"]) {
                                if (!ut.is_object() || !ut.contains("task_id") || !ut["task_id"].is_string()
                                    || !ut.contains("missing_minutes") || !ut["missing_minutes"].is_number_integer()) {
                                    unscheduledValid = false;
                                    break;
                                }
                                actualUnscheduled[ut["task_id"].get<std::string>()] =
                                    ut["missing_minutes"].get<int>();
                            }
                        }
                        const bool matchesExpected = unscheduledValid
                            && actualUnscheduled == criteria.expected_unscheduled_missing_minutes;
                        recordCheck(matchesExpected,
                                    "unscheduled_tasks missing_minutes mismatch expected criteria");
                    }

                    if (criteria.verify_schedule_proposal && status != "Infeasible") {
                        std::unordered_map<std::string, long long> deadlines;
                        // Lấy DAG dependencies trực tiếp từ BenchmarkTask (setup gốc),
                        // sau đó bổ sung thêm nếu solverJson["tasks"] có khai báo.
                        std::unordered_map<std::string, std::vector<std::string>> taskDependencies =
                            task.task_dependencies;
                        if (solverJson.contains("tasks") && solverJson["tasks"].is_array()) {
                            for (const auto& t : solverJson["tasks"]) {
                                if (t.is_object() && t.contains("task_id") && t["task_id"].is_string()) {
                                    const std::string tid = t["task_id"].get<std::string>();
                                    if (t.contains("official_deadline_utc_seconds")
                                        && t["official_deadline_utc_seconds"].is_number_integer()) {
                                        deadlines[tid] = t["official_deadline_utc_seconds"].get<long long>();
                                    }
                                    if (t.contains("dependencies") && t["dependencies"].is_array()) {
                                        auto& depsVec = taskDependencies[tid];
                                        for (const auto& dep : t["dependencies"]) {
                                            if (dep.is_string()) {
                                                const std::string depId = dep.get<std::string>();
                                                if (std::find(depsVec.begin(), depsVec.end(), depId) == depsVec.end()) {
                                                    depsVec.push_back(depId);
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        struct Interval { long long start; long long end; std::string id; };
                        std::vector<Interval> fixedIntervals;
                        for (const auto& fe : fixedEvents) {
                            if (fe.is_object()) {
                                fixedIntervals.push_back({
                                    fe.value("start_utc_seconds", 0LL),
                                    fe.value("end_utc_seconds", 0LL),
                                    fe.value("id", "")
                                });
                            }
                        }

                        std::vector<Interval> occupiedSessions;
                        std::unordered_map<std::string, long long> taskFirstStart;
                        std::unordered_map<std::string, long long> taskLastEnd;
                        std::unordered_map<long long, long long> dailyMinutesUtc7;
                        bool noOverlap = true;
                        bool deadlinesRespected = true;
                        bool validRanges = true;
                        long long targetPlannedMinutes = 0;

                        for (const auto& ss : sessions) {
                            if (!ss.is_object()) continue;
                            const std::string sStatus = ss.value("status", "");
                            const long long sStart = ss.value("start_utc_seconds", 0LL);
                            const long long sEnd = ss.value("end_utc_seconds", 0LL);
                            const std::string sTask = ss.value("task_id", "");

                            if (sStart >= sEnd) {
                                validRanges = false;
                            }
                            if (sStatus == "Planned" || sStatus == "Completed") {
                                for (const auto& fe : fixedIntervals) {
                                    if (sStart < fe.end && fe.start < sEnd) noOverlap = false;
                                }
                                for (const auto& prev : occupiedSessions) {
                                    if (sStart < prev.end && prev.start < sEnd) noOverlap = false;
                                }
                                occupiedSessions.push_back({sStart, sEnd, ss.value("id", "")});

                                if (!taskFirstStart.contains(sTask) || sStart < taskFirstStart[sTask]) {
                                    taskFirstStart[sTask] = sStart;
                                }
                                if (!taskLastEnd.contains(sTask) || sEnd > taskLastEnd[sTask]) {
                                    taskLastEnd[sTask] = sEnd;
                                }

                                if (sStatus == "Planned") {
                                    if (const auto dIt = deadlines.find(sTask); dIt != deadlines.end()) {
                                        if (sEnd > dIt->second) deadlinesRespected = false;
                                    }
                                    const long long mins = (sEnd - sStart) / 60;
                                    const long long localDay = (sStart + 7 * 3600) / 86400;
                                    dailyMinutesUtc7[localDay] += mins;
                                    if (!criteria.target_task_id.empty() && sTask == criteria.target_task_id) {
                                        targetPlannedMinutes += mins;
                                    }
                                }
                            }
                        }

                        bool dependencyOrderRespected = true;
                        for (const auto& [tid, deps] : taskDependencies) {
                            const auto startIt = taskFirstStart.find(tid);
                            if (startIt == taskFirstStart.end()) continue;
                            for (const auto& depId : deps) {
                                const auto depEndIt = taskLastEnd.find(depId);
                                if (depEndIt != taskLastEnd.end() && depEndIt->second > startIt->second) {
                                    dependencyOrderRespected = false;
                                }
                            }
                        }

                        recordCheck(validRanges, "Proposed schedule contains invalid session time range");
                        recordCheck(noOverlap, "Proposed schedule has overlapping sessions or fixed event conflict");
                        recordCheck(deadlinesRespected, "Proposed schedule violates an official task deadline");
                        recordCheck(dependencyOrderRespected, "Proposed schedule violates task dependency DAG order");

                        if (criteria.max_daily_study_minutes.has_value()) {
                            bool dailyLimitOk = true;
                            for (const auto& [dayIdx, mins] : dailyMinutesUtc7) {
                                (void)dayIdx;
                                if (mins > *criteria.max_daily_study_minutes) {
                                    dailyLimitOk = false;
                                }
                            }
                            recordCheck(dailyLimitOk,
                                "Proposed schedule exceeds max_daily_study_minutes="
                                + std::to_string(*criteria.max_daily_study_minutes));
                        }

                        if (criteria.expected_recovered_minutes.has_value()) {
                            recordCheck(targetPlannedMinutes >= *criteria.expected_recovered_minutes,
                                        "Insufficient recovered minutes for " + criteria.target_task_id
                                        + ": got " + std::to_string(targetPlannedMinutes)
                                        + ", expected >= " + std::to_string(*criteria.expected_recovered_minutes));
                        }
                    }
                }
            }
        }

        EvaluationResult result;
        result.passed = (totalChecks > 0 && passedChecks == totalChecks);
        result.score = totalChecks > 0
            ? (static_cast<double>(passedChecks) / static_cast<double>(totalChecks))
            : 0.0;
        if (result.passed) {
            result.feedback = "Đạt tất cả tiêu chí kiểm chứng chức năng ("
                + std::to_string(passedChecks) + "/" + std::to_string(totalChecks) + ").";
        } else {
            result.feedback = "Chưa đạt đủ tiêu chí chức năng ("
                + std::to_string(passedChecks) + "/" + std::to_string(totalChecks) + ").";
            result.failure_reason = eval_detail::joinList(failures, "; ");
        }
        return result;
    }
};

// ============================================================================
// VLMEvaluator: Giám khảo thẩm định kết quả thị giác (Vision) dựa trên ground truth.
// KHÔNG bao giờ PASS chỉ vì câu trả lời khác rỗng.
// ============================================================================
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
            return {false, 0.0, "Agent thị giác thất bại.",
                    trajectory.getErrorMessage().empty() ? "Vision agent failed" : trajectory.getErrorMessage()};
        }
        if (static_cast<int>(trajectory.stepCount()) > task.max_steps) {
            return {false, 0.0, "Vượt quá số bước cho phép (" + std::to_string(task.max_steps) + ")",
                    "Exceeded max steps"};
        }
        const std::string answer = eval_detail::trimCopy(trajectory.getFinalAnswer());
        if (answer.empty()) {
            return {false, 0.0, "Không trích xuất được thông tin thị giác.", "Empty visual answer"};
        }

        const bool hasFunctional = task.functional.hasAnyCheck();
        const bool hasKeywords = !task.expected_keywords.empty();
        if (!hasFunctional && !hasKeywords) {
            return {false, 0.0,
                    "Task VLM thiếu ground truth (expected_keywords hoặc functional criteria).",
                    "Missing deterministic VLM ground truth criteria"};
        }

        if (hasFunctional) {
            FunctionalEvaluator funcEval;
            return funcEval.evaluate(trajectory, task);
        }

        KeywordEvaluator kw;
        return kw.evaluate(trajectory, task);
    }
};

// ============================================================================
// Strategy Factory & DispatchingEvaluator: Chọn Strategy đúng theo task.eval_type
// ============================================================================
[[nodiscard]] inline std::shared_ptr<IEvaluator> createEvaluator(
    std::string_view evalType,
    const std::filesystem::path& repoRoot = eval_detail::defaultRepoRoot()) {
    if (evalType == "keyword") {
        return std::make_shared<KeywordEvaluator>();
    }
    if (evalType == "functional") {
        return std::make_shared<FunctionalEvaluator>(repoRoot);
    }
    if (evalType == "vlm") {
        return std::make_shared<VLMEvaluator>();
    }
    throw std::invalid_argument("Unsupported evaluator type: " + std::string(evalType));
}

class DispatchingEvaluator final : public IEvaluator {
    std::filesystem::path root_ = eval_detail::defaultRepoRoot();
public:
    DispatchingEvaluator() = default;
    explicit DispatchingEvaluator(std::filesystem::path repoRoot) : root_(std::move(repoRoot)) {}

    [[nodiscard]] std::string_view name() const noexcept override {
        return "DispatchingEvaluator";
    }

    [[nodiscard]] EvaluationResult evaluate(
        const Trajectory& trajectory,
        const BenchmarkTask& task
    ) const override {
        const std::string_view type = task.eval_type.empty() ? "keyword" : std::string_view(task.eval_type);
        const auto strategy = createEvaluator(type, root_);
        return strategy->evaluate(trajectory, task);
    }
};

} // namespace edu_schedule
