#pragma once

#include "trajectory.h"
#include "../../benchmark/fixtures/bm05_oracle.h"

#include <fstream>
#include <limits>
#include <stdexcept>

namespace edu_schedule::bm05 {
using Json = nlohmann::json;

inline Json fixture(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read fixture: " + path.string());
    return Json::parse(input);
}

inline std::int64_t seconds(const Json& value) {
    if (!value.is_number_integer() ||
        (value.is_number_unsigned() && value.get<std::uint64_t>() > INT64_MAX))
        throw std::runtime_error("Expected integer UTC seconds in int64 range");
    return value.get<std::int64_t>();
}

inline std::int64_t duration(const Json& minutes) {
    auto n = seconds(minutes);
    if (n <= 0 || n > INT64_MAX / 60) throw std::runtime_error("Invalid planned_minutes");
    return n * 60;
}

inline std::string checkSchedule(const Json& proposal, const Json& expected) {
    if (proposal.at("schema_version").dump() != "1" || proposal.at("operation") != "preview" ||
        proposal.at("time_format") != "unix_seconds_utc" || proposal.at("display_timezone") != "UTC+07:00")
        return "Unexpected Solver schema, operation or time format";
    if (proposal.at("status") != "Scheduled" || !proposal.at("error").is_null() ||
        proposal.at("unscheduled_tasks") != Json::array())
        return "Expected Scheduled with no errors or unscheduled tasks";
    if (proposal.at("preview_only") != true || proposal.at("committed") != false ||
        proposal.at("requires_confirmation") != true)
        return "Invalid preview/confirmation flags";

    const auto& window = expected.at("planning_window");
    const auto& fixed = expected.at("fixed_events");
    const auto& schedule = proposal.at("proposed_schedule");
    // Canonical JSON comparison also distinguishes floating-point from integer timestamps.
    if (proposal.at("planning_window").dump() != window.dump()) return "Planning window changed";
    if (!fixed.is_array() || fixed.size() != 1 || schedule.at("fixed_events").dump() != fixed.dump())
        return "Fixed event changed or missing";

    const auto& deadlines = expected.at("deadline_utc_seconds");
    const auto& minutes = expected.at("planned_minutes");
    const auto& tasks = proposal.at("tasks");
    if (!tasks.is_array() || tasks.size() != 2) return "Expected two Solver tasks";
    std::unordered_set<std::string> ids;
    for (const auto& task : tasks) {
        const auto id = task.at("task_id").get<std::string>();
        if ((id != "A" && id != "B") || !ids.insert(id).second ||
            task.at("official_deadline_utc_seconds").dump() != deadlines.at(id).dump() ||
            task.at("remaining_minutes").dump() != minutes.at(id).dump())
            return "Solver task ID, duration or deadline changed";
    }
    const benchmark_oracle::BM05Expected limits{
        seconds(window.at("start_utc_seconds")), seconds(window.at("end_utc_seconds")),
        seconds(fixed.at(0).at("start_utc_seconds")), seconds(fixed.at(0).at("end_utc_seconds")),
        seconds(deadlines.at("A")), seconds(deadlines.at("B")),
        duration(minutes.at("A")), duration(minutes.at("B"))
    };
    const auto& rows = schedule.at("study_sessions");
    if (!rows.is_array()) return "study_sessions must be an array";
    std::vector<benchmark_oracle::OracleSession> sessions;
    for (const auto& row : rows) {
        if (!row.at("is_locked").is_boolean()) return "Invalid session lock flag";
        sessions.push_back({row.at("id").get<std::string>(), row.at("task_id").get<std::string>(),
                            seconds(row.at("start_utc_seconds")), seconds(row.at("end_utc_seconds")),
                            row.at("status") == "Planned"});
    }
    if (auto reason = benchmark_oracle::checkBM05(sessions, limits); !reason.empty()) return reason;
    return {};
}

inline std::string checkPreview(const Json& proposal, const Json& expected, const Step& checker) {
    if (auto why = checkSchedule(proposal, expected); !why.empty()) return why;
    const auto& schedule = proposal.at("proposed_schedule");
    if (!checker.checked_schedule) return "Missing checker-side schedule evidence";
    if (checker.checked_schedule->dump() != schedule.dump()) return "Checker used another schedule";
    // BM-05 has exactly 120 planned minutes in one day, hence a zero burnout score.
    if (checker.tool_result != "No schedule conflicts found. Burnout score: 0/100")
        return "Inconsistent checker verdict";
    return {};
}

inline std::string check(const Trajectory& trajectory, const std::filesystem::path& root) {
    const auto& steps = trajectory.getSteps();
    if (trajectory.getTaskId() != "BM-05" || !trajectory.getErrorMessage().empty())
        return "Wrong trajectory or recorded Agent error";
    if (steps.size() != 4) return "Expected three calls and one final answer";
    constexpr std::string_view names[]{"read_file", "schedule_solver", "conflict_checker"};
    for (int i = 0; i < 3; ++i) {
        const auto& s = steps[i];
        if (s.step_id != i + 1 || s.action_type != "tool_call" || s.tool_name != names[i] ||
            !s.tool_success || !s.error_message.empty() || !s.terminal_status.empty())
            return "Expected successful " + std::string(names[i]) + " at step " + std::to_string(i + 1);
    }
    const auto& last = steps.back();
    if (last.step_id != 4 || last.action_type != "final_answer" || last.terminal_status != "completed" ||
        !last.error_message.empty() || !last.tool_name.empty() || !last.tool_result.empty() ||
        last.tool_args != trajectory.getFinalAnswer())
        return "Missing or inconsistent completed final step";

    std::string_view stage = "expected fixture";
    try {
        const auto spec = fixture(root / "benchmark/fixtures/expected.json").at("cases").at("BM-05");
        const auto& expected = spec.at("expected");
        if (spec.at("input") != "tests/fixtures/core03/valid_request.json" ||
            expected.at("finish_before_start") != Json::array({Json::array({"A", "B"})}))
            return "Unexpected BM-05 fixture or dependency";
        stage = "read_file";
        if (Json::parse(steps[0].tool_args) != Json{{"path", "valid_request.json"}} ||
            Json::parse(steps[0].tool_result).dump() != fixture(root / "tests/fixtures/core03/valid_request.json").dump())
            return "Wrong read_file path or fixture content";
        stage = "tool arguments";
        const auto command = Json::parse(steps[1].tool_args);
        if (command != Json::object() && command != Json{{"operation", "preview"}})
            return "Expected Solver preview command";
        if (Json::parse(steps[2].tool_args) != Json::object()) return "Expected empty Checker arguments";
        stage = "Solver proposal";
        if (auto reason = checkPreview(Json::parse(steps[1].tool_result), expected, steps[2]);
            !reason.empty()) return reason;
        stage = "final answer";
        const Json report{{"status", "Scheduled"}, {"order", Json::array({"A", "B"})},
                          {"planned_minutes", expected.at("planned_minutes")},
                          {"conflicts", false}, {"committed", false}};
        if (Json::parse(trajectory.getFinalAnswer()).dump() != report.dump())
            return "Final answer contradicts the validated schedule";
        return {};
    } catch (const std::exception& e) {
        return std::string(stage) + ": " + e.what();
    }
}
} // namespace edu_schedule::bm05
