#include "harness/environment.h"
#include "models/TaskRepository.h"
#include "tools/task_decomposer.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

using namespace edu_schedule;

void testDecomposerSoftwareProject() {
    std::cout << "[Test 1] TaskDecomposer - SoftwareProject Pattern...\n";
    TaskDecomposer decomposer;

    DecompositionRequest req;
    req.parentTaskId = "assignment_1";
    req.title = "Xây dựng AI Agent";
    req.courseId = "CSC10003";
    req.totalEstimatedMinutes = 300;
    req.pattern = DecompositionPattern::SoftwareProject;

    const auto now = std::chrono::system_clock::now();
    req.deadline = now + std::chrono::hours(24 * 7); // 7 ngày tới

    auto result = decomposer.decompose(req);
    assert(result.success);
    assert(result.subtasks.size() == 5);

    int totalMinutes = 0;
    for (std::size_t i = 0; i < result.subtasks.size(); ++i) {
        const auto& t = result.subtasks[i];
        assert(t.courseId == "CSC10003");
        assert(t.status == TaskStatus::Todo);
        assert(t.isValid());
        totalMinutes += t.estimatedMinutes;

        if (i == 0) {
            assert(t.dependencies.empty());
        } else {
            assert(t.dependencies.size() == 1);
            assert(t.dependencies.front() == result.subtasks[i - 1].id);
        }

        assert(t.deadline.has_value());
        assert(*t.deadline <= *req.deadline);
    }

    // Tổng thời lượng các subtask phải khớp chính xác 300 phút
    assert(totalMinutes == 300);

    // Kiểm tra tính hợp lệ của đồ thị DAG
    assert(result.dag.containsTask("assignment_1_analysis"));
    assert(result.dag.containsTask("assignment_1_design"));
    assert(result.dag.dependentsOf("assignment_1_analysis").front() == "assignment_1_design");
}

void testDecomposerLabAndEssayAndCustom() {
    std::cout << "[Test 2] TaskDecomposer - Lab, Essay & Custom Patterns...\n";
    TaskDecomposer decomposer;

    // Lab Assignment
    DecompositionRequest labReq;
    labReq.parentTaskId = "lab_01";
    labReq.courseId = "CS101";
    labReq.totalEstimatedMinutes = 120;
    labReq.pattern = DecompositionPattern::LabAssignment;
    auto labRes = decomposer.decompose(labReq);
    assert(labRes.success);
    assert(labRes.subtasks.size() == 4);

    // Research Essay
    DecompositionRequest essayReq;
    essayReq.parentTaskId = "essay_01";
    essayReq.courseId = "PHI101";
    essayReq.totalEstimatedMinutes = 180;
    essayReq.pattern = DecompositionPattern::ResearchEssay;
    auto essayRes = decomposer.decompose(essayReq);
    assert(essayRes.success);
    assert(essayRes.subtasks.size() == 4);

    // Custom Steps
    DecompositionRequest customReq;
    customReq.parentTaskId = "custom_01";
    customReq.courseId = "MTH201";
    customReq.totalEstimatedMinutes = 90;
    customReq.pattern = DecompositionPattern::Custom;
    customReq.customStepTitles = {"Ôn tập ma trận", "Giải bài tập chéo hóa", "Làm trắc nghiệm"};
    auto customRes = decomposer.decompose(customReq);
    assert(customRes.success);
    assert(customRes.subtasks.size() == 3);
    assert(customRes.subtasks[0].title == "Ôn tập ma trận");
    assert(customRes.subtasks[1].title == "Giải bài tập chéo hóa");
    assert(customRes.subtasks[2].title == "Làm trắc nghiệm");

    int customMinutes = 0;
    for (const auto& t : customRes.subtasks) {
        customMinutes += t.estimatedMinutes;
    }
    assert(customMinutes == 90);
}

void testDecomposerRepositoryIntegration() {
    std::cout << "[Test 3] TaskDecomposer - Repository Integration...\n";
    auto repo = std::make_shared<InMemoryTaskRepository>();
    TaskDecomposer decomposer(repo);

    DecompositionRequest req;
    req.parentTaskId = "project_db";
    req.courseId = "CS204";
    req.totalEstimatedMinutes = 200;
    req.pattern = DecompositionPattern::SoftwareProject;

    auto res = decomposer.decompose(req);
    assert(res.success);
    assert(repo->count() == 5);

    auto found = repo->findById("project_db_analysis");
    assert(found.has_value());
    assert(found->courseId == "CS204");

    auto courseTasks = repo->findByCourse("CS204");
    assert(courseTasks.size() == 5);
}

void testWorkspaceBootstrapper() {
    std::cout << "[Test 4] WorkspaceBootstrapper - Directory & Template Generation...\n";
    const auto tempRoot = std::filesystem::temp_directory_path() / "test_bootstrapper_sandbox";
    std::filesystem::remove_all(tempRoot);
    std::filesystem::create_directories(tempRoot);

    auto sandbox = std::make_shared<SandboxEnvironment>(tempRoot);
    sandbox->setup();

    WorkspaceBootstrapper bootstrapper(sandbox);

    WorkspaceConfig config;
    config.courseId = "CSC10003";
    config.taskId = "proj_agent";
    config.title = "Đồ án Trợ lý học tập OOP";
    config.referenceLinks = {
        "https://en.cppreference.com/w/cpp/23",
        "https://github.com/nlohmann/json"
    };

    Task t1;
    t1.id = "proj_agent_analysis";
    t1.title = "Phân tích yêu cầu";
    t1.estimatedMinutes = 60;
    config.subtasks.push_back(t1);

    Task t2;
    t2.id = "proj_agent_code";
    t2.title = "Cài đặt thuật toán";
    t2.estimatedMinutes = 120;
    t2.dependencies = {"proj_agent_analysis"};
    config.subtasks.push_back(t2);

    auto bootRes = bootstrapper.bootstrap(config);
    assert(bootRes.success);
    assert(std::filesystem::exists(bootRes.rootPath));
    assert(std::filesystem::exists(bootRes.rootPath / "docs"));
    assert(std::filesystem::exists(bootRes.rootPath / "src"));
    assert(std::filesystem::exists(bootRes.rootPath / "tests"));
    assert(std::filesystem::exists(bootRes.rootPath / "reports"));

    // Kiểm tra các tệp mẫu
    const auto readme = bootRes.rootPath / "README.md";
    const auto requirements = bootRes.rootPath / "docs" / "requirements.md";
    const auto references = bootRes.rootPath / "docs" / "references.md";
    const auto starter = bootRes.rootPath / "src" / "main.cpp";
    const auto report = bootRes.rootPath / "reports" / "final_report.md";

    assert(std::filesystem::exists(readme));
    assert(std::filesystem::exists(requirements));
    assert(std::filesystem::exists(references));
    assert(std::filesystem::exists(starter));
    assert(std::filesystem::exists(report));

    // Đọc nội dung README để kiểm tra
    {
        std::ifstream readmeIn(readme);
        std::string readmeContent((std::istreambuf_iterator<char>(readmeIn)),
                                  std::istreambuf_iterator<char>());
        assert(readmeContent.find("Đồ án Trợ lý học tập OOP") != std::string::npos);
        assert(readmeContent.find("proj_agent_analysis") != std::string::npos);
        assert(readmeContent.find("proj_agent_code") != std::string::npos);
    }

    // Chặn Path Traversal ra ngoài sandbox
    WorkspaceConfig badConfig;
    badConfig.courseId = "../unsafe";
    badConfig.taskId = "hack";
    auto badRes = bootstrapper.bootstrap(badConfig);
    assert(!badRes.success);

    std::filesystem::remove_all(tempRoot);
}

void testTaskDecomposerTool() {
    std::cout << "[Test 5] TaskDecomposerTool - ITool JSON Interface...\n";
    const auto tempRoot = std::filesystem::temp_directory_path() / "test_tool_sandbox";
    std::filesystem::remove_all(tempRoot);
    std::filesystem::create_directories(tempRoot);

    auto sandbox = std::make_shared<SandboxEnvironment>(tempRoot);
    sandbox->setup();

    auto repo = std::make_shared<InMemoryTaskRepository>();
    TaskDecomposerTool tool(repo, sandbox);

    assert(tool.name() == "task_decomposer");
    assert(!tool.description().empty());

    // Test input hợp lệ kèm bootstrap_workspace
    std::string validJson = R"({
        "task_id": "math_exam",
        "title": "Ôn tập thi cuối kỳ Giải tích",
        "course_id": "MTH10001",
        "pattern": "lab",
        "estimated_minutes": 240,
        "bootstrap_workspace": true,
        "reference_links": ["https://math.edu/calc"]
    })";

    auto res = tool.execute(validJson);
    assert(res.success);
    assert(repo->count() == 4);
    assert(res.message.find("\"workspace_bootstrapped\": true") != std::string::npos);

    // Test input thiếu task_id
    auto badRes = tool.execute(R"({"title": "Không có id"})");
    assert(!badRes.success);

    // Test input JSON hỏng
    auto malformedRes = tool.execute("This is not JSON");
    assert(!malformedRes.success);

    std::filesystem::remove_all(tempRoot);
}

int main() {
    try {
        testDecomposerSoftwareProject();
        testDecomposerLabAndEssayAndCustom();
        testDecomposerRepositoryIntegration();
        testWorkspaceBootstrapper();
        testTaskDecomposerTool();
        std::cout << "\n>>> ALL TASK-22 TESTS PASSED SUCCESSFULLY! <<<\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Test failed with exception: " << e.what() << "\n";
        return 1;
    }
}
