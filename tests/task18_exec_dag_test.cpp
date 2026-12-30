#include "harness/environment.h"
#include "tools/dependency_dag.h"
#include "tools/exec_tool.h"

#include <cassert>
#include <filesystem>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace edu_schedule;

namespace {
std::set<std::string> listEntries(const std::filesystem::path& dir) {
    std::set<std::string> entries;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir)) {
        entries.insert(std::filesystem::relative(entry.path(), dir).generic_string());
    }
    return entries;
}
} // namespace

int main() {
    std::cout << "====================================================\n";
    std::cout << ">>> RUNNING TASK-18 EXEC & DAG SECURITY TEST <<<\n";
    std::cout << "====================================================\n";

    const auto root = std::filesystem::temp_directory_path() / "eduschedule_task18_sandbox";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "inside");

    auto sandbox = std::make_shared<SandboxEnvironment>(root);
    sandbox->setup();
    assert(sandbox->isPathAllowed(root / "inside"));
    assert(!sandbox->isPathAllowed(root.parent_path() / "eduschedule_task18_sandbox_old"));
    assert(!sandbox->isPathAllowed(root / ".." / "outside"));

    ExecTool exec(sandbox);
    const auto infoRes = exec.execute(R"({"command":"workspace_info"})");
    assert(infoRes.success);
    std::cout << "[Exec Allowed] cmd=workspace_info -> success=true | msg=" << infoRes.message << "\n";

    const auto listRes = exec.execute(R"({"command":"list_files","path":"."})");
    assert(listRes.success);

    const auto entriesBefore = listEntries(root);

    const auto rmRes = exec.execute(R"({"command":"rm","args":["-rf","/"]})");
    assert(!rmRes.success);
    std::cout << "[Exec Blocked] cmd=rm -> success=" << (rmRes.success ? "true" : "false")
              << " | msg=" << rmRes.message << "\n";

    const auto cmdRes = exec.execute(R"({"command":"cmd","args":["/c","echo junk > junk.txt"]})");
    assert(!cmdRes.success);
    std::cout << "[Exec Blocked] cmd=cmd -> success=" << (cmdRes.success ? "true" : "false")
              << " | msg=" << cmdRes.message << "\n";

    const auto travRes = exec.execute(R"({"command":"list_files","path":"../"})");
    assert(!travRes.success);
    std::cout << "[Exec Blocked] path=../ -> success=" << (travRes.success ? "true" : "false")
              << " | msg=" << travRes.message << "\n";

    const auto entriesAfter = listEntries(root);
    assert(entriesAfter == entriesBefore);
    assert(!std::filesystem::exists(root / "junk.txt"));
    std::cout << "[Sandbox Clean] entries_before=" << entriesBefore.size()
              << ", entries_after=" << entriesAfter.size()
              << ", junk_files_created=0\n";

    auto native = std::make_shared<NativeEnvironment>(root);
    ExecTool disabledOutsideSandbox(native);
    assert(!disabledOutsideSandbox.execute(R"({"command":"workspace_info"})").success);

    DependencyDAG dag;
    assert(dag.addTask("analysis"));
    assert(dag.addTask("implementation"));
    assert(dag.addDependency("analysis", "implementation"));
    assert(!dag.addDependency("implementation", "analysis")); // duplicate
    assert(!dag.addDependency("missing", "analysis"));
    assert(!dag.addDependency("analysis", "analysis"));
    assert(dag.dependentsOf("analysis").size() == 1);

    std::vector<Task> tasks(2);
    tasks[0].id = "analysis";
    tasks[1].id = "implementation";
    tasks[1].dependencies = {"analysis"};
    const auto imported = DependencyDAG::fromTasks(tasks);
    assert(imported.dependentsOf("analysis").front() == "implementation");

    tasks[1].dependencies = {"unknown"};
    bool rejectedUnknownDependency = false;
    try {
        (void)DependencyDAG::fromTasks(tasks);
    } catch (const std::invalid_argument&) {
        rejectedUnknownDependency = true;
    }
    assert(rejectedUnknownDependency);

    std::filesystem::remove_all(root);
    std::cout << "\n>>> ALL TASK-18 EXEC & DAG TESTS PASSED! <<<\n";
    return 0;
}
