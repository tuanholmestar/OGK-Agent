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

# Compiler-specific warning flags. GCC/Clang flags are never applied to MSVC
# and vice versa. The options interface is linked PUBLIC below so every target
# (library, tests, examples) receives a consistent warning set.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ogk_agent_options INTERFACE -Wall -Wextra -Wpedantic)
elseif(MSVC)
    target_compile_options(ogk_agent_options INTERFACE /W4)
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

# Prefer the non-deprecated SQLite3::SQLite3 target when available. Older
# CMake/FindSQLite3 provides SQLite::SQLite3; use that as a fallback.
if(TARGET SQLite3::SQLite3)
    set(OGK_SQLITE_TARGET SQLite3::SQLite3)
elseif(TARGET SQLite::SQLite3)
    set(OGK_SQLITE_TARGET SQLite::SQLite3)
else()
    message(FATAL_ERROR "SQLite3 target not found")
endif()

# Main library
add_library(ogk_agent
    src/env/native_environment.cpp
    src/infrastructure/curl_http_client.cpp
    src/infrastructure/http_client.cpp
    src/infrastructure/sqlite_memory_store.cpp
    src/llm/llm_errors.cpp
    src/llm/runtime_config.cpp
    src/llm/llm_probe.cpp
    src/llm/ollama_client.cpp
    src/llm/strata_client.cpp
    src/skills/skill_front_matter_parser.cpp
    src/skills/skill_injector.cpp
    src/skills/skill_loader.cpp
    src/skills/skill_selector.cpp
    src/tools/tool_error.cpp
    src/tools/calculator_tool.cpp
    src/tools/clarify_tool.cpp
    src/tools/exec_tool.cpp
    src/tools/read_file_tool.cpp
    src/tools/memory_tool.cpp
    src/tools/json_schema_validator.cpp
    src/tools/tool_policy.cpp
    src/tools/tool_registry.cpp
    src/tools/tool_result.cpp
    src/tools/tool_result_serializer.cpp
    src/tools/todo_list_tool.cpp
    src/tools/datetime_tool.cpp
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
        ogk_agent_options
    PRIVATE
        CURL::libcurl
        ${OGK_SQLITE_TARGET}
)

if(WIN32)
    target_compile_definitions(ogk_agent_options INTERFACE NOMINMAX)
    target_link_libraries(ogk_agent PRIVATE ntdll)
endif()

# Testing
include(CTest)

# Independent C++26 (P2741R3) compile test. OFF by default: the framework
# stays C++23 and normal builds are unaffected. When ON, compiler support
# is probed in tests/cpp26/CMakeLists.txt before the target is exposed.
option(OGK_BUILD_CPP26_TEST "Build the independent C++26 P2741R3 compile test" OFF)
option(OGK_REQUIRE_CPP26_TEST "Fail configure if C++26 P2741R3 verification is unavailable" OFF)
if(OGK_REQUIRE_CPP26_TEST AND NOT OGK_BUILD_CPP26_TEST)
    message(FATAL_ERROR
        "OGK_REQUIRE_CPP26_TEST requires OGK_BUILD_CPP26_TEST=ON")
endif()
if(OGK_BUILD_CPP26_TEST)
    add_subdirectory(tests/cpp26)
    if(TARGET ogk_cpp26_compile_test AND BUILD_TESTING)
        add_test(
            NAME ogk_cpp26_compile_test
            COMMAND ogk_cpp26_compile_test
        )
    endif()
endif()

option(OGK_BUILD_REAL_OLLAMA_TESTS "Build real Ollama integration tests (opt-in, requires OGK_REAL_OLLAMA=1)" OFF)
option(OGK_BUILD_REAL_CEREBRAS_TESTS "Build live Cerebras integration tests (opt-in, requires OGK_REAL_CEREBRAS=1 and a credential)" OFF)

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

    # Standalone connectivity probe (does not depend on the benchmark).
    add_executable(ogk_llm_probe
        examples/llm_probe.cpp
    )
    target_link_libraries(ogk_llm_probe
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

    # MSYS2 needs POSIX paths ("/d/a/..."), while CMake source/target paths on
    # Windows are Windows-style ("D:/a/..."). Detect MSYS2 either by a POSIX-style
    # Python interpreter or by the MSYSTEM environment (the CI configures/runs
    # under the msys2 shell). Convert Windows script paths to MSYS2 form so CTest
    # can open them. Under native Windows (MSVC) or plain Linux, paths are kept.
    set(ogk_msys_paths OFF)
    if(Python3_EXECUTABLE MATCHES "^/")
        set(ogk_msys_paths ON)
    elseif(DEFINED ENV{MSYSTEM} AND NOT "$ENV{MSYSTEM}" STREQUAL "")
        set(ogk_msys_paths ON)
    endif()

    if(ogk_msys_paths)
        function(ogk_to_msys_path out_var input_path)
            file(TO_CMAKE_PATH "${input_path}" _win_path)
            if(_win_path MATCHES "^([A-Za-z]):/(.*)$")
                string(TOLOWER "${CMAKE_MATCH_1}" _drive)
                set(${out_var} "/${_drive}/${CMAKE_MATCH_2}" PARENT_SCOPE)
            else()
                set(${out_var} "${input_path}" PARENT_SCOPE)
            endif()
        endfunction()
        ogk_to_msys_path(_COMPARE_PY ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_compare_tests.py)
        ogk_to_msys_path(_HISTORY_PY ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_history_tests.py)
        ogk_to_msys_path(_INTEGRATION_PY ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_integration_tests.py)
    else()
        set(_COMPARE_PY ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_compare_tests.py)
        set(_HISTORY_PY ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_history_tests.py)
        set(_INTEGRATION_PY ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_integration_tests.py)
    endif()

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

    # Runtime configuration and connectivity probe tests (mock HTTP only).
    add_executable(ogk_runtime_config_tests
        tests/runtime_config_tests.cpp
    )
    target_link_libraries(ogk_runtime_config_tests
        PRIVATE
            ogk_agent
    )
    add_test(
        NAME ogk_runtime_config_tests
        COMMAND ogk_runtime_config_tests
    )

    # LLM parser hardening tests (malformed/truncated payloads, empty content,
    # invalid tool calls, reasoning fields, HTTP errors).
    add_executable(ogk_llm_parser_tests
        tests/llm_parser_tests.cpp
    )
    target_link_libraries(ogk_llm_parser_tests
        PRIVATE
            ogk_agent
    )
    add_test(
        NAME ogk_llm_parser_tests
        COMMAND ogk_llm_parser_tests
    )

    # Ten explicit ReAct flows using the in-process MockLLMClient.
    add_executable(ogk_agent_loop_mock_tests
        tests/agent_loop_mock_tests.cpp
    )
    target_link_libraries(ogk_agent_loop_mock_tests
        PRIVATE
            ogk_agent
    )
    add_test(
        NAME ogk_agent_loop_mock_tests
        COMMAND ogk_agent_loop_mock_tests
    )

    # DateTime tool used by the benchmark time-retrieval task.
    add_executable(ogk_datetime_tool_tests
        tests/datetime_tool_tests.cpp
    )
    target_link_libraries(ogk_datetime_tool_tests
        PRIVATE
            ogk_agent
    )
    add_test(
        NAME ogk_datetime_tool_tests
        COMMAND ogk_datetime_tool_tests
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
                ${_COMPARE_PY}
                $<TARGET_FILE:ogk_compare>
        )
        add_test(
            NAME ogk_history_cli_tests
            COMMAND
                ${Python3_EXECUTABLE}
                ${_HISTORY_PY}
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
            ${_INTEGRATION_PY}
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
            ${_INTEGRATION_PY}
            $<TARGET_FILE:ogk_integration_tests>
    )

    # Strata (OpenAI-compatible) HTTP Integration Tests
    add_executable(ogk_strata_integration_tests
        tests/strata_client_integration_tests.cpp
    )

    target_link_libraries(ogk_strata_integration_tests
        PRIVATE
            ogk_agent
    )

    add_test(
        NAME ogk_strata_integration_tests
        COMMAND
            ${Python3_EXECUTABLE}
            ${_INTEGRATION_PY}
            $<TARGET_FILE:ogk_strata_integration_tests>
    )

    # Real Ollama integration tests (opt-in: OGK_BUILD_REAL_OLLAMA_TESTS=ON).
    # These connect to a real Ollama server and are controlled at runtime by
    # the OGK_REAL_OLLAMA environment variable. When disabled, the test
    # executable returns exit code 77, which CTest maps to SKIPPED via
    # SKIP_RETURN_CODE 77. When enabled, exit 0 means all tests passed,
    # nonzero means at least one test failed. Never mandatory in CI.
    if(OGK_BUILD_REAL_OLLAMA_TESTS)
        add_executable(ogk_real_ollama_tests
            tests/real/real_ollama_tests.cpp
        )

        target_link_libraries(ogk_real_ollama_tests
            PRIVATE
                ogk_agent
        )

        add_test(
            NAME ogk_real_ollama_tests
            COMMAND $<TARGET_FILE:ogk_real_ollama_tests>
        )

        set_tests_properties(ogk_real_ollama_tests PROPERTIES
            SKIP_RETURN_CODE 77
        )
    endif()

    # Live Cerebras integration tests (opt-in: OGK_BUILD_REAL_CEREBRAS_TESTS=ON).
    # Opt-in only, never mandatory in CI, and skips (exit 77) unless
    # OGK_REAL_CEREBRAS=1 and a credential/endpoint are configured. Requires a
    # verified Cerebras contract before a real run.
    if(OGK_BUILD_REAL_CEREBRAS_TESTS)
        add_executable(ogk_real_cerebras_tests
            tests/real/real_cerebras_tests.cpp
        )

        target_link_libraries(ogk_real_cerebras_tests
            PRIVATE
                ogk_agent
        )

        add_test(
            NAME ogk_real_cerebras_tests
            COMMAND $<TARGET_FILE:ogk_real_cerebras_tests>
        )

        set_tests_properties(ogk_real_cerebras_tests PROPERTIES
            SKIP_RETURN_CODE 77
        )
    endif()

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
            # Locate the MSYS2 runtime DLL next to the C++ compiler instead of
            # hardcoding an install path (works for any MSYS2/MinGW location).
            # The required runtime dependency is still copied next to the helper.
            get_filename_component(_ogk_runtime_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
            set(_ogk_winpthread_dll "${_ogk_runtime_bin}/libwinpthread-1.dll")
            if(EXISTS "${_ogk_winpthread_dll}")
                add_custom_command(TARGET ogk_windows_helper POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${_ogk_winpthread_dll}"
                        $<TARGET_FILE_DIR:ogk_windows_helper>
                    COMMENT "Copying MSYS2 runtime DLL next to helper executable"
                )
            else()
                message(WARNING
                    "MSYS2 runtime DLL not found at ${_ogk_winpthread_dll}; "
                    "ogk_windows_helper may fail to start with STATUS_DLL_NOT_FOUND")
            endif()
        endif()
        add_dependencies(ogk_native_environment_windows_tests ogk_windows_helper)
        add_dependencies(ogk_exec_tool_tests ogk_windows_helper)

        add_test(
            NAME ogk_native_environment_windows_tests
            COMMAND ogk_native_environment_windows_tests
        )
    endif()

endif()
