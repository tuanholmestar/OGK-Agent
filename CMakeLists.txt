cmake_minimum_required(VERSION 3.20)

project(OGK-Agent LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Git commit for provenance (configure-time)
if(EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND git rev-parse HEAD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE OGK_GIT_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
else()
    set(OGK_GIT_COMMIT "")
endif()

# Compiler options
add_library(ogk_agent_options INTERFACE)
target_compile_features(ogk_agent_options INTERFACE cxx_std_23)
if(OGK_GIT_COMMIT)
    target_compile_definitions(ogk_agent_options INTERFACE OGK_GIT_COMMIT="${OGK_GIT_COMMIT}")
endif()

# JSON dependency
find_package(nlohmann_json 3.11.3 CONFIG QUIET)

if(NOT nlohmann_json_FOUND)
    include(FetchContent)

    FetchContent_Declare(
        nlohmann_json
        GIT_REPOSITORY https://github.com/nlohmann/json.git
        GIT_TAG v3.11.3
        GIT_SHALLOW TRUE
    )

    FetchContent_MakeAvailable(nlohmann_json)
endif()

# HTTP dependency
find_package(CURL REQUIRED)

# SQLite dependency
find_package(SQLite3 REQUIRED)

# vcpkg's sqlite3 port provides SQLite3::SQLite3; the code references
# SQLite::SQLite3. Create a compatibility alias on Windows where needed.
if(WIN32 AND TARGET SQLite3::SQLite3 AND NOT TARGET SQLite::SQLite3)
    add_library(SQLite::SQLite3 ALIAS SQLite3::SQLite3)
endif()

# Main library
add_library(ogk_agent
    src/env/native_environment.cpp
    src/infrastructure/curl_http_client.cpp
    src/infrastructure/http_client.cpp
    src/infrastructure/sqlite_memory_store.cpp
    src/llm/llm_errors.cpp
    src/llm/ollama_client.cpp
    src/skills/skill_front_matter_parser.cpp
    src/skills/skill_injector.cpp
    src/skills/skill_loader.cpp
    src/skills/skill_selector.cpp
    src/tools/tool_error.cpp
    src/tools/calculator_tool.cpp
    src/tools/clarify_tool.cpp
    src/tools/exec_tool.cpp    src/tools/read_file_tool.cpp
    src/tools/memory_tool.cpp
    src/tools/json_schema_validator.cpp
    src/tools/tool_policy.cpp
    src/tools/tool_registry.cpp
    src/tools/tool_result.cpp
    src/tools/tool_result_serializer.cpp
    src/tools/todo_list_tool.cpp
    src/tools/vision_analyze_tool.cpp
    src/tools/web_search_tool.cpp
    src/tools/write_file_tool.cpp
    src/tools/loop_detector.cpp
    src/agent/agent_config.cpp
    src/agent/tool_mapping.cpp
    src/agent/agent_loop.cpp
    src/harness/task_definition.cpp
    src/harness/evaluator.cpp
    src/harness/trajectory.cpp
    src/harness/harness_runner.cpp
    src/harness/batch_runner.cpp
    src/harness/comparison.cpp
    src/harness/benchmark_history.cpp
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(ogk_agent
        PRIVATE
            src/env/native_environment_linux.cpp
    )
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    target_sources(ogk_agent
        PRIVATE
            src/env/native_environment_windows.cpp
    )
endif()

target_include_directories(ogk_agent
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(ogk_agent
    PUBLIC
        nlohmann_json::nlohmann_json
    PRIVATE
        CURL::libcurl
        SQLite::SQLite3
        ogk_agent_options
)

if(WIN32)
    target_compile_definitions(ogk_agent_options INTERFACE NOMINMAX)
    target_link_libraries(ogk_agent PRIVATE ntdll)
endif()

# Testing
include(CTest)

option(OGK_BUILD_EXAMPLES "Build benchmark examples" OFF)
if(OGK_BUILD_EXAMPLES)
    add_executable(ogk_phase5_benchmark
        examples/phase5_benchmark.cpp
    )
    target_link_libraries(ogk_phase5_benchmark
        PRIVATE
            ogk_agent
    )

    add_executable(ogk_benchmark
        examples/benchmark.cpp
    )
    target_link_libraries(ogk_benchmark
        PRIVATE
            ogk_agent
    )

    # WP6.4 regression comparison tool
    add_executable(ogk_compare
        tools/ogk_compare.cpp
    )
    target_link_libraries(ogk_compare
        PRIVATE
            ogk_agent
    )

    # WP6.5 benchmark history / dashboard / CI interface
    add_executable(ogk_history
        tools/ogk_history.cpp
    )
    target_link_libraries(ogk_history
        PRIVATE
            ogk_agent
    )
endif()

if(BUILD_TESTING)

    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    # Unit Tests
    add_executable(ogk_unit_tests
        tests/unit_tests.cpp
    )

    target_link_libraries(ogk_unit_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_unit_tests
        COMMAND ogk_unit_tests
    )

    # AgentLoop Tests
    add_executable(ogk_agent_loop_tests
        tests/agent_loop_tests.cpp
    )

    target_link_libraries(ogk_agent_loop_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_agent_loop_tests
        COMMAND ogk_agent_loop_tests
    )

    # LoopDetector Tests
    add_executable(ogk_loop_detector_tests
        tests/loop_detector_tests.cpp
    )

    target_link_libraries(ogk_loop_detector_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_loop_detector_tests
        COMMAND ogk_loop_detector_tests
    )

    # ExecTool Tests (FakeEnvironment; runs on every platform)
    add_executable(ogk_exec_tool_tests
        tests/exec_tool_tests.cpp
    )

    target_link_libraries(ogk_exec_tool_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_exec_tool_tests
        COMMAND ogk_exec_tool_tests
    )

    # Harness Tests (Phase 5 + WP6.2)
    add_executable(ogk_harness_tests
        tests/harness_tests.cpp
    )

    target_link_libraries(ogk_harness_tests
        PRIVATE
            ogk_agent
    )

    target_compile_definitions(ogk_harness_tests
        PRIVATE
            OGK_TEST_DATASET_DIR="${CMAKE_SOURCE_DIR}"
    )

    add_test(
        NAME ogk_harness_tests
        COMMAND ogk_harness_tests
    )

    # WP6.4 Regression Comparison Tests
    add_executable(ogk_comparison_tests
        tests/comparison_tests.cpp
    )

    target_link_libraries(ogk_comparison_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_comparison_tests
        COMMAND ogk_comparison_tests
    )

    if(OGK_BUILD_EXAMPLES)
        add_test(
            NAME ogk_compare_cli_tests
            COMMAND
                ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_compare_tests.py
                $<TARGET_FILE:ogk_compare>
        )
        add_test(
            NAME ogk_history_cli_tests
            COMMAND
                ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_history_tests.py
                $<TARGET_FILE:ogk_history>
        )
    endif()

    # WP6.5 Benchmark History Tests
    add_executable(ogk_history_tests
        tests/history_tests.cpp
    )

    target_link_libraries(ogk_history_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_history_tests
        COMMAND ogk_history_tests
    )

    # Harness HTTP Integration Tests (WP6.1: BatchRunner over real mock HTTP)
    add_executable(ogk_harness_integration_tests
        tests/harness_integration_tests.cpp
    )

    target_link_libraries(ogk_harness_integration_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_harness_integration_tests
        COMMAND
            ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_integration_tests.py
            $<TARGET_FILE:ogk_harness_integration_tests>
    )

    # MemoryStore Tests
    add_executable(ogk_memory_store_tests
        tests/memory_store_tests.cpp
    )

    target_link_libraries(ogk_memory_store_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_memory_store_tests
        COMMAND ogk_memory_store_tests
    )


    # HTTP Integration Tests
    add_executable(ogk_integration_tests
        tests/ollama_client_integration_tests.cpp
    )

    target_link_libraries(ogk_integration_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_integration_tests
        COMMAND
            ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_integration_tests.py
            $<TARGET_FILE:ogk_integration_tests>
    )

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(ogk_native_environment_linux_tests
            tests/native_environment_linux_tests.cpp
        )

        target_link_libraries(ogk_native_environment_linux_tests
            PRIVATE
                ogk_agent
        )

        add_test(
            NAME ogk_native_environment_linux_tests
            COMMAND ogk_native_environment_linux_tests
        )
    endif()

    if(WIN32)
        add_executable(ogk_native_environment_windows_tests
            tests/native_environment_windows_tests.cpp
        )

        target_link_libraries(ogk_native_environment_windows_tests
            PRIVATE
                ogk_agent
        )

        add_executable(ogk_windows_helper
            tests/windows_helper.cpp
        )
        if(MINGW OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_link_options(ogk_windows_helper PRIVATE -municode -static-libgcc -static-libstdc++)
            # Copy required runtime DLLs next to the helper so Windows can find them
            add_custom_command(TARGET ogk_windows_helper POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "C:/msys64/ucrt64/bin/libwinpthread-1.dll"
                    $<TARGET_FILE_DIR:ogk_windows_helper>
                COMMENT "Copying MSYS2 runtime DLLs next to helper executable"
            )
        endif()
        add_dependencies(ogk_native_environment_windows_tests ogk_windows_helper)
        add_dependencies(ogk_exec_tool_tests ogk_windows_helper)

        add_test(
            NAME ogk_native_environment_windows_tests
            COMMAND ogk_native_environment_windows_tests
        )
    endif()

endif()
