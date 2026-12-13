// Separate process: only seed the DB or verify the CLI output. No domain tool calls.
#include "harness/r15_evaluation.h"
#include "models/sqlite_task_repository.h"
#include <iostream>
#include <map>

using namespace edu_schedule;
using r15::Json;
using r15::require;

int main(int argc, char** argv) try {
    require(argc == 3 || argc == 4, "Usage: r19_fixture seed|verify REPO_ROOT [CASE]");
    const std::filesystem::path root(argv[2]);
    const auto cases = bm05::fixture(root / "benchmark/fixtures/expected.json").at("cases");
    const std::string id = argc == 4 ? argv[3] : "R19-01";
    const auto& spec = cases.at(id);
    const auto input = bm05::fixture(root / spec.at("input").get<std::string>());
    const bool seed = std::string_view(argv[1]) == "seed";
    require(seed || std::string_view(argv[1]) == "verify", "Unknown mode");
    require(std::filesystem::exists("tasks.db") != seed, "Expected fresh seed or existing DB");
    SqliteTaskRepository repo("tasks.db");
    const std::map<std::string, Priority> priorities{
        {"High", Priority::High}, {"Mid", Priority::Mid}, {"Low", Priority::Low}};
    for (const auto& row : input.at("tasks")) {
        require(row.at("status") == "Todo", "Unexpected task status");
        const auto& utc = row.at("official_deadline_utc_seconds");
        std::optional<TimePoint> deadline;
        if (!utc.is_null()) deadline = TimePoint{std::chrono::seconds{bm05::seconds(utc)}};
        const Task t{row.at("task_id"), row.at("title"), row.at("course_id"), deadline,
            row.at("estimated_minutes"), row.at("remaining_minutes"),
            priorities.at(row.at("priority").get<std::string>()), TaskStatus::Todo,
            row.at("dependencies").get<std::vector<std::string>>()};
        if (seed) require(repo.add(t), "Cannot seed task");
        auto saved = repo.findById(t.id);
        require(saved && saved->id == t.id && saved->title == t.title && saved->courseId == t.courseId &&
                saved->deadline == t.deadline && saved->dependencies == t.dependencies &&
                saved->estimatedMinutes == t.estimatedMinutes && saved->remainingMinutes == t.remainingMinutes &&
                saved->priority == t.priority && saved->status == t.status, "SQLite task differs from fixture");
    }
    require(repo.count() == input.at("tasks").size(), "Wrong SQLite count");
    if (seed || id != "R19-01") return 0; // Other preview outcomes are verified by cli_test.py.

    const auto output = bm05::fixture("result.json");
    const auto& steps = output.at("events");
    const auto proposal = Json::parse(steps.at(0).at("tool_result").at("message").get<std::string>());
    Step checker;
    checker.checked_schedule = steps.at(1).at("checked_schedule");
    checker.tool_result = steps.at(1).at("tool_result").at("message").get<std::string>();
    auto expected = [&](const char* key) -> const Json& {
        auto ref = spec.at(key).get<std::string>();
        require(ref.ends_with(".expected"), "Invalid expected reference");
        return cases.at(ref.substr(0, ref.size()-9)).at("expected");
    };
    auto why = bm05::checkPreview(proposal, expected("expected_ref"), checker);
    if (!why.empty()) throw std::runtime_error(why);
    const auto& cal = expected("calendar_ref");
    const auto& proof = steps.at(2).at("evidence");
    const auto path = cal.at("artifact").get<std::string>();
    std::ifstream file(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(file), {}};
    require(!bytes.empty() && proof.at("path") == path && proof.at("ics") == bytes, "ICS evidence mismatch");
    const auto& rows = proposal.at("proposed_schedule").at("study_sessions");
    r15::calendar(bytes, rows, cal.at("summary_by_task"));
    for (const auto& s : rows)
        require(bytes.contains("\r\nUID:" + s.at("id").get<std::string>() + "@eduschedule.agent\r\n"),
                "Missing session UID");
    std::cout << "SQLite unchanged, checked preview, " << rows.size() << " VEVENT(s) verified\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
