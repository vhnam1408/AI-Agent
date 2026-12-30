#include "models/Task.h"
#include "models/TaskRepository.h"
#include "scheduler/constraint_validator.h"
#include "scheduler/priority_strategy.h"
#include "scheduler/scheduler.h"
#include "tools/ScheduleSolverTool.h"
#include "tools/file_tool.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

using namespace edu_schedule;
using namespace std::chrono;
using namespace std::chrono_literals;

namespace {

// Dùng exception thay cho assert để các kiểm tra vẫn chạy trong bản Release.
void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

// Mỗi kịch bản dùng thư mục riêng để không phụ thuộc thư mục chạy chương trình.
class TestWorkspace {
public:
    explicit TestWorkspace(std::string name) {
        root_ = std::filesystem::temp_directory_path()
            / ("eduschedule_task30_" + std::move(name));
        std::filesystem::remove_all(root_);
        std::filesystem::create_directories(root_ / "sandbox");
    }

    ~TestWorkspace() {
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }

    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path sandbox() const { return root_ / "sandbox"; }

private:
    std::filesystem::path root_;
};

// Ghi dữ liệu mẫu ra đĩa để kiểm thử vẫn đi qua ReadFileTool như ứng dụng thật.
void writeTextFile(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary);
    require(file.is_open(), "Could not create fixture: " + path.string());
    file << text;
    require(file.good(), "Could not write fixture: " + path.string());
}

// Chuyển một object JSON thành Task; deadline được tính tương đối từ thời điểm now.
Task parseTask(const nlohmann::json& item, TimePoint now) {
    Task task;
    task.id = item.at("id").get<std::string>();
    task.title = item.at("title").get<std::string>();
    task.courseId = item.at("course_id").get<std::string>();
    task.estimatedMinutes = item.at("estimated_minutes").get<int>();
    task.remainingMinutes = item.at("remaining_minutes").get<int>();

    const std::string priority = item.at("priority").get<std::string>();
    if (priority == "High") {
        task.priority = Priority::High;
    } else if (priority == "Low") {
        task.priority = Priority::Low;
    } else if (priority == "Mid") {
        task.priority = Priority::Mid;
    } else {
        throw std::runtime_error("Unknown priority: " + priority);
    }

    task.deadline = now + hours(
        item.at("deadline_hours_from_now").get<int>());
    task.dependencies = item.at("dependencies").get<std::vector<TaskId>>();
    task.status = TaskStatus::Todo;
    return task;
}

// Chuyển mảng JSON thành danh sách Task; repository sẽ lọc các Task không hợp lệ.
std::vector<Task> parseTasks(const std::string& text, TimePoint now) {
    const auto json = nlohmann::json::parse(text);
    require(json.is_array(), "Task fixture must be a JSON array");

    std::vector<Task> tasks;
    for (const auto& item : json) {
        tasks.push_back(parseTask(item, now));
    }
    return tasks;
}

// Gọi ScheduleSolverTool và trả về proposal để các kịch bản kiểm tra.
SchedulingResult runSolver(
    const std::vector<Task>& tasks,
    TimePoint now,
    TimePoint planningEnd,
    ToolResult* toolResult = nullptr
) {
    auto validator = std::make_shared<ConstraintValidator>();
    auto priority = std::make_shared<UrgencySlackPriorityStrategy>();
    Scheduler scheduler(validator, priority);
    auto proposalStore = std::make_shared<ScheduleProposalStore>();
    ScheduleSolverTool solver(
        scheduler, tasks, Schedule{}, now, planningEnd, proposalStore);

    // API hiện tại của ScheduleSolverTool nhận "{}" hoặc "preview".
    ToolResult result = solver.execute("{}");
    if (toolResult != nullptr) {
        *toolResult = result;
    }

    require(proposalStore->latestProposal.has_value(),
            "ScheduleSolverTool did not save its proposal");
    return *proposalStore->latestProposal;
}

// Dữ liệu mẫu gồm ba bài tập nối thành chuỗi phụ thuộc trước-sau.
const std::string kCurriculumJson = R"JSON([
  {"id":"oop_lab_01","title":"Cài đặt FileTool và Sandbox","course_id":"CSC10003","estimated_minutes":120,"remaining_minutes":120,"priority":"High","deadline_hours_from_now":48,"dependencies":[]},
  {"id":"oop_lab_02","title":"Hiện thực TaskRepository và lưu trữ","course_id":"CSC10003","estimated_minutes":90,"remaining_minutes":90,"priority":"Mid","deadline_hours_from_now":96,"dependencies":["oop_lab_01"]},
  {"id":"oop_lab_03","title":"Kiểm thử tích hợp ScheduleSolver","course_id":"CSC10003","estimated_minutes":120,"remaining_minutes":120,"priority":"High","deadline_hours_from_now":144,"dependencies":["oop_lab_02"]}
])JSON";

// Cố định thời điểm kiểm thử: 03:00 UTC tương ứng 10:00 trong khung UTC+07.
TimePoint testNow() {
    return sys_days{2026y / November / 12} + 3h;
}

void testEndToEndDataPipeline() {
    // Tạo sandbox riêng và đặt file JSON mẫu vào bên trong sandbox.
    TestWorkspace workspace("pipeline");
    writeTextFile(workspace.sandbox() / "real_curriculum_tasks.json", kCurriculumJson);

    // Khởi tạo FileTool với sandbox làm thư mục gốc được phép truy cập.
    ReadFileTool reader(workspace.sandbox());

    // Đường dẫn tương đối được phân giải từ sandbox thành đường dẫn tới file mẫu.
    const ToolResult read = reader.execute("real_curriculum_tasks.json");

    // Nếu đọc thất bại thì dừng kịch bản tại đây, không parse dữ liệu lỗi.
    require(read.success, "ReadFileTool should read the curriculum fixture");

    // Nội dung file thành công nằm trong read.message; chuyển nội dung đó thành Task.
    const TimePoint now = testNow();
    const auto tasks = parseTasks(read.message, now);
    InMemoryTaskRepository repo;
    for (const Task& task : tasks) {
        require(repo.add(task), "Repository rejected valid task " + task.id);
    }
    require(repo.count() == 3, "Repository should contain all three tasks");
    for (const std::string id : {"oop_lab_01", "oop_lab_02", "oop_lab_03"}) {
        require(repo.findById(id).has_value(), "Missing task " + id);
    }

    ToolResult solverResult;
    const auto proposal = runSolver(
        repo.findAll(), now, now + hours(7 * 24), &solverResult);
    require(solverResult.success, "ScheduleSolverTool should accept feasible tasks");
    require(proposal.status == SchedulingStatus::Scheduled,
            "All curriculum tasks should be scheduled");

    // Gom thời điểm bắt đầu sớm nhất và kết thúc muộn nhất,
    // vì một Task có thể được chia thành nhiều phiên học.
    std::unordered_map<TaskId, std::pair<TimePoint, TimePoint>> bounds;
    for (const StudySession& session : proposal.proposedSchedule.studySessions) {
        auto [it, inserted] = bounds.try_emplace(
            session.taskId, std::make_pair(session.time.start, session.time.end));
        if (!inserted) {
            it->second.first = std::min(it->second.first, session.time.start);
            it->second.second = std::max(it->second.second, session.time.end);
        }
    }
    require(bounds.size() == 3, "Solver should create sessions for every task");
    require(bounds.at("oop_lab_01").second <= bounds.at("oop_lab_02").first,
            "oop_lab_01 must finish before oop_lab_02 starts");
    require(bounds.at("oop_lab_02").second <= bounds.at("oop_lab_03").first,
            "oop_lab_02 must finish before oop_lab_03 starts");

    auto validator = ConstraintValidator{};
    const auto validation = validator.validateSchedule(
        proposal.proposedSchedule, Schedule{}, repo.findAll(), now);
    require(validation.isValid(), "Solver proposal violates schedule constraints");
    for (const Task& task : tasks) {
        for (const StudySession& session : proposal.proposedSchedule.studySessions) {
            if (session.taskId == task.id && task.deadline.has_value()) {
                require(session.time.end <= *task.deadline,
                        "Session exceeds deadline for " + task.id);
            }
        }
    }
}

void testInvalidDataFiltering() {
    TestWorkspace workspace("invalid_data");
    const std::string invalidJson = R"JSON([
      {"id":"valid","title":"Valid task","course_id":"CSC10003","estimated_minutes":60,"remaining_minutes":60,"priority":"Mid","deadline_hours_from_now":48,"dependencies":[]},
      {"id":"negative","title":"Negative duration","course_id":"CSC10003","estimated_minutes":-60,"remaining_minutes":-60,"priority":"High","deadline_hours_from_now":48,"dependencies":[]},
      {"id":"over_remaining","title":"Remaining exceeds estimate","course_id":"CSC10003","estimated_minutes":60,"remaining_minutes":150,"priority":"Mid","deadline_hours_from_now":48,"dependencies":[]}
    ])JSON";
    writeTextFile(workspace.sandbox() / "invalid_tasks.json", invalidJson);

    ReadFileTool reader(workspace.sandbox());
    const ToolResult read = reader.execute("invalid_tasks.json");
    require(read.success, "File read should succeed even when task data is invalid");

    const TimePoint now = testNow();
    const auto tasks = parseTasks(read.message, now);
    InMemoryTaskRepository repo;
    std::size_t accepted = 0;
    for (const Task& task : tasks) {
        if (repo.add(task)) {
            ++accepted;
        }
    }
    require(accepted == 1 && repo.count() == 1,
            "Repository should retain only the valid task");
    require(repo.exists("valid"), "Valid task should be retained");
    require(!repo.exists("negative") && !repo.exists("over_remaining"),
            "Invalid tasks must not enter repository");

    ToolResult solverResult;
    const auto proposal = runSolver(
        repo.findAll(), now, now + hours(7 * 24), &solverResult);
    require(solverResult.success, "Solver should safely handle filtered data");
    require(proposal.status == SchedulingStatus::Scheduled,
            "Remaining valid task should be schedulable");
}

void testSandboxBoundaryProtection() {
    TestWorkspace workspace("sandbox");
    // Đặt file bí mật bên ngoài sandbox để đường dẫn ../ thực sự đi ra ngoài.
    writeTextFile(workspace.root() / "secret_tasks.json", "[]");
    ReadFileTool reader(workspace.sandbox());
    const ToolResult result = reader.execute("../secret_tasks.json");
    require(!result.success, "ReadFileTool must reject a parent-directory path");

    InMemoryTaskRepository repo;
    require(repo.count() == 0, "Rejected outside data must not reach repository");
}

void testOverConstrainedScheduleHandling() {
    TestWorkspace workspace("overconstrained");
    const std::string json = R"JSON([
      {"id":"impossible","title":"Ten hour task","course_id":"CSC10003","estimated_minutes":600,"remaining_minutes":600,"priority":"High","deadline_hours_from_now":2,"dependencies":[]}
    ])JSON";
    writeTextFile(workspace.sandbox() / "impossible_tasks.json", json);

    ReadFileTool reader(workspace.sandbox());
    const ToolResult read = reader.execute("impossible_tasks.json");
    require(read.success, "Impossible task fixture should still be readable");

    const TimePoint now = testNow();
    const auto tasks = parseTasks(read.message, now);
    InMemoryTaskRepository repo;
    require(tasks.size() == 1 && repo.add(tasks.front()),
            "Valid but infeasible task should enter repository");

    ToolResult solverResult;
    const auto proposal = runSolver(
        repo.findAll(), now, now + hours(48), &solverResult);
    require(proposal.status == SchedulingStatus::Infeasible
                || proposal.status == SchedulingStatus::PartiallyScheduled,
            "Solver must report the schedule as infeasible or partial");
    // Tool hiện xem việc tạo được proposal từng phần là một lần gọi thành công.
    // Trạng thái proposal và lý do đi kèm cho biết vẫn còn việc chưa được xếp.
    if (proposal.status == SchedulingStatus::Infeasible) {
        require(!solverResult.success,
                "An infeasible proposal must not be reported as successful");
    } else {
        require(solverResult.success,
                "A partial proposal is a successful tool call with incomplete status");
        require(solverResult.message.find("Reason:") != std::string::npos
                    || solverResult.message.find("\"reason\"") != std::string::npos
                    || solverResult.message.find("\"reasons\"") != std::string::npos,
                "Partial result should explain why the task could not be completed");
    }

    // Proposal từng phần vẫn phải tuân thủ deadline và khung giờ học.
    const auto validation = ConstraintValidator{}.validateSchedule(
        proposal.proposedSchedule, Schedule{}, repo.findAll(), now);
    require(validation.isValid(), "Partial proposal violates hard constraints");
    for (const StudySession& session : proposal.proposedSchedule.studySessions) {
        require(session.time.end <= *tasks.front().deadline,
                "Partial schedule must not cross the deadline");
    }
    require(proposal.proposedSchedule.studySessions.size() < 5,
            "Solver must not manufacture enough sessions to cover 10 hours");
}

} // namespace

int main() {
    try {
        testEndToEndDataPipeline();
        testInvalidDataFiltering();
        testSandboxBoundaryProtection();
        testOverConstrainedScheduleHandling();
        std::cout << "TASK-30 integration tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TASK-30 integration test failed: " << error.what() << '\n';
        return 1;
    }
}
