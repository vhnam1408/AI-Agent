#pragma once
#include <nlohmann/json.hpp>
namespace edu_schedule {
struct StepEvent;
struct DeadlineExtraction;
nlohmann::json merge_fixed_events(const DeadlineExtraction&, const nlohmann::json&, nlohmann::json&);
// Cùng schema artifact cho --agent và --schedule, không đổi StepHook.
nlohmann::json step_event_to_json(const StepEvent& event);
int run_agent_application(int argc, char* argv[]);
int run_api_application(int argc, char* argv[]);
// R05: trích xuất, xác nhận và lập lịch bằng các module đã bàn giao.
int run_schedule_application(int argc, char* argv[]);
}
