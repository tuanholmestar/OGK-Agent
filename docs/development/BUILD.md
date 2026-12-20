# Build and Development Guide

This guide covers the current C++23 framework, the independent C++26
verification target, tests, and live (opt-in) integration. CI is the
authoritative execution environment; see `docs/final-qa-report.md` and
`docs/development/IMPLEMENTATION_STATUS.md`.

## Requirements

- CMake 3.20 or newer (CI uses the runner-provided CMake; local builds may
  use a newer CMake).
- A C++23 compiler/standard library with the required library features:
  - GCC 13+ / Clang 16+ with a C++23-capable standard library (libstdc++ 13+,
    libc++ 17+), or a recent MSVC with the C++23 STL.
  - The independent C++26 P2741R3 check needs Clang 17+ (or GCC 15+) in
    C++2c/C++26 mode.
- libcurl development files, SQLite3 development files, and nlohmann/json
  3.11.3+ (system package or FetchContent fallback pinned to v3.11.3).
- Python 3 for the integration-test mock server and CLI test wrappers.
- Ninja (recommended) or the default generator.

Known minimum: the framework uses C++23 library features such as
`std::string_view::contains` and `std::optional::transform`, so GCC 12 or an
older standard library is not sufficient. CMake 3.20 lacks `CXX_STANDARD 26`;
the C++26 target uses an explicit compile option and a feature probe.

## Linux (Ubuntu 24.04, GCC/Clang)

Install dependencies:

```sh
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build \
  libcurl4-openssl-dev libsqlite3-dev \
  nlohmann-json3-dev libssl-dev python3
```

Configure and build (Debug with tests and examples):

```sh
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON \
  -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
```

Run the suite:

```sh
ctest --test-dir build --output-on-failure
```

Release build:

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build-release --parallel
ctest --test-dir build-release --output-on-failure
```

Clang: replace the compiler, e.g.
`-DCMAKE_CXX_COMPILER=clang++` (install `clang`/libclang-dev). The C++26 job
uses Clang 18 explicitly.

## Windows — MSYS2 UCRT64 + GCC (primary Windows validation)

Use the UCRT64 shell. Install packages (versions from the MSYS2 repo):

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-curl mingw-w64-ucrt-x86_64-sqlite3 \
  mingw-w64-ucrt-x86_64-nlohmann-json python git
```

Configure/build/test with Ninja and MSYS2 paths:

```sh
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON \
  -DOGK_BUILD_EXAMPLES=ON
cmake --build build --parallel
export PATH="/ucrt64/bin:$PATH"
ctest --test-dir build --output-on-failure
```

Ensure `/ucrt64/bin` (and any dependency DLL directories) is on `PATH` when
running tests so libcurl/SQLite/runtime DLLs are discoverable. On this
development host, Windows Application Control can block execution of freshly
built unsigned binaries with `WinError 4551`; that is an environmental policy
block, not a build/test logic failure. CI (GitHub-hosted runners) is
authoritative. Do not treat a local 4551 as a code regression.

## Windows — MSVC + vcpkg (additional validation)

From a developer PowerShell with vcpkg available:

```powershell
vcpkg install curl sqlite3 nlohmann-json --triplet x64-windows
cmake -S . -B build -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Debug --parallel
ctest --test-dir build -C Debug --output-on-failure
```

This is separate from MSYS2 UCRT64 + GCC and is not a substitute for it.

## CMake options

| Option | Default | Purpose |
|--------|---------|---------|
| `BUILD_TESTING` | ON (via `include(CTest)`) | Build/test targets |
| `OGK_BUILD_EXAMPLES` | OFF | Build benchmark examples and `ogk_compare`/`ogk_history` tools |
| `OGK_BUILD_CPP26_TEST` | OFF | Build the independent C++26 P2741R3 compile/run target |
| `OGK_REQUIRE_CPP26_TEST` | OFF | Fail configure if the C++26 target cannot be built/verified |
| `OGK_BUILD_REAL_OLLAMA_TESTS` | OFF | Build opt-in live Ollama tests (runtime-skipped unless enabled) |
| `OGK_BUILD_REAL_CEREBRAS_TESTS` | OFF | Build opt-in live Cerebras/Strata tests (runtime-skipped unless credentials/endpoint are set) |

Example: build everything including the C++26 target:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_TESTING=ON -DOGK_BUILD_EXAMPLES=ON \
  -DOGK_BUILD_CPP26_TEST=ON -DOGK_REQUIRE_CPP26_TEST=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The C++26 target does not link `ogk_agent` and does not change the framework
C++23 setting.

## Tests

Normal CI/mock tests do not require Kaggle, a tunnel, or a downloaded model:

```sh
ctest --test-dir build --output-on-failure
```

CTest starts/stops the local Python mock HTTP server for integration tests.
Covered areas include LLM request/response and HTTP mapping, tool validation,
registry/policy, calculator/file/memory tools, SkillLoader/selection,
loop detection (generic/ping-pong), AgentLoop with a mock LLM, harness
trajectories, evaluators, batch execution, JSON export, history/compare CLIs,
and platform-native environment tests.

Live tests:

- Ollama: build with `-DOGK_BUILD_REAL_OLLAMA_TESTS=ON`, start `ollama serve`,
  pull a model, set `OGK_OLLAMA_BASE_URL`/`OGK_MODEL`, and run the target or
  `ctest -R ogk_real_ollama_tests`. The target exits 77/skips unless runtime
  enabling is configured.
- Cerebras/Strata: build with `-DOGK_BUILD_REAL_CEREBRAS_TESTS=ON`, set
  `OGK_REAL_CEREBRAS=1`, `OGK_CEREBRAS_API_KEY`, base URL, and model, then run
  `ctest -R ogk_real_cerebras_tests`. It skips (exit 77) unless configured.
- Live tests are never part of normal CI and never fail CI when offline.

## C++26 verification

```sh
cmake -S . -B build-cpp26 \
  -DCMAKE_C_COMPILER=clang-18 -DCMAKE_CXX_COMPILER=clang++-18 \
  -DBUILD_TESTING=ON \
  -DOGK_BUILD_CPP26_TEST=ON -DOGK_REQUIRE_CPP26_TEST=ON
cmake --build build-cpp26 --target ogk_cpp26_compile_test --parallel
ctest --test-dir build-cpp26 -R ogk_cpp26_compile_test --output-on-failure
```

Direct compile (Clang 18):

```sh
clang++-18 -std=c++2c -Wall -Wextra -Wpedantic -pedantic-errors \
  -c tests/cpp26/p2741_static_assert.cpp -o p2741_static_assert.o
clang++-18 -std=c++2c p2741_static_assert.o -o p2741_static_assert
./p2741_static_assert
```

See `docs/CPP_STANDARD_COMPLIANCE.md` for the feature inventory and
compatibility matrix.

## Warnings and formatting

- Warnings flags are applied consistently: `-Wall -Wextra -Wpedantic` for
  GCC/Clang, `/W4` for MSVC. The build does not currently promote warnings to
  errors; treat new warnings as defects and fix them in the change that
  introduces them.
- No formatter/linter is enforced in CI yet. If you add formatting, add a
  `.clang-format`/config and a CI job only after the rule set is stable.
- Keep public headers self-contained, use RAII/smart pointers for ownership,
  and avoid changing public APIs without a compatibility note/ADR.

## Troubleshooting

- `WinError 4551` / Application Control: local unsigned-binary execution is
  blocked by policy. Build succeeds; run tests in CI or on an allowed host.
- Missing `SQLite::SQLite3` on Windows: CMake creates an alias for vcpkg's
  `SQLite3::SQLite3`; ensure the dependency package is found.
- MSYS2 path errors in CTest: use the UCRT64 shell and `/ucrt64/bin` on
  `PATH`; the build converts MSYS2 Python/executable paths automatically.
- C++26 configure fails: the compiler/standard library does not support
  P2741R3; build the C++23 framework without `OGK_BUILD_CPP26_TEST`, or use a
  supported toolchain (Clang 17+/GCC 15+ for the isolated check).