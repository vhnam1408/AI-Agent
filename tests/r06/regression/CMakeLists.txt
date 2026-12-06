cmake_minimum_required(VERSION 3.20)
project(r06_available_regression LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
get_filename_component(REPO "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
# Build the unchanged product targets without entering the broken root test list.
# This is a named partial regression suite, never a substitute for root CTest.
set(BUILD_TESTING OFF CACHE BOOL "Root test registration is audited separately" FORCE)
add_subdirectory("${REPO}" "${CMAKE_BINARY_DIR}/product" EXCLUDE_FROM_ALL)
enable_testing()
add_subdirectory("${REPO}/tests/r06" "${CMAKE_BINARY_DIR}/r06")
add_executable(r06_agent_contract "${REPO}/tests/agent_contract_test.cpp")
target_link_libraries(r06_agent_contract PRIVATE agent_core)
add_test(NAME available_agent_contract COMMAND r06_agent_contract)
add_executable(r06_agent_foundation "${REPO}/tests/agent_foundation_test.cpp"
    "${REPO}/src/models/Task.cpp" "${REPO}/src/models/TaskRepository.cpp")
target_link_libraries(r06_agent_foundation PRIVATE agent_core)
add_test(NAME available_agent_foundation COMMAND r06_agent_foundation)
add_executable(r06_task025 "${REPO}/tests/task025/agent_loop_test.cpp"
    "${REPO}/src/harness/trajectory.cpp")
target_link_libraries(r06_task025 PRIVATE agent_core scheduler_core)
add_test(NAME available_task025 COMMAND r06_task025 "${CMAKE_BINARY_DIR}/task025-results.json")
add_executable(r06_harness "${REPO}/tests/harness_contract_test.cpp"
    "${REPO}/src/harness/trajectory.cpp")
target_link_libraries(r06_harness PRIVATE agent_core)
add_test(NAME available_harness COMMAND r06_harness)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_libraries(r06_task025 PRIVATE stdc++exp)
    target_link_libraries(r06_harness PRIVATE stdc++exp)
endif()
add_executable(r06_core03 "${REPO}/tests/core03_agent_integration_test.cpp"
    "${REPO}/src/models/Task.cpp" "${REPO}/src/models/TaskRepository.cpp")
target_link_libraries(r06_core03 PRIVATE agent_core scheduler_core)
add_test(NAME available_core03_agent COMMAND r06_core03)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME r05_cli COMMAND "${Python3_EXECUTABLE}"
    "${REPO}/tests/r05/cli_test.py" $<TARGET_FILE:ai_agent>
    "${CMAKE_BINARY_DIR}/r05-results.json")
set_tests_properties(r05_cli PROPERTIES TIMEOUT 180)
add_custom_target(r06_cli_dependency ALL DEPENDS ai_agent)
add_test(NAME available_task025_http COMMAND "${Python3_EXECUTABLE}"
    "${REPO}/tests/task025/agent_http_test.py" $<TARGET_FILE:ai_agent>
    "${CMAKE_BINARY_DIR}/task025-http-results.json")
set_tests_properties(available_task025_http PROPERTIES TIMEOUT 90)
add_test(NAME r06_cli_skill_paths COMMAND "${Python3_EXECUTABLE}"
    "${REPO}/tests/r06/cli_skill_test.py" $<TARGET_FILE:ai_agent>
    "${CMAKE_BINARY_DIR}/cli-skill-results.json")
set_tests_properties(r06_cli_skill_paths PROPERTIES TIMEOUT 90)
