#include "harness/trajectory.h"

#include <cstdio>
#include <format>
#include <fstream>
#include <memory>
#include <print>

namespace edu_schedule {

namespace {

struct FileDeleter {
    void operator()(std::FILE* file) const noexcept {
        if (file != nullptr) {
            std::fclose(file);
        }
    }
};

using UniqueFilePtr = std::unique_ptr<std::FILE, FileDeleter>;

} // namespace

// ============================================================================
// Hiện thực Step & Trajectory (TASK-16)
// ============================================================================

nlohmann::json Step::toJson() const {
    nlohmann::json result = {
        {"step_id", step_id},
        {"thought", thought},
        {"action", {
            {"type", action_type},
            {"tool", tool_name},
            {"args", tool_args}
        }},
        {"tool_result", tool_result},
        {"tool_success", tool_success},
        {"tokens_used", tokens_used ? nlohmann::json(*tokens_used) : nlohmann::json(nullptr)},
        {"latency_ms", latency_ms},
        {"loop_warning", loop_warning},
        {"error_message", error_message},
        {"terminal_status", terminal_status.empty() ? nlohmann::json(nullptr)
                                                    : nlohmann::json(terminal_status)}
    };
    if (evidence) result["evidence"] = *evidence;
    if (checked_schedule) result["checked_schedule"] = *checked_schedule;
    return result;
}

Trajectory::Trajectory(std::string taskId, std::string modelName)
    : taskId_(std::move(taskId)), model_(std::move(modelName)) {}

void Trajectory::addStep(Step step) {
    // Vision runs before the first tool. Do not count it as another Agent step.
    if (steps_.empty() && step.evidence && step.evidence->contains("vision_tokens")) {
        const auto tokens = step.evidence->at("vision_tokens").get<int>();
        if (tokens > 0) { totalTokens_ += tokens; hasTokens_ = true; }
    }
    if (step.tokens_used) {
        totalTokens_ += *step.tokens_used;
        hasTokens_ = true;
    }
    steps_.push_back(std::move(step));
}

nlohmann::json Trajectory::toJson() const {
    nlohmann::json j;
    j["task_id"] = taskId_;
    j["model"] = model_;
    j["success"] = success_;
    j["total_tokens"] = hasTokens_ ? nlohmann::json(totalTokens_) : nlohmann::json(nullptr);
    j["total_time_ms"] = totalTimeMs_;
    j["final_answer"] = finalAnswer_;
    if (!errorMessage_.empty()) {
        j["error_message"] = errorMessage_;
    }

    nlohmann::json stepsArray = nlohmann::json::array();
    for (const auto& step : steps_) {
        stepsArray.push_back(step.toJson());
    }
    j["steps"] = stepsArray;
    return j;
}

std::expected<void, std::string> Trajectory::saveToFile(
    const std::filesystem::path& filePath) const {
    if (filePath.empty()) {
        return std::unexpected("Khong the luu trajectory: duong dan file rong");
    }
    try {
        if (filePath.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(filePath.parent_path(), ec);
            if (ec) {
                return std::unexpected("Khong tao duoc thu muc '" + filePath.parent_path().string()
                                       + "': " + ec.message());
            }
        }
        std::ofstream outFile(filePath, std::ios::binary);
        if (!outFile.is_open()) {
            return std::unexpected("Khong mo duoc file trajectory de ghi: " + filePath.string());
        }
        outFile << toJson().dump(2) << '\n';
        outFile.flush();
        if (!outFile.good()) {
            return std::unexpected("Ghi du lieu trajectory that bai: " + filePath.string());
        }
        outFile.close();
        if (outFile.fail()) {
            return std::unexpected("Dong file trajectory that bai: " + filePath.string());
        }
        return {};
    } catch (const std::exception& error) {
        return std::unexpected("Loi khi luu trajectory '" + filePath.string()
                               + "': " + error.what());
    } catch (...) {
        return std::unexpected("Loi khong xac dinh khi luu trajectory: " + filePath.string());
    }
}

// ============================================================================
// Hiện thực IcsExporter chuẩn RFC 5545 bằng C++20 std::format & C++23 std::print
// ============================================================================

std::string IcsExporter::formatUtcTimestamp(TimePoint tp) {
    const auto secTp = std::chrono::floor<std::chrono::seconds>(tp);
    const auto dayTp = std::chrono::floor<std::chrono::days>(secTp);
    const std::chrono::year_month_day ymd{dayTp};
    const std::chrono::hh_mm_ss hms{secTp - dayTp};

    return std::format(
        "{:04d}{:02d}{:02d}T{:02d}{:02d}{:02d}Z",
        static_cast<int>(ymd.year()),
        static_cast<unsigned>(ymd.month()),
        static_cast<unsigned>(ymd.day()),
        static_cast<int>(hms.hours().count()),
        static_cast<int>(hms.minutes().count()),
        static_cast<int>(hms.seconds().count()));
}

std::string IcsExporter::escapeText(std::string_view text) {
    std::string escaped;
    escaped.reserve(text.size());

    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        switch (ch) {
            case '\\':
                escaped += "\\\\";
                break;
            case ';':
                escaped += "\\;";
                break;
            case ',':
                escaped += "\\,";
                break;
            case '\r':
                if (i + 1 < text.size() && text[i + 1] == '\n') {
                    ++i;
                }
                escaped += "\\n";
                break;
            case '\n':
                escaped += "\\n";
                break;
            default:
                escaped.push_back(ch);
                break;
        }
    }
    return escaped;
}

std::string IcsExporter::toIcsString(std::span<const IcsEvent> events, TimePoint dtStamp) {
    const std::string stampStr = formatUtcTimestamp(dtStamp);

    std::string out = std::format(
        "BEGIN:VCALENDAR\r\n"
        "VERSION:2.0\r\n"
        "PRODID:-//EduSchedule-Agent//Study Planner//VI\r\n"
        "CALSCALE:GREGORIAN\r\n");

    for (const auto& ev : events) {
        if (!ev.slot.isValid() || ev.uid.empty()) {
            continue;
        }
        out += std::format(
            "BEGIN:VEVENT\r\n"
            "UID:{}\r\n"
            "DTSTAMP:{}\r\n"
            "DTSTART:{}\r\n"
            "DTEND:{}\r\n"
            "SUMMARY:{}\r\n"
            "DESCRIPTION:{}\r\n"
            "END:VEVENT\r\n",
            escapeText(ev.uid),
            stampStr,
            formatUtcTimestamp(ev.slot.start),
            formatUtcTimestamp(ev.slot.end),
            escapeText(ev.summary),
            escapeText(ev.description));
    }

    out += "END:VCALENDAR\r\n";
    return out;
}

bool IcsExporter::saveToFile(
    const std::filesystem::path& filePath,
    std::span<const IcsEvent> events,
    TimePoint dtStamp) {
    try {
        if (filePath.has_parent_path()) {
            std::filesystem::create_directories(filePath.parent_path());
        }

        const std::string pathStr = filePath.string();
        UniqueFilePtr file(std::fopen(pathStr.c_str(), "wb"));
        if (!file) {
            return false;
        }

        const std::string icsContent = toIcsString(events, dtStamp);
        std::print(file.get(), "{}", icsContent);
        return std::fflush(file.get()) == 0;
    } catch (...) {
        return false;
    }
}

} // namespace edu_schedule

