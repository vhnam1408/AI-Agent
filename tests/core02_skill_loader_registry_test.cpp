#include "agent/SkillLoader.h"
#include "agent/ToolRegistry.h"
#include "tools/file_tool.h"
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace edu_schedule;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

int main() try {
    const auto root = std::filesystem::path(__FILE__).parent_path() / "r06" / "fixtures";
    SkillLoader loader(root);
    const auto selected = loader.selectSkills("r06_alpha", 1);
    check(selected.size() == 1 && selected.front().name == "alpha.md", "Wrong skill selected");
    ToolRegistry registry;
    registry.registerTool(std::make_unique<ReadFileTool>(root));
    registry.allowTool("read_file");
    const auto& skill = selected.front();
    const auto read = registry.execute("read_file", skill.name);
    check(read.success && read.message == skill.content, "Registry and loader disagree");
    check(!registry.execute("read_file", "../README.md").success, "Escaped fixture root");
    registry.denyTool("read_file");
    check(!registry.execute("read_file", skill.name).success, "Skill bypassed registry policy");
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
