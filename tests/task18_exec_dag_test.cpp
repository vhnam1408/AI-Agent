#include "tools/exec_tool.h"
#include "tools/dependency_dag.h"
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace edu_schedule;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int main() try {
    const auto root = std::filesystem::current_path();
    ExecTool exec(std::make_shared<SandboxEnvironment>(root));
    auto info = exec.execute(R"({"command":"workspace_info"})");
    check(info.success && info.message == root.string(), "Wrong sandbox root");
    check(!exec.execute(R"({"command":"list_files","path":".."})").success, "Parent accessible");
    check(!exec.execute(R"({"command":"unknown"})").success, "Unknown command accepted");
    ExecTool native(std::make_shared<NativeEnvironment>(root));
    check(!native.execute(R"({"command":"workspace_info"})").success, "Native execution enabled");

    DependencyDAG dag;
    check(dag.addTask("A") && dag.addTask("B") && dag.addDependency("A", "B"), "Edge rejected");
    check(!dag.addDependency("A", "B") && !dag.addDependency("B", "A")
          && !dag.addDependency("A", "C"), "Duplicate, reverse or missing edge accepted");
    check(dag.dependentsOf("A") == std::vector<std::string>{"B"}
          && dag.dependentsOf("B").empty(), "Invalid edge changed the DAG");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
