# Dependency management — OGK-Agent

This document records the external dependencies of OGK-Agent, how they are
discovered by CMake, and how to install them on each supported platform.

## Required dependencies

| Dependency | Purpose | Minimum version | Notes |
|---|---|---|---|
| CMake | Build system | 3.20 | `cmake_minimum_required(VERSION 3.20)` |
| C++ compiler | C++23 translation | GCC/Clang/MSVC with C++23 | Project-wide standard is C++23 |
| nlohmann/json | JSON parsing | 3.11.3 | Header-only; `find_package` + FetchContent fallback |
| libcurl | HTTP client | CURL development headers | `find_package(CURL REQUIRED)`, `CURL::libcurl` |
| SQLite3 | Memory store backend | SQLite3 development headers | `find_package(SQLite3 REQUIRED)` |
| Python 3 | Integration-test mock server | Python 3.x | `find_package(Python3 COMPONENTS Interpreter REQUIRED)` |

C++26 is not a project dependency; it is an independently verified language
extension only.

## Version pinning rationale

- nlohmann/json is pinned to **3.11.3** both as the `find_package` minimum and
  as the `FetchContent` fallback tag (`GIT_TAG v3.11.3`). This is the currently
  validated version and is preserved unless a concrete compatibility reason
  arises.
- libcurl, SQLite3, and Python 3 are provided by the platform package manager.
  These are **rolling packages**: no exact version is pinned or claimed as
  reproducible. The actual versions in use are recorded by CI on every run
  (see the "Report toolchain and dependency versions" job step).

No additional package manager (Conan, vcpkg as a dependency manager, etc.) is
introduced for the core build. vcpkg is used only for the optional Windows MSVC
validation job.

## CMake package discovery behaviour

### nlohmann/json

1. `find_package(nlohmann_json 3.11.3 CONFIG QUIET)` — uses the installed
   CMake package config when available (e.g. `nlohmann_json3-dev` on Ubuntu,
   `mingw-w64-ucrt-x86_64-nlohmann-json` on MSYS2, vcpkg port on MSVC).
2. If not found, `FetchContent` downloads nlohmann/json `v3.11.3` from
   `https://github.com/nlohmann/json.git` (shallow clone) and makes it
   available as `nlohmann_json::nlohmann_json`.

Target name: `nlohmann_json::nlohmann_json`.

### libcurl

`find_package(CURL REQUIRED)` — target `CURL::libcurl`. On MSYS2 and Ubuntu the
development package must be installed for CMake to locate headers and the import
library/link flags.

### SQLite3

`find_package(SQLite3 REQUIRED)`.
- On Windows MSVC/vcpkg the port provides `SQLite3::SQLite3`.
- The code references `SQLite::SQLite3`, so a compatibility alias
  `SQLite::SQLite3 -> SQLite3::SQLite3` is created on Windows when the former
  target exists and the latter does not (`CMakeLists.txt`).
- Target used by the library: `SQLite::SQLite3`.

### Python 3

`find_package(Python3 COMPONENTS Interpreter REQUIRED)` — only under
`BUILD_TESTING`. Provides `Python3_EXECUTABLE` used to launch the mock server
and the Python integration-test drivers.

## Installation commands

### Ubuntu 24.04

```sh
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential \
  cmake \
  libcurl4-openssl-dev \
  libsqlite3-dev \
  nlohmann-json3-dev \
  libssl-dev \
  python3
```

CMake discovers the installed packages via `find_package`; no FetchContent
fallback is expected unless a package is missing.

### Windows MSYS2 UCRT64

Open the UCRT64 (`ucrt64`) MSYS2 shell and run:

```sh
pacman -S mingw-w64-ucrt-x86_64-gcc \
          mingw-w64-ucrt-x86_64-cmake \
          mingw-w64-ucrt-x86_64-ninja \
          mingw-w64-ucrt-x86_64-curl \
          mingw-w64-ucrt-x86_64-sqlite3 \
          mingw-w64-ucrt-x86_64-nlohmann-json \
          python git
```

CMake discovers these via `find_package`. The MSYS2 runtime DLLs
(`/ucrt64/bin`, e.g. `libwinpthread-1.dll`, `libcurl`, `libsqlite3`) must be on
`PATH` when executing built binaries; linking alone does not prove a binary can
run.

### Windows MSVC + vcpkg (validation only)

```powershell
vcpkg install curl sqlite3 nlohmann-json --triplet x64-windows
cmake -S . -B build `
  -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_INSTALLATION_ROOT/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-windows
```

## FetchContent fallback behaviour

The nlohmann/json FetchContent fallback is a last resort when the system package
is unavailable. It requires network access at configure time and pins `v3.11.3`.
It is not used for curl or SQLite3; those must be present on the system
(`find_package(... REQUIRED)` fails otherwise).

## Caching

CI does not restore dependency caches across platforms or compiler environments,
because package-manager binaries can be incompatible across Ubuntu/MSYS2/MSVC
and compiler toolchains. Dependency versions are recorded by CI each run rather
than claimed reproducible from a cache.
