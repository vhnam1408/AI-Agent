cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(r06_verification LANGUAGES CXX)
endif()
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
enable_testing()
get_filename_component(REPO "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
add_executable(r06_test r06_test.cpp)
if(TARGET agent_core)
    target_link_libraries(r06_test PRIVATE agent_core)
else()
    target_sources(r06_test PRIVATE
        "${REPO}/src/agent/agent_loop.cpp"
        "${REPO}/src/agent/SkillLoader.cpp"
        "${REPO}/src/agent/tool_registry.cpp"
        "${REPO}/src/client/tool_parser.cpp")
endif()
target_include_directories(r06_test PRIVATE "${REPO}/include" "${REPO}/src")
target_compile_definitions(r06_test PRIVATE R06_SOURCE_DIR="${REPO}")
add_test(NAME r06_deterministic COMMAND r06_test "${CMAKE_BINARY_DIR}/r06-results.json")
