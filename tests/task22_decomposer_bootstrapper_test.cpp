#include "tools/task_decomposer.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace edu_schedule;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Workspace {
    std::filesystem::path root = std::filesystem::temp_directory_path()
        / ("task22_decomposer_bootstrapper-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Workspace() { check(std::filesystem::create_directory(root), "Cannot create workspace"); }
    ~Workspace() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

int main() try {
    Workspace temp;
    auto env = std::make_shared<SandboxEnvironment>(temp.root);
    auto repo = std::make_shared<InMemoryTaskRepository>();
    TaskDecomposer decomposer(repo, env);
    DecompositionRequest request;
    request.parentTaskId = "P1";
    request.courseId = "OOP";
    request.title = "Project";
    request.pattern = DecompositionPattern::Custom;
    request.customStepTitles = {"Design", "Build", "Test"};
    request.totalEstimatedMinutes = 101;
    request.bootstrapWorkspace = true;
    const auto result = decomposer.decompose(request);
    check(result.success && result.subtasks.size() == 3, "Custom decomposition failed");
    int total = 0;
    for (size_t i = 0; i < result.subtasks.size(); ++i) {
        const auto& task = result.subtasks[i];
        total += task.estimatedMinutes;
        check(repo->findById(task.id).has_value(), "Subtask missing from repository");
        if (i) check(result.dag.dependentsOf(result.subtasks[i-1].id)
                     == std::vector<std::string>{task.id}, "Broken dependency chain");
    }
    check(total == 101, "Rounding lost work");
    check(result.workspace && result.workspace->success, "Workspace not bootstrapped");
    const auto readme = result.workspace->rootPath / "README.md";
    check(env->isPathAllowed(readme) && std::filesystem::file_size(readme) > 0, "Missing README");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
