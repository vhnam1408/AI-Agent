#include "harness/trajectory.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <system_error>

namespace edu_schedule {

// ============================================================================
// Hiện thực Step & Trajectory (TASK-16)
// ============================================================================

nlohmann::json Step::toJson() const {
    nlohmann::json result = {
        {"step_id", step_id},
        {"thought", thought.empty() ? nlohmann::json(nullptr) : nlohmann::json(thought)},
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
    if (steps_.empty() && step.evidence && step.evidence->is_object()
        && step.evidence->contains("vision_tokens")
        && step.evidence->at("vision_tokens").is_number_integer()) {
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
    j["stop_reason"] = stopReason_.empty() ? nlohmann::json(nullptr) : nlohmann::json(stopReason_);
    j["error_classification"] = errorClassification_.empty()
        ? nlohmann::json(nullptr) : nlohmann::json(errorClassification_);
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

std::string IcsExporter::foldLine(std::string_view line) {
    constexpr std::size_t kMaxOctets = 75;
    if (line.size() <= kMaxOctets) {
        return std::string(line);
    }

    std::string folded;
    folded.reserve(line.size() + (line.size() / kMaxOctets) * 3);

    std::size_t pos = 0;
    bool firstLine = true;
    while (pos < line.size()) {
        // Dòng nối tiếp bắt đầu bằng 1 khoảng trắng ' ' nên còn tối đa 74 octets nội dung.
        const std::size_t maxChunk = firstLine ? kMaxOctets : (kMaxOctets - 1);
        const std::size_t remaining = line.size() - pos;
        std::size_t chunk = std::min(maxChunk, remaining);

        if (pos + chunk < line.size()) {
            // 1. Bảo đảm không cắt giữa code point UTF-8 (byte nối tiếp dạng 10xxxxxx)
            while (chunk > 0 && (static_cast<unsigned char>(line[pos + chunk]) & 0xC0) == 0x80) {
                --chunk;
            }
            // 2. Ưu tiên ngắt sạch ngay sau "\\n" hoặc tại khoảng trắng để tránh cắt giữa URL/từ
            std::size_t preferred = 0;
            for (std::size_t i = chunk; i >= 2; --i) {
                if (line[pos + i - 2] == '\\' && line[pos + i - 1] == 'n') {
                    preferred = i;
                    break;
                }
            }
            if (preferred == 0) {
                for (std::size_t i = chunk; i >= 1; --i) {
                    if (line[pos + i - 1] == ' ') {
                        preferred = i;
                        break;
                    }
                }
            }
            if (preferred > 0) {
                chunk = preferred;
            }
            // Trường hợp đặc biệt ký tự đơn vượt quá biên (không xảy ra với UTF-8 chuẩn <= 4 bytes)
            if (chunk == 0) {
                chunk = std::min<std::size_t>(remaining, 4);
                while (chunk < remaining && (static_cast<unsigned char>(line[pos + chunk]) & 0xC0) == 0x80) {
                    ++chunk;
                }
            }
        }

        if (!firstLine) {
            folded += "\r\n ";
        }
        folded.append(line.substr(pos, chunk));
        pos += chunk;
        firstLine = false;
    }
    return folded;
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
            "{}\r\n"
            "DTSTAMP:{}\r\n"
            "DTSTART:{}\r\n"
            "DTEND:{}\r\n"
            "{}\r\n"
            "{}\r\n"
            "END:VEVENT\r\n",
            foldLine("UID:" + escapeText(ev.uid)),
            stampStr,
            formatUtcTimestamp(ev.slot.start),
            formatUtcTimestamp(ev.slot.end),
            foldLine("SUMMARY:" + escapeText(ev.summary)),
            foldLine("DESCRIPTION:" + escapeText(ev.description)));
    }

    out += "END:VCALENDAR\r\n";
    return out;
}

bool IcsExporter::saveToFile(
    const std::filesystem::path& filePath,
    std::span<const IcsEvent> events,
    TimePoint dtStamp) {
    if (filePath.empty()) {
        return false;
    }
    try {
        if (filePath.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(filePath.parent_path(), ec);
            if (ec) {
                return false;
            }
        }

        // Dùng std::ofstream(std::filesystem::path) ở chế độ binary để giữ nguyên CRLF (\r\n)
        // và hỗ trợ đầy đủ đường dẫn Unicode UTF-8 tiếng Việt trên Windows.
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }

        const std::string icsContent = toIcsString(events, dtStamp);
        out.write(icsContent.data(), static_cast<std::streamsize>(icsContent.size()));
        out.flush();
        if (!out.good()) {
            return false;
        }
        out.close();
        return !out.fail();
    } catch (const std::exception&) {
        return false;
    }
}

} // namespace edu_schedule

