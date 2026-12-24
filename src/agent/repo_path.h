#pragma once

#include <cstdlib>
#include <filesystem>

namespace edu_schedule {

enum class RepoPathFallback { Relative, ExecutableDirectory };

// Search the explicit repo root, then the executable, working, and source directories.
inline std::filesystem::path find_repo_resource(
    const char* executable, const std::filesystem::path& relative, bool want_directory,
    const std::filesystem::path& source_directory, RepoPathFallback fallback) {
    std::error_code error;
    const auto matches = [&](const std::filesystem::path& candidate) {
        error.clear();
        return want_directory ? std::filesystem::is_directory(candidate, error)
                              : std::filesystem::is_regular_file(candidate, error);
    };
    const auto search_up = [&](std::filesystem::path directory) -> std::filesystem::path {
        while (!directory.empty()) {
            const auto candidate = directory / relative;
            if (matches(candidate)) return candidate;
            const auto parent = directory.parent_path();
            if (parent == directory) break;
            directory = parent;
        }
        return {};
    };

    if (const char* root = std::getenv("EDUSCHEDULE_REPO_ROOT"); root && *root) {
        const auto candidate = std::filesystem::path(root) / relative;
        if (matches(candidate)) return candidate;
    }
    const auto executable_directory = std::filesystem::absolute(executable, error).parent_path();
    if (!error) {
        if (auto found = search_up(executable_directory); !found.empty()) return found;
    }
    const auto working_directory = std::filesystem::current_path(error);
    if (!error) {
        if (auto found = search_up(working_directory); !found.empty()) return found;
    }
    if (auto found = search_up(source_directory); !found.empty()) return found;

    return fallback == RepoPathFallback::ExecutableDirectory && !executable_directory.empty()
        ? executable_directory / relative
        : relative;
}

} // namespace edu_schedule
