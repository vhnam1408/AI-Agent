#pragma once

#include "scheduler/scheduler.h"

#include <chrono>
#include <expected>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace edu_schedule {

// ============================================================================
// Step: Đại diện cho một bước trong chuỗi suy luận ReAct của Agent
// (Ghi lại hộp đen: Agent quan sát gì -> nghĩ gì -> gọi tool gì -> kết quả ra sao)
// ============================================================================
struct Step {
    int step_id = 0;
    std::string thought;
    std::string action_type;  // "tool_call" hoặc "final_answer"
    std::string tool_name;    // Tên tool được gọi (nếu có)
    std::string tool_args;    // Tham số truyền vào tool
    std::string tool_result;  // Kết quả tool trả về
    bool tool_success = true;
    // Chỉ có giá trị khi API thực sự trả số token; rỗng nghĩa là không có dữ liệu.
    std::optional<int> tokens_used;
    long long latency_ms = 0;
    bool loop_warning = false;   // AgentLoop cảnh báo lặp ở bước này
    std::string error_message;   // Lỗi khiến Agent dừng ở bước này (nếu có)
    std::string terminal_status; // Trạng thái kết thúc nếu đây là bước cuối

    // Optional checker-side snapshot, captured by the tool runtime, never by the LLM.
    std::optional<nlohmann::json> checked_schedule;
    std::optional<nlohmann::json> evidence;

    [[nodiscard]] nlohmann::json toJson() const;
};

// ============================================================================
// Trajectory: Toàn bộ lịch sử hành trình giải quyết một tác vụ của Agent
// Tuân thủ chuẩn định dạng Trajectory JSON mô tả trong mục VII.7.1 của đề bài
// ============================================================================
class Trajectory {
public:
    Trajectory() = default;
    explicit Trajectory(std::string taskId, std::string modelName = "");

    [[nodiscard]] const std::string& getTaskId() const noexcept { return taskId_; }

    void setSuccess(bool success) noexcept { success_ = success; }
    [[nodiscard]] bool isSuccess() const noexcept { return success_; }

    void setTotalTimeMs(long long ms) noexcept { totalTimeMs_ = ms; }

    // Rỗng nếu không bước nào có số token từ API.
    [[nodiscard]] std::optional<int> totalTokens() const noexcept {
        return hasTokens_ ? std::optional<int>{totalTokens_} : std::nullopt;
    }

    void setFinalAnswer(std::string answer) { finalAnswer_ = std::move(answer); }
    [[nodiscard]] const std::string& getFinalAnswer() const noexcept { return finalAnswer_; }

    void setErrorMessage(std::string error) { errorMessage_ = std::move(error); }
    [[nodiscard]] const std::string& getErrorMessage() const noexcept { return errorMessage_; }

    void setStopReason(std::string reason) { stopReason_ = std::move(reason); }
    [[nodiscard]] const std::string& getStopReason() const noexcept { return stopReason_; }

    void setErrorClassification(std::string classification) {
        errorClassification_ = std::move(classification);
    }
    [[nodiscard]] const std::string& getErrorClassification() const noexcept {
        return errorClassification_;
    }

    void addStep(Step step);

    [[nodiscard]] const std::vector<Step>& getSteps() const noexcept { return steps_; }

    [[nodiscard]] std::size_t stepCount() const noexcept { return steps_.size(); }

    // Chuyển toàn bộ Trajectory sang cấu trúc JSON chuẩn của đề tài
    [[nodiscard]] nlohmann::json toJson() const;

    // Lưu file JSON xuống ổ đĩa; trả chuỗi lỗi kèm đường dẫn nếu thất bại.
    [[nodiscard]] std::expected<void, std::string> saveToFile(
        const std::filesystem::path& filePath) const;

private:
    std::string taskId_;
    std::string model_;
    bool success_ = false;
    int totalTokens_ = 0;
    bool hasTokens_ = false;
    long long totalTimeMs_ = 0;
    std::string finalAnswer_;
    std::string errorMessage_;
    std::string stopReason_;
    std::string errorClassification_;
    std::vector<Step> steps_;
};

// ============================================================================
// IcsEvent & IcsExporter (TASK-16): Xuất lịch học ra định dạng .ics chuẩn RFC 5545
// Sử dụng cấu trúc TimeSlot (từ scheduler.h), C++20 std::format và C++23 std::print
// ============================================================================
struct IcsEvent {
    std::string uid;
    std::string summary;
    std::string description;
    TimeSlot slot;
};

class IcsExporter {
public:
    // Định dạng TimePoint sang chuỗi UTC chuẩn RFC 5545 (YYYYMMDDTHHMMSSZ) bằng std::format
    [[nodiscard]] static std::string formatUtcTimestamp(TimePoint tp);

    // Escape các ký tự đặc biệt (\, ;, ,, xuống dòng) trong trường TEXT theo chuẩn RFC 5545
    [[nodiscard]] static std::string escapeText(std::string_view text);

    // Gấp dòng chuẩn RFC 5545 §3.1 (tối đa 75 octets/dòng, không cắt giữa code point UTF-8)
    [[nodiscard]] static std::string foldLine(std::string_view line);

    // Sinh nội dung chuỗi .ics hoàn chỉnh (dùng CRLF \r\n và C++20 std::format)
    [[nodiscard]] static std::string toIcsString(
        std::span<const IcsEvent> events,
        TimePoint dtStamp = std::chrono::system_clock::now());

    // Ghi nội dung .ics xuống file bằng C++23 std::print (giữ nguyên CRLF \r\n)
    [[nodiscard]] static bool saveToFile(
        const std::filesystem::path& filePath,
        std::span<const IcsEvent> events,
        TimePoint dtStamp = std::chrono::system_clock::now());
};

} // namespace edu_schedule
