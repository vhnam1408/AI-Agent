#pragma once
#include "bm05_evaluation.h"
#include <chrono>
#include <array>
#include <cctype>
#include <format>
#include <set>
#include <sstream>

namespace edu_schedule::r15 {
using Json = nlohmann::json;
inline void require(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

inline std::string utc(const Json& value) {
    return std::format("{:%Y%m%dT%H%M%SZ}",
        std::chrono::sys_seconds{std::chrono::seconds{bm05::seconds(value)}});
}

// Parse the exporter's UTC subset independently. Event order and DTSTAMP are immaterial.
inline void calendar(const std::string& bytes, const Json& sessions, const Json& summaries) {
    std::multiset<std::array<std::string,3>> wanted;
    for (const auto& s : sessions)
        wanted.insert({summaries.at(s.at("task_id").get<std::string>()).get<std::string>(),
            utc(s.at("start_utc_seconds")), utc(s.at("end_utc_seconds"))});
    std::istringstream input(bytes);
    std::string line;
    std::set<std::string> uids;
    Json fields = Json::object();
    bool event = false, ended = false;
    require(bytes.starts_with("BEGIN:VCALENDAR\r\nVERSION:2.0\r\n") &&
            bytes.ends_with("END:VCALENDAR\r\n"), "Invalid VCALENDAR");
    std::getline(input,line);
    while (std::getline(input,line)) {
        require(!ended && line.find('\r') == line.size()-1 && !line.empty(), "Invalid ICS CRLF");
        line.pop_back();
        if (line == "BEGIN:VEVENT") {
            require(!event, "Nested VEVENT");
            event = true;
            fields.clear();
        } else if (line == "END:VEVENT") {
            require(event && fields.contains("DTSTAMP"), "Incomplete VEVENT");
            auto uid = fields.at("UID").get<std::string>();
            require(uid.find_first_not_of(" \t") != std::string::npos && uids.insert(uid).second,"Invalid UID");
            auto it = wanted.find({fields.at("SUMMARY"),fields.at("DTSTART"),fields.at("DTEND")});
            require(it != wanted.end(),"Unexpected VEVENT or UTC times");
            wanted.erase(it);
            event = false;
        } else if (line == "END:VCALENDAR") {
            require(!event, "Unclosed VEVENT");
            ended = true;
        } else if (event) {
            auto split = line.find(':');
            auto name = line.substr(0,split);
            require(split != std::string::npos && !fields.contains(name) &&
                (name=="UID" || name=="DTSTAMP" || name=="SUMMARY" || name=="DESCRIPTION" ||
                 name=="DTSTART" || name=="DTEND"),"Invalid VEVENT property");
            fields[name] = line.substr(split+1);
        } else {
            require(line=="VERSION:2.0" || line.starts_with("PRODID:") || line=="CALSCALE:GREGORIAN",
                    "Unexpected calendar field");
        }
    }
    require(ended && !uids.empty() && wanted.empty(),"Missing VEVENT");
}

inline void memory(const std::vector<Step>& steps, const Json& e, const Json& report) {
    auto args = Json::parse(steps[0].tool_args);
    auto result = Json::parse(steps[0].tool_result);
    require(args == Json{{"query","CS202-UML"},{"limit",1}} && result.at("query")=="CS202-UML" &&
            result.at("count")==1 && result.at("results").is_array() && result.at("results").size()==1,
            "Expected latest CS202-UML search");
    const auto& row = result.at("results").at(0);
    const auto estimated = e.at("estimated_minutes").dump(), actual = e.at("actual_minutes").dump();
    require(row.at("memory_id")==e.at("memory_id") && row.at("source_id")=="CS202-UML" &&
            row.at("source_type")=="course" && row.at("created_at_utc")=="2026-12-02T03:00:00Z" &&
            row.at("content")=="CS202-UML estimated_minutes="+estimated+" actual_minutes="+actual,
            "Wrong history record");
    auto calc = [&](const Step& s, const std::string& expression, const Json& value) {
        auto arg = Json::parse(s.tool_args);
        auto text = arg.at("expression").get<std::string>();
        std::erase_if(text, [](unsigned char c){return std::isspace(c);});
        require(arg.size()==1 && text==expression && s.tool_result==value.dump() &&
                s.evidence && s.evidence->at("unchanged")==true, "Wrong calculation or modified history");
    };
    calc(steps[1],"compensation_factor("+estimated+","+actual+")",e.at("compensation_factor"));
    calc(steps[2],"adjusted_minutes("+e.at("base_minutes").dump()+","+steps[1].tool_result+")",e.at("adjusted_minutes"));
    require(report.dump()==Json{{"memory_id",e.at("memory_id")},{"compensation_factor",e.at("compensation_factor")},
        {"adjusted_minutes",e.at("adjusted_minutes")}}.dump(),"Incorrect duration report");
}

inline void timetable(const Json& proof, const Json& spec, const Json& input) {
    require(proof.at("image")==input.at("image") && proof.at("image_fingerprint").dump()=="14840112420976919638",
            "Wrong timetable");
    const auto& items = proof.at("extraction").at("items");
    const auto& q = proof.at("questions").at(0);
    auto ci = bm05::seconds(q.at("item_index"));
    require(items.is_array() && items.size()==2 && (ci==0 || ci==1) &&
        proof.at("questions").size()==1 && q.at("kind")=="class" && q.at("status")=="needs_confirmation" &&
        q.at("source_id")=="BM-08" && !q.at("question").get<std::string>().empty(),"Missing pending confirmation");
    const auto& c = items.at(ci);
    const auto& t = items.at(1-ci);
    auto quote = t.at("evidence").get<std::string>();
    require(c.at("kind")=="class" && c.at("course")=="OOP" && c.at("location")=="E203" &&
            t.at("kind")=="submission" && t.at("course")=="OOP" && t.at("title")=="Report" &&
            input.at("text").get<std::string>().contains(quote) && quote.contains("Submit") &&
            quote.contains("10/12/2026") && quote.contains("17:00"), "Wrong extraction");
    for (auto field : {"10/12/2026","08:00","09:00","OOP","E203"})
        require(c.at("evidence").get<std::string>().contains(field),"Wrong image evidence");
    const auto line = c.at("evidence").get<std::string>();
    require(line.find("08:00") < line.find("09:00"), "Reversed class interval");
    auto resume = spec.at("resume_fields_without_item_index");
    resume.at("task_details").at(0)["item_index"] = 1-ci;
    resume.at("fixed_event_details").at(0)["item_index"] = ci;
    require(proof.at("resume").dump()==resume.dump(),"Wrong confirmation snapshot");
}

inline void study(const Json& p, const Json& e, const Json& input, const Step& checker) {
    const auto& schedule = p.at("proposed_schedule");
    auto minutes = e.at("planned_minutes").at("T1");
    auto deadline = e.at("deadline_utc_seconds").at("T1");
    Json window{{"start_utc_seconds",input.at("now_utc_seconds")},{"end_utc_seconds",input.at("planning_end_utc_seconds")}};
    Json task{{"task_id","T1"},{"remaining_minutes",minutes},{"official_deadline_utc_seconds",deadline}};
    require(p.at("schema_version").dump()=="1" && p.at("operation")=="preview" &&
        p.at("time_format")=="unix_seconds_utc" && p.at("display_timezone")=="UTC+07:00" &&
        p.at("status")=="Scheduled" && p.at("error").is_null() && p.at("unscheduled_tasks")==Json::array() &&
        p.at("preview_only")==true && p.at("committed")==false && p.at("requires_confirmation")==true &&
        p.at("tasks").dump()==Json::array({task}).dump() && p.at("planning_window").dump()==window.dump() &&
        schedule.at("fixed_events").dump()==e.at("fixed_events").dump(),"Invalid BM-08 proposal");
    const auto& rows = schedule.at("study_sessions");
    require(rows.is_array(),"Expected sessions");
    std::set<std::string> ids{"F1"};
    std::int64_t total=0, last=bm05::seconds(e.at("fixed_events").at(0).at("end_utc_seconds"));
    std::vector<std::pair<std::int64_t,std::int64_t>> slots;
    for (const auto& row : rows) {
        auto id = row.at("id").get<std::string>();
        require(!id.empty() && ids.insert(id).second && row.at("task_id")=="T1" &&
                row.at("status")=="Planned" && row.at("is_locked")==false,"Invalid session");
        slots.emplace_back(bm05::seconds(row.at("start_utc_seconds")),bm05::seconds(row.at("end_utc_seconds")));
    }
    std::ranges::sort(slots);
    for (auto [start,end] : slots) {
        require(start>=last && start>=bm05::seconds(input.at("now_utc_seconds")) && end>start &&
                end<=bm05::seconds(input.at("planning_end_utc_seconds")) && end<=bm05::seconds(deadline),
                "Busy, overlapping or late session");
        total += end-start;
        last=end;
    }
    require(total==bm05::duration(minutes),"Wrong total study time");
    require(Json::parse(checker.tool_args)==Json::object() && checker.checked_schedule &&
            checker.checked_schedule->dump()==schedule.dump() &&
            checker.tool_result=="No schedule conflicts found. Burnout score: 25/100","Wrong Checker evidence");
}

inline void check(const Trajectory& trace, const std::string& id, const std::filesystem::path& root) {
    auto cases = bm05::fixture(root/"benchmark/fixtures/expected.json").at("cases");
    const auto& spec = cases.at(id);
    const auto& e = spec.at("expected");
    const auto& calls = spec.at("calls");
    const auto& s = trace.getSteps();
    require(trace.getTaskId()==id && trace.getErrorMessage().empty() && s.size()==calls.size()+1,
            "Wrong trajectory or step count");
    for (size_t i=0;i<calls.size();++i)
        require(s[i].step_id==int(i+1) && s[i].action_type=="tool_call" && s[i].tool_name==calls.at(i).get<std::string>() &&
            s[i].tool_success && s[i].error_message.empty() && s[i].terminal_status.empty(),"Missing, failed or unordered tool");
    const auto& last=s.back();
    require(last.step_id==int(s.size()) && last.action_type=="final_answer" && last.terminal_status=="completed" &&
        last.error_message.empty() && last.tool_name.empty() && last.tool_result.empty() &&
        last.tool_args==trace.getFinalAnswer(),"Incomplete final step");
    auto report=Json::parse(last.tool_args);
    if (id=="BM-07") return memory(s,e,report);
    auto args=Json::parse(s[0].tool_args);
    require(args==Json::object() || args==Json{{"operation","preview"}},"Not preview");
    auto p=Json::parse(s[0].tool_result);
    if (id=="BM-06") {
        auto limits=cases.at("BM-05").at("expected");
        limits["planned_minutes"]=e.at("planned_minutes");
        auto why=bm05::checkSchedule(p,limits);
        if (!why.empty()) throw std::runtime_error(why);
        const auto& rows=p.at("proposed_schedule").at("study_sessions");
        require(Json::parse(s[1].tool_args)==Json{{"source","proposal"},{"output_path",e.at("artifact")}} &&
            s[1].evidence && s[1].tool_result.starts_with("Exported "+std::to_string(rows.size())+" event(s) to ") &&
            s[1].tool_result.ends_with("study.ics"),"Missing proposal export");
        calendar(s[1].evidence->at("ics").get<std::string>(), rows, e.at("summary_by_task"));
        require(report.dump()==Json{{"file",e.at("artifact")},{"events",rows.size()}}.dump(),"Wrong ICS report");
    } else {
        auto input=bm05::fixture(root/spec.at("input").get<std::string>());
        require(s[0].evidence.has_value(),"Missing Vision evidence");
        timetable(*s[0].evidence,spec,input);
        study(p,e,input,s[1]);
        require(report.dump()==Json{{"busy","08:00-09:00"},{"planned_minutes",e.at("planned_minutes").at("T1")},
            {"conflicts",false},{"committed",false}}.dump(),"Wrong timetable report");
    }
}
} // namespace edu_schedule::r15
