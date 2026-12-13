#pragma once
#include "agent/agent_cli.h"
#include "agent/deadline_extractor.h"
#include "tools/calculator_tool.h"
#include "tools/ics_exporter_tool.h"
#include "tools/memory_tool.h"
#include <sqlite3.h>
#include <algorithm>
#include <fstream>
#include <random>

namespace edu_schedule::r15 {
using Json = nlohmann::json;
namespace fs = std::filesystem;

inline std::string read(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Missing " + path.string());
    return {std::istreambuf_iterator<char>(file), {}};
}

inline void seed(const fs::path& db, const fs::path& sql) {
    sqlite3* handle = nullptr;
    int rc = sqlite3_open_v2(db.string().c_str(), &handle, SQLITE_OPEN_READWRITE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard(handle, sqlite3_close);
    if (rc != SQLITE_OK || sqlite3_exec(handle, read(sql).c_str(), nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error("BM-07 seed failed");
}

// R05 first asks for the interval. Replay the fixture user's answer only for the
// matching image and submission, on this exact extraction (never a second inference).
inline Json vision(LLMClient& client, const fs::path& fixtures, Json& evidence) {
    auto input = Json::parse(read(fixtures / "bm08_request.json"));
    auto path = fixtures / "bm08_timetable.png";
    if (input.at("image") != path.filename().string() || input.at("source_id") != "BM-08")
        throw std::runtime_error("Wrong image source");
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : read(path)) hash = (hash ^ c) * 1099511628211ULL;
    if (hash != 14840112420976919638ULL) throw std::runtime_error("Timetable changed; review required");
    auto image = LLMClient::load_image_as_base64(path);
    if (!image || image->empty()) throw std::runtime_error("Missing timetable");
    ExtractionRequest req{{"BM-08", input.at("text"), {*image}}, 2026};
    // Keep instructions out of SOURCE_TEXT: it is also the grounding reference.
    constexpr auto layout = R"(Read BOTH the attached timetable and SOURCE_TEXT independently.
For this dated table, each visible lesson row is kind=class even without a recurring weekday.
Transcribe its Date, Start, End, Course and Room in row order into evidence, separated by spaces.
For a lesson, date_text is the exact Date and Start substring. Keep End in evidence for interval
confirmation. Use Course as course and Room as location.
For each explicit hand-in in SOURCE_TEXT, emit a separate kind=submission with the full text line
as evidence. Never merge records by course or date. Return all supported items in one items array.
Do not invent a missing row, field or hand-in.)";
    evidence = {{"image", input.at("image")}, {"image_fingerprint", hash}};
    auto snapshot = DeadlineExtractor(client).extract(req, layout);
    if (!snapshot) {
        evidence["extraction_error"] = deadline_extraction_error_to_json(snapshot.error()).at("error");
        throw std::runtime_error("Vision: " + snapshot.error().message);
    }
    auto validated = deadline_extraction_to_json(*snapshot);
    evidence["extraction"] = {{"items", std::move(validated.at("items"))}};
    evidence["response_metadata"] = validated.at("response_metadata");
    evidence["vision_tokens"] = snapshot->response_metadata.value().total_tokens;
    auto& schedule = input.at("current_schedule");
    auto questions = merge_fixed_events(*snapshot, input, schedule);
    evidence["questions"] = questions;
    const auto count = [&](ExtractedEventKind kind) {
        return std::count_if(snapshot->items.begin(), snapshot->items.end(),
                             [kind](const auto& item) { return item.kind == kind; });
    };
    const auto classes = count(ExtractedEventKind::Class);
    const auto submissions = count(ExtractedEventKind::Submission);
    if (snapshot->items.size() != 2 || classes != 1 || submissions != 1)
        throw std::runtime_error("Vision: expected one class and one submission, got items=" +
            std::to_string(snapshot->items.size()) + ", class=" + std::to_string(classes) +
            ", submission=" + std::to_string(submissions));
    if (questions.size() != 1)
        throw std::runtime_error("Vision: expected one fixed-event question, got " + std::to_string(questions.size()));
    if (questions.at(0).at("status") != "needs_confirmation")
        throw std::runtime_error("Vision: expected needs_confirmation, got " + questions.at(0).at("status").dump());
    const auto ci = questions.at(0).at("item_index").get<size_t>();
    const auto ti = 1 - ci;
    const auto& lesson = snapshot->items.at(ci);
    const auto& task = snapshot->items.at(ti);
    if (lesson.kind != ExtractedEventKind::Class || lesson.course != "OOP" ||
        lesson.location != "E203" || task.kind != ExtractedEventKind::Submission ||
        task.validity != ExtractionValidity::Valid || !task.deadline || task.course != "OOP" ||
        task.title != "Report" || req.source.text.find(task.evidence) == std::string::npos)
        throw std::runtime_error("Unresolved class or submission");
    if (!lesson.date_text || !lesson.evidence.contains(*lesson.date_text) ||
        !lesson.date_text->contains("10/12/2026") || !lesson.date_text->contains("08:00") ||
        (lesson.title && !lesson.evidence.contains(*lesson.title)))
        throw std::runtime_error("Class fields contradict the timetable");
    for (auto field : {"10/12/2026","08:00","09:00","OOP","E203"})
        if (!lesson.evidence.contains(field)) throw std::runtime_error("Incomplete class evidence");
    if (lesson.evidence.find("08:00") >= lesson.evidence.find("09:00"))
        throw std::runtime_error("Reversed class interval");
    auto answer = input.at("confirmation_reply");
    const auto& event = answer.at("fixed_event_details").at(0);
    if (event.at("explicit_confirmation") != true || event.at("evidence_verified") != true ||
        event.at("start_utc_seconds") != 1796864400 || event.at("end_utc_seconds") != 1796868000)
        throw std::runtime_error("Confirmation does not match the image");
    auto& detail = answer.at("task_details").at(0);
    detail["item_index"] = ti;
    answer.at("fixed_event_details").at(0)["item_index"] = ci;
    if (!merge_fixed_events(*snapshot, answer, schedule).empty())
        throw std::runtime_error("Unconfirmed interval");
    evidence["resume"] = answer;
    input["display_timezone"] = "UTC+07:00";
    input["time_format"] = "unix_seconds_utc";
    auto deadline = std::chrono::duration_cast<std::chrono::seconds>(task.deadline->time_since_epoch()).count();
    input["tasks"] = Json::array({Json{{"task_id",detail.at("id")},{"title",*task.title},
        {"course_id",*task.course},{"dependencies",Json::array()},{"status","Todo"},{"priority","Mid"},
        {"estimated_minutes",detail.at("estimated_minutes")},{"remaining_minutes",detail.at("estimated_minutes")},
        {"official_deadline_utc_seconds",deadline}}});
    return input;
}
} // namespace edu_schedule::r15
