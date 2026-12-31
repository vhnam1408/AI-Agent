cmake_minimum_required(VERSION 3.30)

# ══════════════════════════════════════════════════════════════════════════════
# Project: EduSchedule-Agent (Milestone G1: Architecture Freeze - TASK-05)
# ══════════════════════════════════════════════════════════════════════════════
project(
    ai_agent
    VERSION     1.0.0
    DESCRIPTION "EduSchedule-Agent: Milestone G1 - Architecture Freeze (TASK-05)"
    LANGUAGES   CXX
)

# ══════════════════════════════════════════════════════════════════════════════
# C++ Standard — C++23 (Backward-compatible with C++20)
# ══════════════════════════════════════════════════════════════════════════════
set(CMAKE_CXX_STANDARD          23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS        OFF)

# TASK-09 dùng std::expected. Báo sớm nếu compiler/thư viện C++ còn quá cũ.
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <expected>
int main() { std::expected<int, int> result = 1; return result.value() - 1; }"
    HAS_STD_EXPECTED)
if(NOT HAS_STD_EXPECTED)
    message(FATAL_ERROR "TASK-09 requires a compiler and standard library supporting C++23 std::expected.")
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# MSYS2 / UCRT64 prefix paths on Windows
if(WIN32)
    if(EXISTS "C:/msys64/ucrt64")
        list(APPEND CMAKE_PREFIX_PATH "C:/msys64/ucrt64")
    endif()
    if(EXISTS "C:/msys64/mingw64")
        list(APPEND CMAKE_PREFIX_PATH "C:/msys64/mingw64")
    endif()
endif()

# ══════════════════════════════════════════════════════════════════════════════
# Dependencies: CURL & SQLite3
# ══════════════════════════════════════════════════════════════════════════════
find_package(CURL REQUIRED)
find_package(SQLite3 QUIET)

# ══════════════════════════════════════════════════════════════════════════════
# Include Directories: include/ and src/
# ══════════════════════════════════════════════════════════════════════════════
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CURL_INCLUDE_DIRS}
)

if(SQLite3_FOUND)
    include_directories(${SQLite3_INCLUDE_DIRS})
endif()

# ══════════════════════════════════════════════════════════════════════════════
# Executable Target: ai_agent
# ══════════════════════════════════════════════════════════════════════════════
# Khung Agent dùng chung cho chương trình và kiểm thử mock (không cần Ollama).
add_library(agent_core STATIC
    src/agent/agent_loop.cpp
    src/agent/tool_registry.cpp
    src/agent/SkillLoader.cpp
    src/client/tool_parser.cpp
)
target_include_directories(agent_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# TASK-15: thuật toán phân bổ lịch, validator và chiến lược ưu tiên.
add_library(scheduler_core STATIC
    src/scheduler/priority_strategy.cpp
    src/scheduler/constraint_validator.cpp
    src/scheduler/scheduler.cpp
    src/tools/dependency_dag.cpp
    src/tools/ScheduleSolverTool.cpp
    src/tools/ConflictCheckerTool.cpp
)
set_property(TARGET scheduler_core PROPERTY CXX_STANDARD 26)
target_include_directories(scheduler_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

add_executable(ai_agent
    src/main.cpp
    src/agent/api_cli.cpp
    src/agent/agent_cli.cpp
    src/agent/schedule_cli.cpp
    src/agent/deadline_extractor.cpp
    src/agent/deadline_confirmation.cpp
    src/models/Task.cpp
    src/models/TaskRepository.cpp
    src/tools/calculator_tool.cpp
    src/client/ollama_client.cpp
)

target_link_libraries(ai_agent PRIVATE
    agent_core
    scheduler_core
    CURL::libcurl
)

if(SQLite3_FOUND)
    target_sources(ai_agent PRIVATE
        src/models/sqlite_task_repository.cpp
        src/tools/exec_tool.cpp
        src/tools/file_tool.cpp
        src/tools/memory_tool.cpp
        src/tools/task_decomposer.cpp
        src/tools/task_management_tool.cpp
        src/tools/web_search_tool.cpp
        src/tools/TaskLookupTool.cpp
        src/tools/ics_exporter_tool.cpp
        src/harness/trajectory.cpp
    )
    target_compile_definitions(ai_agent PRIVATE EDUSCHEDULE_HAS_SQLITE=1)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_libraries(ai_agent PRIVATE stdc++exp)
    endif()
    if(TARGET SQLite3::SQLite3)
        target_link_libraries(ai_agent PRIVATE SQLite3::SQLite3)
    elseif(TARGET SQLite::SQLite3)
        target_link_libraries(ai_agent PRIVATE SQLite::SQLite3)
    endif()
endif()

if(WIN32)
    target_link_libraries(ai_agent PRIVATE
        shell32
        ws2_32
        wldap32
        crypt32
    )
endif()

# ══════════════════════════════════════════════════════════════════════════════
# Tên chạy cũ; Windows có đuôi .exe, Linux/Kaggle không có đuôi.
# ══════════════════════════════════════════════════════════════════════════════
add_custom_command(TARGET ai_agent POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:ai_agent>
    ${CMAKE_BINARY_DIR}/edu_schedule_poc${CMAKE_EXECUTABLE_SUFFIX}
    COMMENT "Generating edu_schedule_poc alias"
)

# Standalone benchmark CLI, also available with BUILD_TESTING=OFF.
add_executable(run_eval
    benchmark/run_eval.cpp
    src/agent/agent_cli.cpp
    src/agent/schedule_cli.cpp
    src/agent/deadline_extractor.cpp
    src/agent/deadline_confirmation.cpp
    src/tools/calculator_tool.cpp
    src/tools/exec_tool.cpp
    src/tools/web_search_tool.cpp
    src/tools/memory_tool.cpp
    src/tools/ics_exporter_tool.cpp
    src/tools/task_decomposer.cpp
    src/tools/task_management_tool.cpp
    src/tools/TaskLookupTool.cpp
    src/harness/trajectory.cpp
    src/client/ollama_client.cpp
    src/tools/file_tool.cpp
    src/models/Task.cpp
    src/models/TaskRepository.cpp
    src/models/sqlite_task_repository.cpp
)
if(NOT SQLite3_FOUND)
    find_package(SQLite3 REQUIRED)
endif()
target_compile_definitions(run_eval PRIVATE EDUSCHEDULE_HAS_SQLITE=1)
target_link_libraries(run_eval PRIVATE agent_core scheduler_core CURL::libcurl SQLite::SQLite3)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_libraries(run_eval PRIVATE stdc++exp)
endif()
if(WIN32)
    target_link_libraries(run_eval PRIVATE ws2_32 wldap32 crypt32)
endif()

# Kiểm thử Client TASK-01; giữ nguyên cấu hình build của các task đã có.
include(CTest)
# Allow the CLI regression to run independently of unrelated test targets.
if(TARGET SQLite::SQLite3 AND SQLite3_FOUND)
    add_executable(r19_fixture tests/r19/fixture.cpp src/models/sqlite_task_repository.cpp src/models/Task.cpp)
    target_link_libraries(r19_fixture PRIVATE agent_core SQLite::SQLite3)
    if(NOT BUILD_TESTING)
        set_target_properties(r19_fixture PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
endif()
if(BUILD_TESTING)
    # Nạp target parser/client và đăng ký các test TASK-013 vào CTest của dự án.
    add_subdirectory(tests/task013)

    add_executable(agent_contract_test tests/agent_contract_test.cpp)
    target_link_libraries(agent_contract_test PRIVATE agent_core)
    add_test(NAME agent_contract COMMAND agent_contract_test)

    add_executable(calculator_tool_test
        tests/calculator_tool_test.cpp
        src/tools/calculator_tool.cpp
    )
    target_link_libraries(calculator_tool_test PRIVATE agent_core)
    add_test(NAME calculator_tool COMMAND calculator_tool_test)

    # Agent nền tảng: LLM/Tool giả; ghép Registry và InMemoryTaskRepository hiện có.
    add_executable(agent_foundation_test
        tests/agent_foundation_test.cpp
        src/models/TaskRepository.cpp
        src/models/Task.cpp
    )
    target_link_libraries(agent_foundation_test PRIVATE agent_core)
    add_test(NAME agent_foundation COMMAND agent_foundation_test)

    # TASK-025: kiểm vòng lặp thật với parser JSON thật và dependency giả.
    add_executable(task025_test tests/task025/agent_loop_test.cpp src/harness/trajectory.cpp)
    target_link_libraries(task025_test PRIVATE agent_core scheduler_core)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_libraries(task025_test PRIVATE stdc++exp)
    endif()
    add_test(NAME task025_unit COMMAND task025_test "${CMAKE_BINARY_DIR}/task025_unit_results.json")

    add_executable(scheduler_test tests/scheduler_test.cpp)
    target_link_libraries(scheduler_test PRIVATE scheduler_core)
    add_test(NAME scheduler COMMAND scheduler_test)

    add_executable(constraint_validator_test tests/constraint_validator_test.cpp)
    target_link_libraries(constraint_validator_test PRIVATE scheduler_core)
    add_test(NAME constraint_validator COMMAND constraint_validator_test)

    add_executable(recovery_test tests/recovery_test.cpp)
    target_link_libraries(recovery_test PRIVATE scheduler_core)
    add_test(NAME recovery COMMAND recovery_test)

    add_executable(core03_demo tests/core03_demo.cpp
        src/models/Task.cpp src/models/TaskRepository.cpp)
    target_link_libraries(core03_demo PRIVATE agent_core scheduler_core)
    add_test(NAME core03_demo COMMAND core03_demo
        "${CMAKE_CURRENT_BINARY_DIR}/core03_demo_artifacts")

    add_executable(core03_agent_integration_test
        tests/core03_agent_integration_test.cpp
        src/models/Task.cpp src/models/TaskRepository.cpp)
    target_link_libraries(core03_agent_integration_test PRIVATE agent_core scheduler_core)
    add_test(NAME core03_agent_integration COMMAND core03_agent_integration_test)

    # TASK-23: Tool 6 và Tool 7 cùng dùng bản lịch xem trước qua Registry.
    add_executable(schedule_solver_tool_test tests/schedule_solver_tool_test.cpp)
    target_link_libraries(schedule_solver_tool_test PRIVATE agent_core scheduler_core)
    add_test(NAME schedule_solver_tool COMMAND schedule_solver_tool_test)

    # TASK-23: kiểm tra lịch hợp lệ, trùng giờ và điểm quá tải.
    add_executable(conflict_checker_tool_test tests/conflict_checker_tool_test.cpp)
    target_link_libraries(conflict_checker_tool_test PRIVATE agent_core scheduler_core)
    add_test(NAME conflict_checker_tool COMMAND conflict_checker_tool_test)

    add_executable(trajectory_ics_test
        tests/trajectory_ics_test.cpp
        src/harness/trajectory.cpp
    )
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_libraries(trajectory_ics_test PRIVATE stdc++exp)
    endif()
    add_test(NAME trajectory_ics COMMAND trajectory_ics_test)

    # CORE-04A: Harness đọc StepEvent thật của AgentLoop; LLM và Tool đều là bản giả.
    add_executable(harness_contract_test
        tests/harness_contract_test.cpp
        src/harness/trajectory.cpp
    )
    target_link_libraries(harness_contract_test PRIVATE agent_core)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_libraries(harness_contract_test PRIVATE stdc++exp)
    endif()
    add_test(NAME harness_contract COMMAND harness_contract_test)

    # CORE-04A: runner benchmark offline, xuất trajectory và eval_summary.json.
    add_test(NAME run_eval_offline COMMAND run_eval
        --tasks ${CMAKE_CURRENT_SOURCE_DIR}/benchmark/tasks.json
        --output ${CMAKE_BINARY_DIR}/run_eval_output)

    if(SQLite3_FOUND)
        add_executable(memory_tool_test
            tests/memory_tool_test.cpp
            src/tools/memory_tool.cpp
        )
        if(TARGET SQLite3::SQLite3)
            target_link_libraries(memory_tool_test PRIVATE SQLite3::SQLite3)
        elseif(TARGET SQLite::SQLite3)
            target_link_libraries(memory_tool_test PRIVATE SQLite::SQLite3)
        endif()
        add_test(NAME memory_tool COMMAND memory_tool_test)

        add_executable(sqlite_task_repository_test
            tests/sqlite_task_repository_test.cpp
            src/models/sqlite_task_repository.cpp
            src/models/Task.cpp
            src/tools/memory_tool.cpp
        )
        if(TARGET SQLite3::SQLite3)
            target_link_libraries(sqlite_task_repository_test PRIVATE SQLite3::SQLite3)
        elseif(TARGET SQLite::SQLite3)
            target_link_libraries(sqlite_task_repository_test PRIVATE SQLite::SQLite3)
        endif()
        add_test(NAME sqlite_task_repository COMMAND sqlite_task_repository_test)

        # R11: kiểm thử tích hợp SQLite (2 phiên) -> Scheduler -> ICS -> Trajectory.
        add_executable(r11_sqlite_ics_trajectory_test
            tests/r11_sqlite_ics_trajectory_test.cpp
            src/models/sqlite_task_repository.cpp
            src/models/Task.cpp
            src/tools/memory_tool.cpp
            src/tools/web_search_tool.cpp
            src/tools/ics_exporter_tool.cpp
            src/harness/trajectory.cpp
        )
        target_link_libraries(r11_sqlite_ics_trajectory_test PRIVATE
            agent_core
            scheduler_core
            CURL::libcurl
        )
        if(TARGET SQLite3::SQLite3)
            target_link_libraries(r11_sqlite_ics_trajectory_test PRIVATE SQLite3::SQLite3)
        elseif(TARGET SQLite::SQLite3)
            target_link_libraries(r11_sqlite_ics_trajectory_test PRIVATE SQLite::SQLite3)
        endif()
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_link_libraries(r11_sqlite_ics_trajectory_test PRIVATE stdc++exp)
        endif()
        add_test(
            NAME r11_sqlite_ics_trajectory
            COMMAND r11_sqlite_ics_trajectory_test
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        )
    endif()

    add_executable(web_search_tool_test
        tests/web_search_tool_test.cpp
        src/tools/web_search_tool.cpp
    )
    target_link_libraries(web_search_tool_test PRIVATE CURL::libcurl)
    if(WIN32)
        target_link_libraries(web_search_tool_test PRIVATE ws2_32)
    endif()
    add_test(NAME web_search_tool COMMAND web_search_tool_test)

    add_executable(ics_exporter_tool_test
        tests/ics_exporter_tool_test.cpp
        src/tools/ics_exporter_tool.cpp
        src/tools/web_search_tool.cpp
        src/harness/trajectory.cpp
    )
    target_link_libraries(ics_exporter_tool_test PRIVATE CURL::libcurl)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_libraries(ics_exporter_tool_test PRIVATE stdc++exp)
    endif()
    add_test(
        NAME ics_exporter_tool
        COMMAND ics_exporter_tool_test
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    )
    add_executable(task18_exec_dag_test
        tests/task18_exec_dag_test.cpp
        src/tools/exec_tool.cpp
        src/tools/dependency_dag.cpp
    )
    target_include_directories(task18_exec_dag_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    add_test(NAME task18_exec_dag COMMAND task18_exec_dag_test)

    add_executable(task22_decomposer_bootstrapper_test
        tests/task22_decomposer_bootstrapper_test.cpp
        src/tools/task_decomposer.cpp
        src/tools/dependency_dag.cpp
        src/models/Task.cpp
        src/models/TaskRepository.cpp
    )
    target_include_directories(task22_decomposer_bootstrapper_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    add_test(NAME task22_decomposer_bootstrapper COMMAND task22_decomposer_bootstrapper_test)

    add_executable(task26_tool_registry_repository_test
        tests/task26_tool_registry_repository_test.cpp
        src/agent/tool_registry.cpp
        src/tools/TaskLookupTool.cpp
        src/tools/task_management_tool.cpp
        src/tools/task_decomposer.cpp
        src/tools/dependency_dag.cpp
        src/models/Task.cpp
        src/models/TaskRepository.cpp
    )
    target_include_directories(task26_tool_registry_repository_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    add_test(NAME task26_tool_registry_repository COMMAND task26_tool_registry_repository_test)

    # TASK-30: kiểm thử luồng FileTool -> TaskRepository -> ScheduleSolverTool.
    add_executable(task30_file_repo_scheduler_integration_test
        tests/task30_file_repo_scheduler_integration_test.cpp
        src/tools/file_tool.cpp
        src/models/Task.cpp
        src/models/TaskRepository.cpp
    )
    target_link_libraries(task30_file_repo_scheduler_integration_test
        PRIVATE agent_core scheduler_core)
    add_test(
        NAME task30_file_repo_scheduler_integration
        COMMAND task30_file_repo_scheduler_integration_test)

    add_executable(core02_skill_loader_registry_test
        tests/core02_skill_loader_registry_test.cpp
        src/models/Task.cpp
        src/models/TaskRepository.cpp
        src/tools/file_tool.cpp
        src/tools/TaskLookupTool.cpp
        src/tools/task_management_tool.cpp
        src/tools/task_decomposer.cpp
        src/tools/dependency_dag.cpp
    )
    target_link_libraries(core02_skill_loader_registry_test PRIVATE agent_core)
    add_test(
        NAME core02_skill_loader_registry
        COMMAND core02_skill_loader_registry_test
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    )

    # R14: 4 benchmark dễ (tính, đọc, ghi, thời gian) + 5 core tools & 3 loại mở rộng trên ToolRegistry thật.
    if(SQLite3_FOUND)
        add_executable(r14_easy_benchmarks_and_tools_test
            tests/r14_easy_benchmarks_and_tools_test.cpp
            src/harness/trajectory.cpp
            src/models/Task.cpp
            src/models/TaskRepository.cpp
            src/tools/exec_tool.cpp
            src/tools/file_tool.cpp
            src/tools/web_search_tool.cpp
            src/tools/memory_tool.cpp
            src/tools/calculator_tool.cpp
            src/tools/TaskLookupTool.cpp
            src/tools/task_management_tool.cpp
            src/tools/task_decomposer.cpp
            src/tools/ics_exporter_tool.cpp
        )
        target_link_libraries(r14_easy_benchmarks_and_tools_test PRIVATE
            agent_core
            scheduler_core
            CURL::libcurl
        )
        if(TARGET SQLite3::SQLite3)
            target_link_libraries(r14_easy_benchmarks_and_tools_test PRIVATE SQLite3::SQLite3)
        elseif(TARGET SQLite::SQLite3)
            target_link_libraries(r14_easy_benchmarks_and_tools_test PRIVATE SQLite::SQLite3)
        endif()
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_link_libraries(r14_easy_benchmarks_and_tools_test PRIVATE stdc++exp)
        endif()
        add_test(
            NAME r14_easy_benchmarks_and_tools
            COMMAND r14_easy_benchmarks_and_tools_test
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        )
    endif()

    add_executable(ollama_client_smoke_test
        tests/ollama_client_smoke_test.cpp
        src/client/ollama_client.cpp
    )
    target_link_libraries(ollama_client_smoke_test PRIVATE CURL::libcurl)
    add_test(NAME ollama_client COMMAND ollama_client_smoke_test)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    add_subdirectory(tests/r06)
    if(Python3_Interpreter_FOUND)
        if(SQLite3_FOUND)
            add_test(NAME api_sqlite COMMAND ${Python3_EXECUTABLE} -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/api_sqlite_test.py" $<TARGET_FILE:ai_agent>)
            add_test(NAME schedule_regression COMMAND ${Python3_EXECUTABLE} -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_schedule_regression.py" $<TARGET_FILE:ai_agent> -v)
            add_test(NAME t11_calendar_api COMMAND ${Python3_EXECUTABLE} -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/t11_calendar_api_test.py" $<TARGET_FILE:ai_agent>)
    add_test(NAME ui_calendar_interaction COMMAND ${Python3_EXECUTABLE} -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_calendar_interaction_test.py" $<TARGET_FILE:ai_agent>)
            add_test(NAME calendar_constraint_feedback COMMAND ${Python3_EXECUTABLE} -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/calendar_constraint_feedback_test.py" $<TARGET_FILE:ai_agent>)
        endif()
        if(TARGET r19_fixture)
            add_test(NAME r19_cli COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/r19/cli_test.py"
                $<TARGET_FILE:ai_agent> $<TARGET_FILE:r19_fixture>)
        endif()
        add_test(NAME r05_cli COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/r05/cli_test.py"
            $<TARGET_FILE:ai_agent> "${CMAKE_BINARY_DIR}/r05-results.json")
        set_tests_properties(r05_cli PROPERTIES TIMEOUT 180)
        add_test(NAME r06_cli_skill_paths COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/r06/cli_skill_test.py"
            $<TARGET_FILE:ai_agent> "${CMAKE_BINARY_DIR}/cli-skill-results.json")
        set_tests_properties(r06_cli_skill_paths PROPERTIES TIMEOUT 90)
        add_test(NAME task025_http COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/task025/agent_http_test.py"
            $<TARGET_FILE:ai_agent> "${CMAKE_BINARY_DIR}/task025_http_results.json")
        set_tests_properties(task025_http PROPERTIES TIMEOUT 90)
        add_test(NAME ollama_http
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/ollama_http_test.py
                $<TARGET_FILE:ai_agent> $<TARGET_FILE:ollama_client_smoke_test>)
        add_test(NAME run_eval_cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_eval_cli_test.py
                $<TARGET_FILE:run_eval>
                ${CMAKE_CURRENT_SOURCE_DIR}/benchmark/tasks.json)
    endif()
endif()
