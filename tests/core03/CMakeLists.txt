cmake_minimum_required(VERSION 3.30)
project(core03_offline LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

# Standalone CORE-03 build: no LLM, CURL, SQLite or external test framework.
add_library(core03_core STATIC
    "${REPO_ROOT}/src/scheduler/scheduler.cpp"
    "${REPO_ROOT}/src/scheduler/constraint_validator.cpp"
    "${REPO_ROOT}/src/scheduler/priority_strategy.cpp"
    "${REPO_ROOT}/src/tools/dependency_dag.cpp"
    "${REPO_ROOT}/src/tools/ScheduleSolverTool.cpp"
    "${REPO_ROOT}/src/tools/ConflictCheckerTool.cpp"
    "${REPO_ROOT}/src/agent/tool_registry.cpp"
)
set_property(TARGET core03_core PROPERTY CXX_STANDARD 26)
target_include_directories(core03_core PUBLIC
    "${REPO_ROOT}/src" "${REPO_ROOT}/include")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(core03_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
foreach(test_name IN ITEMS scheduler_test constraint_validator_test recovery_test
                           schedule_solver_tool_test conflict_checker_tool_test)
    add_executable(${test_name} "${REPO_ROOT}/tests/${test_name}.cpp")
    target_link_libraries(${test_name} PRIVATE core03_core)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

add_executable(core03_demo "${REPO_ROOT}/tests/core03_demo.cpp"
    "${REPO_ROOT}/src/models/Task.cpp"
    "${REPO_ROOT}/src/models/TaskRepository.cpp")
target_link_libraries(core03_demo PRIVATE core03_core)
add_test(NAME core03_demo COMMAND core03_demo
    "${CMAKE_CURRENT_BINARY_DIR}/demo_artifacts")

# Real AgentLoop and JSON parser; only the LLM response is scripted.
add_library(core03_agent STATIC
    "${REPO_ROOT}/src/agent/agent_loop.cpp"
    "${REPO_ROOT}/src/agent/SkillLoader.cpp"
    "${REPO_ROOT}/src/client/tool_parser.cpp")
target_link_libraries(core03_agent PUBLIC core03_core)
add_executable(core03_agent_integration_test
    "${REPO_ROOT}/tests/core03_agent_integration_test.cpp"
    "${REPO_ROOT}/src/models/Task.cpp"
    "${REPO_ROOT}/src/models/TaskRepository.cpp")
target_link_libraries(core03_agent_integration_test PRIVATE core03_agent)
add_test(NAME core03_agent_integration_test COMMAND core03_agent_integration_test)
