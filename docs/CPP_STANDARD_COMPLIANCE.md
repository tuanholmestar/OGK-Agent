# C++ Standards Compliance

This is the canonical C++ standards compliance document for OGK-Agent. The
previous path `docs/cpp-compliance.md` is a redirect to this file.

The OGK-Agent framework targets **C++23** project-wide
(`CMAKE_CXX_STANDARD 23`, `CMakeLists.txt`). C++26 is verified independently
through a dedicated compile-test target and never changes the framework
standard. See [ADR 0002](adr/0002-cpp-standard.md).

## Assignment minimums vs. verified count

| Standard | Minimum required | Verified features in this document |
|----------|------------------|------------------------------------|
| C++17    | 4                | 6                                  |
| C++20    | 2                | 3                                  |
| C++23    | 2                | 2                                  |
| C++26    | 1                | 1                                  |

Every feature below occurs in actual implementation or test code (not only in
comments or documentation) and is counted once, under its correct standard
version.

## Feature inventory

| Standard | Feature | Source file | Line | Evidence | Role |
|----------|---------|-------------|------|----------|------|
| C++17 | `std::optional` | `include/ogk/llm/message.hpp` | 36 | `std::optional<std::string> tool_name;` | Absent/present tool-call metadata on `Message` |
| C++17 | `std::variant` | `include/ogk/llm/message.hpp` | 27 | `using ContentPart = std::variant<TextContent, ImageContent>;` | Polymorphic message content parts |
| C++17 | `std::visit` | `src/llm/ollama_client.cpp` | 98 | `std::visit([&](const auto& item) { ... }, part);` | Serializes `ContentPart` text/image variants to Ollama JSON |
| C++17 | `if constexpr` | `src/llm/ollama_client.cpp` | 102 | `if constexpr (std::is_same_v<T, TextContent>)` | Compile-time branch inside the `std::visit` handler |
| C++17 | `std::filesystem` | `src/harness/trajectory.cpp` | 188 | `std::filesystem::create_directories(output_directory, ec);` | Creates trajectory output directories |
| C++17 | Structured bindings | `src/tools/tool_registry.cpp` | 45 | `for (const auto& [name, registered_tool] : tools_)` | Iterates registry entries in `get_definitions()` |
| C++11 (instructor-required) | `std::unique_ptr` | `include/ogk/tools/tool_registry.hpp` | 36 | `std::unique_ptr<Tool> tool;` (in `RegisteredTool`) | Exclusive Tool ownership in `ToolRegistry`; required by assignment |
| C++20 | `std::span` | `src/tools/vision_analyze_tool.cpp` | 24 | `using ByteSpan = std::span<const std::byte>;` | Non-owning byte views for image-format sniffing/CRC |
| C++20 | `std::string_view::starts_with` | `src/skills/skill_front_matter_parser.cpp` | 131 | `if (entry.starts_with("-"))` on a `std::string_view` | Detects YAML list items in skill front matter |
| C++20 | `std::map::contains` | `src/tools/tool_registry.cpp` | 22 | `if (tools_.contains(name))` | Duplicate Tool-name registration check (WP7.4) |
| C++23 | `std::string_view::contains` | `src/tools/exec_tool.cpp` | 35 | `return text.contains('\0');` | NUL-byte rejection in ExecTool input validation (WP7.4) |
| C++23 | `std::optional::transform` | `src/harness/batch_runner.cpp` | 43 | `value.transform([](double v) { return nlohmann::json(v); })` | Optional-to-JSON conversion of batch metrics (WP7.4; also lines 48, 53) |
| C++26 | P2741R3 user-generated `static_assert` message | `tests/cpp26/p2741_static_assert.cpp` | 7-10 | `static_assert(true, std::string_view{"OGK C++26 P2741R3"});` | Independent C++26 compile verification (WP7.4) |

Existing vs. newly introduced (WP7.4):

- Existing (pre-WP7.4): all C++17 rows except `std::unique_ptr` (C++11), `std::span`, `starts_with`.
- `std::unique_ptr` (C++11): used for exclusive ownership in `ToolRegistry`; also listed in the assignment's C++17 techniques section — counted separately as an instructor-required technique, not a C++17 language feature.
- Newly introduced (WP7.4): `std::map::contains`, `std::string_view::contains`,
  `std::optional::transform`, and the C++26 P2741R3 test. Each replaced an
  equivalent C++17/20 spelling (`find() != end()`, `find('\0') != npos`,
  `has_value() ? json(*v) : json(nullptr)`) with identical behavior; no public
  API changed.
- Not counted: `nlohmann::json::contains` (third-party API, not a C++23
  standard feature) and features mentioned only in comments/documentation.

## Compiler and standard-library support

| Feature | GCC / libstdc++ | Clang | MSVC STL |
|---------|-----------------|-------|----------|
| `std::span`, `starts_with` (C++20) | GCC 10+ | Clang 10+ | VS2022 |
| `std::map::contains` (C++20) | GCC 10+ | Clang 10+ | VS2019 16.10+ |
| `std::string_view::contains` (C++23, P1674R2) | GCC 13+ | Clang 16+ with libstdc++ 13+ / libc++ 17+ | VS2022 (recent STL) |
| `std::optional::transform` (C++23 monadic ops) | GCC 13+ | Clang 16+ with libstdc++ 13+ / libc++ 17+ | VS2022 (recent STL) |
| P2741R3 (C++26) | GCC 15+ in `-std=c++26`/`-std=c++2c` mode | Clang 17+ in `-std=c++2c` mode | Probed at configure time; target only exposed if it compiles |

Project CI compilers (Ubuntu 24.04 GCC 13, MSYS2 UCRT64 GCC, Windows MSVC)
satisfy the C++20/C++23 rows; CI results are recorded in the WP7.4 handover
report. The framework minimum therefore remains a C++23 compiler with a
C++23-capable standard library (GCC 13+/libstdc++ 13+, recent MSVC).

## C++26 verification (independent target)

- Source: `tests/cpp26/p2741_static_assert.cpp`
- Feature-test macro required: `__cpp_static_assert >= 202306L` (enforced in
  the source itself with `#error`, so a non-P2741R3 compiler cannot pass).
- CMake target: `ogk_cpp26_compile_test`, defined in the isolated subproject
  `tests/cpp26/CMakeLists.txt`. It does not link `ogk_agent` or
  `ogk_agent_options`, does not alter the parent `CMAKE_CXX_STANDARD`, and
  selects the standard with an explicit compile option (CMake 3.20 has no
  `CXX_STANDARD 26`). Support is probed with `check_cxx_source_compiles`
  before the target is created; with `-DOGK_REQUIRE_CPP26_TEST=ON` configure
  fails explicitly when verification is unavailable.
- Enable with: `-DOGK_BUILD_CPP26_TEST=ON` (plus
  `-DOGK_REQUIRE_CPP26_TEST=ON` to make it mandatory).

Direct compile command (Clang 18, as used in CI):

```sh
clang++-18 -std=c++2c -Wall -Wextra -Wpedantic -pedantic-errors \
  -c tests/cpp26/p2741_static_assert.cpp -o p2741_static_assert.o
clang++-18 -std=c++2c -E -dM -x c++ /dev/null | grep __cpp_static_assert
# Clang 18 in -std=c++2c mode defines __cpp_static_assert 202306L
# (P2741R3 is available in Clang 17+; see https://clang.llvm.org/cxx_status.html)
```

CMake verification with Clang 18:

```sh
cmake -S . -B build-cpp26 \
  -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
  -DBUILD_TESTING=ON -DOGK_BUILD_CPP26_TEST=ON -DOGK_REQUIRE_CPP26_TEST=ON
cmake --build build-cpp26 --target ogk_cpp26_compile_test
ctest --test-dir build-cpp26 -R ogk_cpp26_compile_test --output-on-failure
```

CI: the `cpp26-clang18` job in `.github/workflows/ci.yml` installs Clang 18
on Ubuntu 24.04, prints the compiler version, verifies the feature-test
macro, compiles the test directly, builds the CMake target, and runs it.
The C++23 framework jobs (Ubuntu, MSYS2 UCRT64, MSVC) are unchanged and do
not depend on C++26.

## Known limitations

- C++26 support is a compile-verification of one feature (P2741R3), not a
  claim that the framework builds as C++26.
- Clang 18 names the mode `-std=c++2c`; newer Clang/GCC accept `-std=c++26`
  as well. The CMake probe tries `-std=c++2c` first, then `-std=c++26`
  (MSVC: `/std:c++latest`).
- Older standard libraries (e.g. libstdc++ from GCC 12) lack the C++23
  library features above; the probe/target gating prevents silent misuse in
  the C++26 check, and CI guards the C++23 framework features.