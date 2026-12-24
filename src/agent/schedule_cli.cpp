#include "agent/agent_cli.h"
#include "repo_path.h"
#include "agent/agent_loop.h"
#include "agent/deadline_confirmation.h"
#include "agent/SkillLoader.h"
#include "agent/ToolRegistry.h"
#include "client/ollama_client.h"
#include "models/TaskRepository.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/ConflictCheckerTool.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>

namespace edu_schedule {
namespace {
using Json = nlohmann::json;
using namespace std::chrono;

int read_int(const Json& value) {
    if (!value.is_number_integer() || value.get<long long>() < std::numeric_limits<int>::min()
        || value.get<long long>() > std::numeric_limits<int>::max())
        throw std::invalid_argument("Can so nguyen trong mien int");
    return value.get<int>();
}

Json load_json(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path) || std::filesystem::file_size(path) > 32 * 1024 * 1024)
        throw std::invalid_argument("File JSON khong ton tai hoac qua 32 MiB: " + path.string());
    std::ifstream file(path, std::ios::binary);
    auto data = Json::parse(file);
    if (!data.is_object()) throw std::invalid_argument("Can JSON object");
    return data;
}

void save_json(const std::filesystem::path& path, const Json& value) {
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    if (!file || !(file << value.dump(2) << '\n')) throw std::runtime_error("Khong ghi duoc output");
    file.close();
    if (!file) throw std::runtime_error("Khong ghi duoc output");
}

// Chỉ kiểm loại file trước khi dùng encoder đã có; không tự viết bộ xử lý ảnh.
std::string read_image(const std::filesystem::path& path) {
    if (!std::filesystem::is_regular_file(path)) throw std::invalid_argument("Anh khong ton tai");
    std::ifstream file(path, std::ios::binary);
    char header[12]{}; file.read(header, sizeof(header));
    const auto length = file.gcount();
    const auto bytes = std::string_view(header, static_cast<std::size_t>(length));
    const bool png = bytes.starts_with(std::string_view("\x89PNG\r\n\x1a\n", 8));
    const bool jpeg = length >= 3 && static_cast<unsigned char>(header[0]) == 0xff
        && static_cast<unsigned char>(header[1]) == 0xd8 && static_cast<unsigned char>(header[2]) == 0xff;
    const bool webp = length == 12 && bytes.starts_with("RIFF") && bytes.substr(8, 4) == "WEBP";
    if (!png && !jpeg && !webp) throw std::invalid_argument("Can anh PNG, JPEG hoac WebP hop le");
    const auto encoded = LLMClient::load_image_as_base64(path);
    if (!encoded) throw std::invalid_argument("Khong doc duoc anh");
    return *encoded;
}

TimePoint timestamp(const Json& value) {
    if (!value.is_number_integer()) throw std::invalid_argument("Moc thoi gian phai la Unix seconds UTC");
    const auto seconds = value.get<long long>();
    if (seconds < 946684800 || seconds >= 4102444800LL)
        throw std::invalid_argument("Moc thoi gian ngoai nam 2000..2099");
    return TimePoint{std::chrono::seconds{seconds}};
}

long long utc_seconds(TimePoint point) {
    return duration_cast<seconds>(point.time_since_epoch()).count();
}

Schedule read_schedule(const Json& data) {
    Schedule schedule;
    for (const auto& item : data.at("fixed_events")) {
        schedule.fixedEvents.push_back({item.at("id").get<std::string>(), item.at("title").get<std::string>(),
            {timestamp(item.at("start_utc_seconds")), timestamp(item.at("end_utc_seconds"))}});
    }
    for (const auto& item : data.at("study_sessions")) {
        const auto status = item.value("status", "Planned");
        SessionStatus state;
        if (status == "Planned") state = SessionStatus::Planned;
        else if (status == "Completed") state = SessionStatus::Completed;
        else if (status == "Missed") state = SessionStatus::Missed;
        else if (status == "Cancelled") state = SessionStatus::Cancelled;
        else throw std::invalid_argument("Session status khong hop le");
        schedule.studySessions.push_back({item.at("id").get<std::string>(), item.at("task_id").get<std::string>(),
            {timestamp(item.at("start_utc_seconds")), timestamp(item.at("end_utc_seconds"))},
            item.value("is_locked", false), state});
    }
    return schedule;
}

// TASK-017 chỉ trả một event_time, không có end/recurrence. Khoảng giờ phải do
// người dùng cung cấp, gắn với item trong snapshot; không biến class thành deadline.
} // namespace
Json merge_fixed_events(const DeadlineExtraction& extraction, const Json& request,
                       Json& schedule) {
    const auto details = request.value("fixed_event_details", Json::array());
    if (!details.is_array()) throw std::invalid_argument("fixed_event_details can array");
    std::set<std::size_t> indices;
    for (const auto& detail : details) {
        const int index = read_int(detail.at("item_index"));
        if (index < 0 || static_cast<std::size_t>(index) >= extraction.items.size() ||
            detail.at("source_id") != extraction.source.id || !indices.insert(index).second)
            throw std::invalid_argument("fixed_event_details source/item trung hoac khong hop le");
        const auto kind = extraction.items[index].kind;
        if (kind != ExtractedEventKind::Class && kind != ExtractedEventKind::Exam)
            throw std::invalid_argument("fixed_event_details chi nhan class/exam");
    }
    Json questions = Json::array();
    for (std::size_t i = 0; i < extraction.items.size(); ++i) {
        const auto& item = extraction.items[i];
        if (item.kind != ExtractedEventKind::Class && item.kind != ExtractedEventKind::Exam) continue;
        Json detail = Json::object();
        for (const auto& candidate : details)
            if (candidate.at("item_index").get<std::size_t>() == i) detail = candidate;
        Json required = Json::array();
        const bool confirmed = detail.value("explicit_confirmation", false);
        const bool verified = detail.value("evidence_verified", false);
        if (!detail.contains("start_utc_seconds")) required.push_back("start_utc_seconds");
        if (!detail.contains("end_utc_seconds")) required.push_back("end_utc_seconds");
        if (!confirmed) required.push_back("explicit_confirmation");
        // Mọi issue chưa giải quyết (kể cả ảnh, ngày tương đối, range nhiều giờ)
        // cần người dùng đối chiếu nguồn và chọn khoảng UTC đầy đủ.
        const bool review = item.validity != ExtractionValidity::Valid || !item.event_time;
        if (review && !verified) required.push_back("evidence_verified");
        const auto title = detail.value("title", item.title.value_or(""));
        if (title.find_first_not_of(" \t\r\n") == std::string::npos) required.push_back("title");
        bool changed_start = false;
        if (detail.contains("start_utc_seconds") && item.event_time)
            changed_start = timestamp(detail.at("start_utc_seconds")) != *item.event_time;
        if (changed_start && !verified && !review) required.push_back("evidence_verified");
        if (!required.empty()) {
            questions.push_back({{"source_id", extraction.source.id}, {"item_index", i},
                {"kind", item.kind == ExtractedEventKind::Class ? "class" : "exam"},
                {"status", review || changed_start || (!detail.empty() && !confirmed)
                    ? "needs_confirmation" : "needs_input"},
                {"required_fields", required},
                {"question", "Doi chieu nguon, cung cap start/end Unix seconds UTC va xac nhan khoang gio; khong suy dien thoi luong."}});
            continue;
        }
        const auto start = timestamp(detail.at("start_utc_seconds"));
        const auto end = timestamp(detail.at("end_utc_seconds"));
        if (end <= start) throw std::invalid_argument("Fixed event can start < end");
        const auto id = detail.value("id", extraction.source.id + ":event:" + std::to_string(i));
        if (id.empty()) throw std::invalid_argument("Fixed event id rong");
        bool duplicate = false;
        for (const auto& existing : schedule.at("fixed_events")) {
            const bool same_slot = timestamp(existing.at("start_utc_seconds")) == start &&
                                   timestamp(existing.at("end_utc_seconds")) == end;
            const bool same_event = same_slot && existing.at("title") == title;
            if (existing.at("id") == id && !same_event)
                throw std::invalid_argument("Fixed event id xung dot voi current_schedule");
            duplicate = duplicate || same_event;
        }
        if (!duplicate) schedule["fixed_events"].push_back({{"id", id}, {"title", title},
            {"start_utc_seconds", utc_seconds(start)}, {"end_utc_seconds", utc_seconds(end)}});
    }
    return questions;
}

namespace {
DeadlineConfirmationAnswer read_answer(const Json& data) {
    DeadlineConfirmationAnswer answer;
    answer.source_id = data.at("source_id").get<std::string>();
    answer.item_index = data.at("item_index").get<std::size_t>();
    answer.revision = data.at("revision").get<std::size_t>();
    answer.explicit_confirmation = data.value("explicit_confirmation", false);
    const auto when = data.value("when", Json::object());
    const auto read = [&](const char* key, std::optional<int>& field) {
        if (when.contains(key) && !when[key].is_null()) field = read_int(when.at(key));
    };
    read("year", answer.when.year); read("month", answer.when.month); read("day", answer.when.day);
    read("hour", answer.when.hour); read("minute", answer.when.minute); read("second", answer.when.second);
    read("weekday", answer.when.weekday); read("utc_offset_minutes", answer.when.utc_offset_minutes);
    if (data.contains("course")) answer.course = data.at("course").get<std::string>();
    if (data.contains("title")) answer.title = data.at("title").get<std::string>();
    answer.evidence_verified = data.value("evidence_verified", false);
    answer.resolve_conflicts = data.value("resolve_conflicts", false);
    answer.submission_verified = data.value("submission_verified", false);
    return answer;
}

Json confirmation_json(const DeadlineConfirmationRequest& request) {
    const char* status = "pending";
    if (request.status == DeadlineConfirmationStatus::NotRequired) status = "not_required";
    if (request.status == DeadlineConfirmationStatus::Confirmed) status = "confirmed";
    Json issues = Json::array();
    for (const auto& issue : request.issues)
        issues.push_back({{"code", issue.code}, {"field", issue.field}, {"message", issue.message}});
    return {{"source_id", request.source_id}, {"item_index", request.item_index},
        {"revision", request.revision}, {"status", status}, {"required_fields", request.required_fields},
        {"questions", request.questions}, {"issues", issues}};
}

std::filesystem::path skills_path(const char* executable) {
    return find_repo_resource(executable, "skills", true,
                              std::filesystem::path(__FILE__).parent_path(),
                              RepoPathFallback::Relative);
}

// Schema mô tả đúng command public của Tool 6/7, không đổi implementation của Huy.
Json command_schemas(const Json& solver_command) {
    Json properties = {{"operation", {{"const", solver_command.at("operation")}}}};
    Json required = {"operation"};
    if (solver_command.contains("missed_session_id")) {
        properties["missed_session_id"] = {{"const", solver_command.at("missed_session_id")}};
        required.push_back("missed_session_id");
    }
    return {{"schedule_solver", {{"type", "object"}, {"properties", properties}, {"required", required},
                {"additionalProperties", false}}},
            {"conflict_checker", {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}}}};
}

} // namespace

int run_schedule_application(int argc, char* argv[]) {
    std::filesystem::path output = "output/schedule_result.json";
    bool output_safe = true;
    Json result{{"task", "R05"}, {"source", "ollama"}, {"status", "error"}, {"success", false},
        {"events", Json::array()}, {"tasks", Json::array()}, {"committed", false}};
    try {
        LLMConfig config; config.model_name.clear(); config.temperature = 0.0f; config.max_tokens = 4096;
        config.think = false; // R05 cần JSON cuối, không dành budget cho reasoning riêng của model.
        result["thinking_requested"] = false;
        std::string request_file, resume_file, answers_file, vision_model;
        auto skills_directory = skills_path(argv[0]);
        bool cancel = false, kaggle = false, explicit_url = false;
        for (int i = 2; i < argc; ++i) {
            const std::string option = argv[i];
            if (option == "--help") {
                std::cout << "ai_agent --schedule --model MODEL (--request FILE | --resume RESULT) "
                    "[--answers FILE] [--cancel] [--vision-model MODEL] [--url URL | --kaggle] "
                    "[--timeout-ms N] [--output FILE] [--skills-dir DIR]\n";
                return 0;
            }
            if (option == "--cancel") { cancel = true; continue; }
            if (option == "--kaggle") { kaggle = true; continue; }
            if (i + 1 == argc) throw std::invalid_argument("Thieu gia tri cho " + option);
            const std::string value = argv[++i];
            if (option == "--request") request_file = value;
            else if (option == "--resume") resume_file = value;
            else if (option == "--answers") answers_file = value;
            else if (option == "--model") config.model_name = value;
            else if (option == "--vision-model") vision_model = value;
            else if (option == "--url") { explicit_url = true; config.base_url = value; }
            else if (option == "--timeout-ms") {
                std::size_t consumed = 0;
                long parsed_timeout = 0;
                try {
                    parsed_timeout = std::stol(value, &consumed);
                } catch (const std::exception&) {
                    throw std::invalid_argument("--timeout-ms phai la so nguyen duong");
                }
                if (consumed != value.size() || parsed_timeout <= 0) {
                    throw std::invalid_argument("--timeout-ms phai la so nguyen duong");
                }
                config.timeout_ms = parsed_timeout;
            }
            else if (option == "--output") output = value;
            else if (option == "--skills-dir") skills_directory = value;
            else throw std::invalid_argument("Tham so khong hop le: " + option);
        }
        if (kaggle && explicit_url) throw std::invalid_argument("Cannot combine --kaggle and --url");
        if (config.model_name.empty() || request_file.empty() == resume_file.empty())
            throw std::invalid_argument("Can --model va dung mot trong --request/--resume");
        for (const auto& input : {request_file, resume_file, answers_file}) {
            if (!input.empty() && std::filesystem::weakly_canonical(output) == std::filesystem::weakly_canonical(input)) {
                output_safe = false;
                throw std::invalid_argument("Output moi phai khac file input/snapshot");
            }
        }
        result["model_requested"] = config.model_name;
        CurlGlobalGuard guard;
        Json state, request;
        DeadlineExtraction extraction;
        if (!resume_file.empty()) {
            state = load_json(resume_file).at("state");
            request = state.at("request");
            ExtractionRequest input;
            input.source = {state.at("source").at("id").get<std::string>(),
                state.at("source").at("text").get<std::string>(),
                state.at("source").at("base64_images").get<std::vector<std::string>>()};
            if (request.contains("reference_year")) input.reference_year = read_int(request.at("reference_year"));
            auto parsed = DeadlineExtractor::parse_response(state.at("raw_model_content").get<std::string>(), input);
            if (!parsed) throw std::invalid_argument("Snapshot extraction khong hop le: " + parsed.error().message);
            extraction = std::move(*parsed);
        } else {
            request = load_json(request_file);
            ExtractionRequest input;
            input.source.id = request.at("source_id").get<std::string>();
            input.source.text = request.value("text", "");
            if (request.contains("image")) {
                auto image = std::filesystem::path(request.at("image").get<std::string>());
                if (image.is_relative()) image = std::filesystem::absolute(request_file).parent_path() / image;
                input.source.base64_images.push_back(read_image(image));
            }
            if (request.contains("reference_year")) input.reference_year = read_int(request.at("reference_year"));
            auto extraction_config = config;
            if (!input.source.base64_images.empty() && !vision_model.empty()) extraction_config.model_name = vision_model;
            result["extraction_model_requested"] = extraction_config.model_name;
            OllamaClient client(extraction_config);
            if (kaggle) client.use_kaggle_environment();
            DeadlineExtractor extractor(client);
            auto extracted = extractor.extract(input);
            if (!extracted) {
                result["extraction_error"] = deadline_extraction_error_to_json(extracted.error());
                throw std::runtime_error("Extraction: " + extracted.error().message);
            }
            extraction = std::move(*extracted);
            const auto metadata = deadline_extraction_to_json(extraction).at("response_metadata");
            state = {{"request", request}, {"source", {{"id", input.source.id}, {"text", input.source.text},
                {"base64_images", input.source.base64_images}}}, {"raw_model_content", extraction.raw_model_content},
                {"response_metadata", metadata}, {"answers", Json::array()}};
        }
        Json replies = Json::array();
        if (!answers_file.empty()) {
            const auto answers = load_json(answers_file);
            replies = answers.value("answers", Json::array());
            // Chỉ bổ sung context người dùng; không thay nguồn/raw extraction cũ.
            for (const auto* key : {"task_details", "now_utc_seconds", "planning_end_utc_seconds",
                                   "current_schedule", "proposed_schedule", "study_window", "operation",
                                   "missed_session_id", "fixed_event_details"})
                if (answers.contains(key)) request[key] = answers.at(key);
            state["request"] = request;
        }
        result["extraction"] = deadline_extraction_to_json(extraction);
        result["extraction"]["response_metadata"] = state.at("response_metadata");
        result["state"] = state;
        const auto finish = [&](const std::string& status, bool success, int code) {
            result["status"] = status; result["success"] = success;
            save_json(output, result); std::cout << result.dump(2) << '\n'; return code;
        };
        if (cancel) { result["answer"] = "Da huy xac nhan; chua goi solver."; return finish("cancelled", false, 0); }

        Json questions = Json::array(), errors = Json::array(), accepted = state.at("answers");
        Json tasks = Json::array(), input_questions = Json::array();
        std::vector<Task> task_values;
        for (const auto& reply : replies) {
            const auto answer = read_answer(reply);
            if (answer.source_id != extraction.source.id || answer.item_index >= extraction.items.size() ||
                extraction.items[answer.item_index].kind != ExtractedEventKind::Submission)
                throw std::invalid_argument("Cau tra loi khong khop source/item submission");
        }
        for (std::size_t i = 0; i < extraction.items.size(); ++i) {
            const auto& item = extraction.items[i];
            if (item.kind != ExtractedEventKind::Submission) continue;
            DeadlineConfirmation session(extraction, i);
            auto course = item.course, title = item.title;
            const auto apply = [&](const Json& reply, bool old) {
                const auto answer = read_answer(reply);
                if (answer.item_index != i) return;
                auto status = session.answer(answer);
                if (!status) {
                    if (old) throw std::invalid_argument("Lich su xac nhan sai: " + status.error());
                    errors.push_back(status.error()); return;
                }
                if (answer.course) course = answer.course;
                if (answer.title) title = answer.title;
                if (!old) accepted.push_back(reply);
            };
            for (const auto& reply : state.at("answers")) apply(reply, true);
            for (const auto& reply : replies) apply(reply, false);
            questions.push_back(confirmation_json(session.request()));
            if (!session.deadline()) continue;
            Json detail;
            for (const auto& candidate : request.value("task_details", Json::array())) {
                if (candidate.at("item_index").get<std::size_t>() == i) {
                    if (!detail.is_null()) throw std::invalid_argument("Trung task_details item_index");
                    detail = candidate;
                }
            }
            if (detail.is_null() || !detail.contains("id") || !detail.contains("estimated_minutes")) {
                input_questions.push_back("Bo sung task_details cho item " + std::to_string(i) + ": id va estimated_minutes > 0");
                continue;
            }
            Task task;
            task.id = detail.at("id").get<std::string>(); task.title = title.value_or(""); task.courseId = course.value_or("");
            task.deadline = session.deadline(); task.estimatedMinutes = read_int(detail.at("estimated_minutes"));
            task.remainingMinutes = detail.contains("remaining_minutes") ? read_int(detail.at("remaining_minutes")) : task.estimatedMinutes;
            task.dependencies = detail.value("dependencies", std::vector<std::string>{});
            if (!task.isValid() || task.estimatedMinutes <= 0) throw std::invalid_argument("Task id/thoi luong khong hop le");
            tasks.push_back({{"id", task.id}, {"title", task.title}, {"course_id", task.courseId},
                {"deadline_utc_seconds", utc_seconds(*task.deadline)}, {"estimated_minutes", task.estimatedMinutes},
                {"remaining_minutes", task.remainingMinutes}, {"dependencies", task.dependencies}});
            task_values.push_back(std::move(task));
        }
        result["state"]["answers"] = accepted;
        result["confirmations"] = questions; result["confirmation_errors"] = errors;
        auto schedule_input = request.value("current_schedule",
            Json{{"fixed_events", Json::array()}, {"study_sessions", Json::array()}});
        const auto fixed_questions = merge_fixed_events(extraction, request, schedule_input);
        result["fixed_event_questions"] = fixed_questions;
        result["schedule_input"] = schedule_input;
        const bool fixed_pending = std::any_of(fixed_questions.begin(), fixed_questions.end(),
            [](const Json& q) { return q.at("status") == "needs_confirmation"; });
        const bool pending = std::any_of(questions.begin(), questions.end(), [](const Json& q) { return q.at("status") == "pending"; });
        if (pending || fixed_pending || !errors.empty()) {
            result["answer"] = "Can xac nhan deadline truoc khi lap lich. Tra loi cac questions roi dung --resume va --answers.";
            return finish("needs_confirmation", false, 3);
        }
        for (const auto* key : {"now_utc_seconds", "planning_end_utc_seconds", "current_schedule"})
            if (!request.contains(key)) input_questions.push_back(std::string("Bo sung ") + key);
        result["input_questions"] = input_questions;
        if (!input_questions.empty() || !fixed_questions.empty()) return finish("needs_input", false, 3);
        if (task_values.empty()) { result["answer"] = "Khong co han nop bai de lap lich; xem items da trich xuat."; return finish("no_tasks", false, 3); }

        // Chỉ thêm vào kho sau khi tất cả deadline đã qua cổng xác nhận.
        auto repository = std::make_shared<InMemoryTaskRepository>();
        for (const auto& task : task_values) if (!repository->add(task)) throw std::invalid_argument("Task trung id hoac khong hop le");
        result["tasks"] = tasks; result["repository_count"] = repository->count();
        const auto now = timestamp(request.at("now_utc_seconds"));
        const auto end = timestamp(request.at("planning_end_utc_seconds"));
        const auto current = read_schedule(schedule_input);
        DailyStudyWindow window;
        if (request.contains("study_window")) {
            const auto& w = request.at("study_window");
            window = {minutes{read_int(w.at("start_minutes"))}, minutes{read_int(w.at("end_minutes"))},
                minutes{read_int(w.at("utc_offset_minutes"))}};
        }
        auto validator = std::make_shared<ConstraintValidator>(window);
        auto strategy = std::make_shared<UrgencySlackPriorityStrategy>();
        Scheduler scheduler(validator, strategy);
        const auto operation = request.value("operation", "preview");
        if (operation != "preview" && operation != "recovery_preview" && operation != "check") {
            throw std::invalid_argument("operation can preview/recovery_preview/check");
        }
        const bool uses_solver = operation != "check";
        Json solver_command = {{"operation", uses_solver ? operation : "preview"}};
        if (operation == "recovery_preview") {
            const auto missed_session_id = request.value("missed_session_id", "");
            if (missed_session_id.empty()) throw std::invalid_argument("recovery_preview can missed_session_id");
            solver_command["missed_session_id"] = missed_session_id;
        }
        auto store = uses_solver ? std::make_shared<ScheduleProposalStore>() : nullptr;
        auto proposed = operation == "check" ? read_schedule(request.at("proposed_schedule")) : Schedule{};
        ToolRegistry registry;
        registry.setTaskRepository(repository); // Không bật autosync, giữ deadline đã xác nhận.
        registry.registerTool(std::make_unique<ScheduleSolverTool>(scheduler, repository->findAll(), current, now, end, store));
        registry.registerTool(std::make_unique<ConflictCheckerTool>(*validator, repository->findAll(), current, proposed, now, store));
        registry.allowTool("schedule_solver"); registry.allowTool("conflict_checker");
        for (const auto& name : request.value("deny_tools", std::vector<std::string>{})) registry.denyTool(name);
        auto client = std::make_shared<OllamaClient>(config);
        if (kaggle) client->use_kaggle_environment();
        const SkillLoader skills(skills_directory);
        AgentLoop agent(client, 6); agent.setToolRegistry(registry); agent.setSkillLoader(skills);
        agent.setStrictJsonProtocol(true);
        Json events = Json::array();
        agent.setStepHook([&](const StepEvent& event) { events.push_back(step_event_to_json(event)); });
        const auto goal = (uses_solver
            ? "Call schedule_solver with " + solver_command.dump() +
              ", then conflict_checker with {}, then give a final answer. Even if solver is infeasible, call checker once to report its result. "
            : "Check the supplied proposed schedule: call conflict_checker with {}, then give a final answer. Do not call schedule_solver. ")
            + "Use only tool observations; do not invent deadlines, sessions or confirmations. Context is already supplied to tools. "
            + "Tool command schemas: " + command_schemas(solver_command).dump() + "; Registered tools: " + registry.exportToolsSchemaJson()
            + "; Confirmed tasks: " + tasks.dump();
        agent.run(goal);
        result["events"] = events; result["model_answer"] = agent.lastResult().answer;
        result["agent_status"] = to_string(agent.lastResult().status);
        result["history"] = Json::array();
        for (const auto& message : agent.history()) result["history"].push_back({{"role", message.role}, {"content", message.content}});
        Json solved, checked;
        for (const auto& event : events) {
            if (event["decision"].is_null() || !event["decision"].contains("tool_name") || event["tool_result"].is_null()) continue;
            const auto tool = event["decision"].at("tool_name").get<std::string>();
            if (tool == "schedule_solver") {
                const auto arguments = Json::parse(event["decision"].at("arguments").get<std::string>(), nullptr, false);
                const bool matches = operation == "recovery_preview" ? arguments == solver_command
                    : arguments.is_object() && arguments.value("operation", "preview") == "preview";
                solved = matches
                    ? Json::parse(event["tool_result"].at("message").get<std::string>(), nullptr, false) : Json{};
                checked = nullptr;
            } else if (tool == "conflict_checker" && (operation == "check" || !solved.is_null())) checked = event["tool_result"];
        }
        if (!agent.lastResult().success() || checked.is_null() || (uses_solver &&
                (!solved.is_object() || !solved.contains("status"))) || !registry.isToolAllowed("conflict_checker") ||
                (uses_solver && !registry.isToolAllowed("schedule_solver"))) {
            result["answer"] = "Chua hoan tat loi goi tool bat buoc; xem events, khong xac nhan lich hop le.";
            return finish("tool_error", false, 2);
        }
        result["checker"] = checked;
        result["schedule_valid"] = checked.at("success");
        if (uses_solver) {
            result["solver"] = solved;
            result["answer"] = "Ket qua solver: " + solved.at("status").get<std::string>() + ". "
                + checked.at("message").get<std::string>();
            for (const auto& item : solved.at("unscheduled_tasks"))
                if (item.at("missing_minutes").is_number()) result["answer"] = result["answer"].get<std::string>()
                    + " Task " + item.at("task_id").get<std::string>() + " con thieu " + item.at("missing_minutes").dump() + " phut.";
            result["reasons"] = solved.at("reasons");
        } else result["answer"] = "Ket qua checker: " + checked.at("message").get<std::string>();
        // model_answer chỉ để đối chiếu; phần trả lời/valid bên trên chỉ dùng dữ liệu tool.
        return finish("completed", true, 0);
    } catch (const std::exception& error) {
        result["status"] = "error"; result["error"] = error.what(); result["success"] = false;
        try { if (output_safe) save_json(output, result); } catch (...) { std::cerr << "Khong ghi duoc output\n"; }
        std::cerr << result.dump(2) << '\n'; return 1;
    }
}
} // namespace edu_schedule
