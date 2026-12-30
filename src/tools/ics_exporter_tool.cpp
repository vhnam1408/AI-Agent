#include "ics_exporter_tool.h"

#include "../harness/trajectory.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace edu_schedule {

namespace {

std::string pathToUtf8(const std::filesystem::path& path) {
    const auto u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string formatUtcOffsetLabel(std::chrono::minutes offset) {
    const long long totalMinutes = offset.count();
    const char sign = totalMinutes < 0 ? '-' : '+';
    const long long absMinutes = totalMinutes < 0 ? -totalMinutes : totalMinutes;
    const long long hrs = absMinutes / 60;
    const long long mins = absMinutes % 60;
    return std::format("UTC{}{:02d}:{:02d}", sign, hrs, mins);
}

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\n\r");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t\n\r");
    return std::string(s.substr(first, last - first + 1));
}

bool parseInt(std::string_view slice, int& out) noexcept {
    const auto [ptr, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), out);
    return ec == std::errc{} && ptr == slice.data() + slice.size();
}

// Hỗ trợ cả chuẩn ISO-8601 ("2026-11-09T01:00:00Z") và RFC 5545 ("20261109T010000Z").
// Bắt buộc có hậu tố 'Z'/'z' (UTC tường minh) và giây nằm trong [0, 59].
std::optional<TimePoint> parseUtcTime(std::string_view raw) noexcept {
    std::string_view s = raw;
    if (s.empty() || (s.back() != 'Z' && s.back() != 'z')) {
        return std::nullopt;
    }
    s.remove_suffix(1);

    int y = 0, mo = 0, d = 0, h = 0, mi = 0, sec = 0;
    if (s.size() == 15 && s[8] == 'T') {
        if (!parseInt(s.substr(0, 4), y) || !parseInt(s.substr(4, 2), mo) ||
            !parseInt(s.substr(6, 2), d) || !parseInt(s.substr(9, 2), h) ||
            !parseInt(s.substr(11, 2), mi) || !parseInt(s.substr(13, 2), sec)) {
            return std::nullopt;
        }
    } else if (s.size() == 19 && s[4] == '-' && s[7] == '-' &&
               (s[10] == 'T' || s[10] == ' ') && s[13] == ':' && s[16] == ':') {
        if (!parseInt(s.substr(0, 4), y) || !parseInt(s.substr(5, 2), mo) ||
            !parseInt(s.substr(8, 2), d) || !parseInt(s.substr(11, 2), h) ||
            !parseInt(s.substr(14, 2), mi) || !parseInt(s.substr(17, 2), sec)) {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }

    const std::chrono::year_month_day ymd{
        std::chrono::year{y},
        std::chrono::month{static_cast<unsigned>(mo)},
        std::chrono::day{static_cast<unsigned>(d)}
    };
    if (!ymd.ok() || h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 || sec >= 60) {
        return std::nullopt;
    }

    return std::chrono::sys_days{ymd}
         + std::chrono::hours{h}
         + std::chrono::minutes{mi}
         + std::chrono::seconds{sec};
}

void appendUniqueLink(std::vector<std::string>& links, std::string_view rawUrl) {
    const std::string url = trim(rawUrl);
    if (url.empty()) return;
    if (std::find(links.begin(), links.end(), url) == links.end()) {
        links.push_back(url);
    }
}

// Bóc các dòng "URL: https://..." từ kết quả trả về của WebSearchTool
void extractLinksFromSearchOutput(std::string_view text, std::vector<std::string>& links) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t endLine = text.find('\n', pos);
        const std::string_view line = (endLine == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, endLine - pos);

        const std::string trimmedLine = trim(line);
        if (trimmedLine.starts_with("URL:")) {
            appendUniqueLink(links, std::string_view(trimmedLine).substr(4));
        }
        if (endLine == std::string_view::npos) break;
        pos = endLine + 1;
    }
}

void appendReferenceLinks(std::string& description, const std::vector<std::string>& links) {
    if (links.empty()) return;
    if (!description.empty()) description += "\n\n";
    description += "Tài liệu tham khảo:";
    for (const auto& link : links) {
        description += "\n- " + link;
    }
}

void collectLinksFromJson(const nlohmann::json& item, ITool* webSearchTool,
                          std::vector<std::string>& links) {
    if (item.contains("url") && item["url"].is_string()) {
        appendUniqueLink(links, item["url"].get<std::string>());
    }
    if (item.contains("links") && item["links"].is_array()) {
        for (const auto& linkItem : item["links"]) {
            if (linkItem.is_string()) {
                appendUniqueLink(links, linkItem.get<std::string>());
            }
        }
    }
    const std::string searchQuery = trim(item.value("search_query", ""));
    if (!searchQuery.empty() && webSearchTool != nullptr) {
        const ToolResult searchRes = webSearchTool->execute(searchQuery);
        if (searchRes.success) {
            extractLinksFromSearchOutput(searchRes.message, links);
        }
    }
}

// Kiểm tra đường dẫn đầu ra trước khi ghi để trả nguyên nhân rõ ràng.
std::optional<std::string> validateOutputTarget(const std::filesystem::path& outPath) {
    if (outPath.empty()) {
        return "Error: Output path for .ics file cannot be empty.";
    }
    std::error_code ec;
    if (std::filesystem::is_directory(outPath, ec)) {
        return "Error: Output path is a directory, not a file: " + pathToUtf8(outPath);
    }
    if (outPath.has_parent_path()) {
        const auto parent = outPath.parent_path();
        if (std::filesystem::exists(parent, ec) && !std::filesystem::is_directory(parent, ec)) {
            return "Error: Parent path is not a directory: " + pathToUtf8(parent);
        }
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return "Error: Cannot create parent directory '" + pathToUtf8(parent) + "': " + ec.message();
        }
    }
    return std::nullopt;
}

} // namespace

ICSExporterTool::ICSExporterTool(
    std::filesystem::path defaultOutputPath,
    std::shared_ptr<ITool> webSearchTool,
    std::shared_ptr<const ScheduleProposalStore> proposalStore,
    std::shared_ptr<const ITaskRepository> taskRepository,
    std::chrono::minutes displayUtcOffset
) : defaultOutputPath_(std::move(defaultOutputPath)),
    webSearchTool_(std::move(webSearchTool)),
    proposalStore_(std::move(proposalStore)),
    taskRepository_(std::move(taskRepository)),
    displayUtcOffset_(displayUtcOffset) {}

std::string_view ICSExporterTool::name() const noexcept {
    return "ics_exporter";
}

std::string_view ICSExporterTool::description() const noexcept {
    return "Export study schedule to an RFC 5545 .ics calendar file. "
           "Input JSON: {\"output_path\":\"...\",\"source\":\"proposal\",\"scope\":\"all|fixed_events|study_sessions\",\"search_query\":\"...\"} "
           "or {\"output_path\":\"...\",\"events\":[{\"summary\":\"...\",\"start_utc\":\"...\",\"end_utc\":\"...\"}]}.";
}

ToolResult ICSExporterTool::execute(std::string_view input) {
    const std::string trimmed = trim(input);
    if (trimmed.empty()) {
        return {false, "Error: Input JSON cannot be empty."};
    }

    const auto payload = nlohmann::json::parse(trimmed, nullptr, false);
    if (payload.is_discarded() || !payload.is_object()) {
        return {false, "Error: Invalid JSON payload for ics_exporter."};
    }

    std::filesystem::path outPath = defaultOutputPath_;
    const std::string customPath = trim(payload.value("output_path", ""));
    if (!customPath.empty()) {
        if (customPath.find("..") != std::string::npos) {
            return {false, "Error: Path traversal ('..') is not allowed in output_path."};
        }
        const std::filesystem::path requested(
            std::u8string_view(reinterpret_cast<const char8_t*>(customPath.data()), customPath.size()));
        const std::filesystem::path workspaceRoot = defaultOutputPath_.has_parent_path()
            ? defaultOutputPath_.parent_path()
            : std::filesystem::current_path();
        const std::filesystem::path resolved = requested.is_absolute()
            ? requested
            : (workspaceRoot / requested);

        std::error_code ec;
        const auto canonRoot = std::filesystem::weakly_canonical(workspaceRoot, ec);
        const auto canonTarget = std::filesystem::weakly_canonical(resolved, ec);
        if (ec || canonRoot.empty() || canonTarget.empty()) {
            return {false, "Error: Could not validate output_path against workspace."};
        }
        const auto rel = canonTarget.lexically_relative(canonRoot);
        if (rel.empty() || rel.is_absolute() || *rel.begin() == std::filesystem::path("..")) {
            return {false, "Error: ICS output_path must remain inside workspace."};
        }
        outPath = resolved;
    }

    const std::string source = trim(payload.value("source", ""));
    const bool useProposal = (source == "proposal") || (!payload.contains("events") && proposalStore_ != nullptr);

    std::vector<IcsEvent> events;

    if (useProposal) {
        if (proposalStore_ == nullptr || !proposalStore_->latestProposal.has_value()) {
            return {false, "Error: No schedule proposal available to export."};
        }
        const SchedulingResult& proposal = *proposalStore_->latestProposal;
        if (proposal.status == SchedulingStatus::Infeasible
            || proposal.status == SchedulingStatus::NeedsConfirmation) {
            return {false, "Error: Cannot export an infeasible or unconfirmed schedule proposal."};
        }

        std::chrono::minutes effectiveUtcOffset = displayUtcOffset_;
        if (payload.contains("utc_offset_minutes") && payload["utc_offset_minutes"].is_number_integer()) {
            const int offsetMin = payload["utc_offset_minutes"].get<int>();
            if (offsetMin >= -720 && offsetMin <= 840) {
                effectiveUtcOffset = std::chrono::minutes{offsetMin};
            }
        }
        const std::string tzLabel = formatUtcOffsetLabel(effectiveUtcOffset);

        std::vector<std::string> sharedLinks;
        collectLinksFromJson(payload, webSearchTool_.get(), sharedLinks);

        const std::string scope = trim(payload.value("scope", "study_sessions"));
        if (scope != "all" && scope != "confirmed" && scope != "fixed_events" && scope != "study_sessions") {
            return {false, "Error: Invalid scope. Expected one of: all, fixed_events, study_sessions."};
        }
        const bool includeFixed = (scope == "all" || scope == "confirmed" || scope == "fixed_events");
        const bool includeStudy = (scope == "all" || scope == "confirmed" || scope == "study_sessions");

        if (includeFixed) {
            std::size_t feIndex = 0;
            for (const FixedEvent& fe : proposal.proposedSchedule.fixedEvents) {
                if (!fe.time.isValid()) continue;
                ++feIndex;
                const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(
                    fe.time.end - fe.time.start).count();
                std::string fullDesc = "Lich co dinh: " + fe.title
                    + "\nThoi luong: " + std::to_string(minutes) + " phut (" + tzLabel + ")";
                appendReferenceLinks(fullDesc, sharedLinks);
                std::string uid = fe.id.empty()
                    ? ("fixed-" + std::to_string(feIndex) + "@eduschedule.agent")
                    : ("fixed-" + fe.id + "@eduschedule.agent");
                events.push_back(IcsEvent{
                    std::move(uid),
                    "[Lich co dinh] " + fe.title,
                    std::move(fullDesc),
                    fe.time
                });
            }
        }

        if (includeStudy) {
            std::size_t index = 0;
            for (const StudySession& session : proposal.proposedSchedule.studySessions) {
                const bool exportable = (scope == "all" || scope == "confirmed")
                    ? (session.status == SessionStatus::Planned || session.status == SessionStatus::Completed)
                    : (session.status == SessionStatus::Planned);
                if (!exportable || !session.time.isValid()) {
                    continue;
                }
                ++index;

                std::string summary = session.taskId;
                std::string fullDesc = "Task ID: " + session.taskId;
                if (taskRepository_ != nullptr) {
                    if (const auto taskOpt = taskRepository_->findById(session.taskId); taskOpt.has_value()) {
                        summary = taskOpt->courseId.empty()
                            ? taskOpt->title
                            : ("[" + taskOpt->courseId + "] " + taskOpt->title);
                        fullDesc = "Task: " + taskOpt->title + " (" + taskOpt->id + ")";
                        if (!taskOpt->courseId.empty()) {
                            fullDesc += "\nMon hoc: " + taskOpt->courseId;
                        }
                    }
                }
                const auto minutes = std::chrono::duration_cast<std::chrono::minutes>(
                    session.time.end - session.time.start).count();
                fullDesc += "\nThoi luong: " + std::to_string(minutes) + " phut";
                if (session.isLocked) fullDesc += "\nTrang thai: Da khoa (Locked)";
                appendReferenceLinks(fullDesc, sharedLinks);

                std::string uid = session.id.empty()
                    ? ("session-" + std::to_string(index) + "@eduschedule.agent")
                    : (session.id + "@eduschedule.agent");

                events.push_back(IcsEvent{
                    std::move(uid),
                    std::move(summary),
                    std::move(fullDesc),
                    session.time
                });
            }
        }

        if (events.empty()) {
            return {false, "Error: Schedule proposal contains no valid events for requested scope '" + scope + "'."};
        }
    } else {
        if (!payload.contains("events") || !payload["events"].is_array() || payload["events"].empty()) {
            return {false, "Error: Field 'events' must be a non-empty array."};
        }

        events.reserve(payload["events"].size());
        std::size_t index = 0;
        for (const auto& item : payload["events"]) {
            ++index;
            if (!item.is_object()) {
                return {false, "Error: Each element in 'events' must be a JSON object."};
            }

            const std::string summary = trim(item.value("summary", ""));
            if (summary.empty()) {
                return {false, "Error: Event summary cannot be empty."};
            }

            const auto startOpt = parseUtcTime(trim(item.value("start_utc", "")));
            const auto endOpt = parseUtcTime(trim(item.value("end_utc", "")));
            if (!startOpt.has_value() || !endOpt.has_value()) {
                return {false, "Error: Invalid start_utc or end_utc timestamp format."};
            }

            const TimeSlot slot{*startOpt, *endOpt};
            if (!slot.isValid()) {
                return {false, "Error: Event TimeSlot is invalid (start_utc must be before end_utc)."};
            }

            std::vector<std::string> links;
            collectLinksFromJson(item, webSearchTool_.get(), links);

            std::string fullDesc = trim(item.value("description", ""));
            appendReferenceLinks(fullDesc, links);

            std::string uid = trim(item.value("uid", ""));
            if (uid.empty()) {
                uid = "session-" + std::to_string(index) + "@eduschedule.agent";
            }

            events.push_back(IcsEvent{
                std::move(uid),
                summary,
                std::move(fullDesc),
                slot
            });
        }
    }

    if (const auto pathErr = validateOutputTarget(outPath); pathErr.has_value()) {
        return {false, *pathErr};
    }

    if (!IcsExporter::saveToFile(outPath, events)) {
        return {false, "Error: Failed to write .ics calendar file to " + pathToUtf8(outPath)};
    }

    std::ostringstream msg;
    msg << "Exported " << events.size() << " event(s) to " << pathToUtf8(outPath);
    return {true, msg.str()};
}

} // namespace edu_schedule
