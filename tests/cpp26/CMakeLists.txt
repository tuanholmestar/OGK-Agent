cmake_minimum_required(VERSION 3.20)

# Independent C++26 (P2741R3) verification subproject.
#
# This directory is added with add_subdirectory() only when
# OGK_BUILD_CPP26_TEST is ON. It must never link ogk_agent or
# ogk_agent_options, and it must not inherit or modify the framework's
# project-wide C++23 setting: the unsets below are directory-scoped, so
# CMAKE_CXX_STANDARD in the parent directory is left untouched.

unset(CMAKE_CXX_STANDARD)
unset(CMAKE_CXX_STANDARD_REQUIRED)
unset(CMAKE_CXX_EXTENSIONS)

include(CheckCXXSourceCompiles)

set(_ogk_p2741_check_source [[
#include <string_view>

static_assert(
    true,
    std::string_view{"OGK C++26 P2741R3"}
);

#if !defined(__cpp_static_assert) || __cpp_static_assert < 202306L
#error "P2741R3 user-generated static_assert messages require __cpp_static_assert >= 202306L"
#endif

int main()
{
    return 0;
}
]])

set(_ogk_cpp26_std_flag "")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # Clang 18 uses -std=c++2c; newer Clang/GCC also accept it as an alias
    # for -std=c++26. Probe both and use the first that really compiles
    # the P2741R3 check (CMake 3.20 knows no CXX_STANDARD 26, so the
    # standard is selected with an explicit compile option instead).
    set(CMAKE_REQUIRED_FLAGS "-std=c++2c")
    check_cxx_source_compiles("${_ogk_p2741_check_source}" _ogk_p2741_cxx2c)
    if(_ogk_p2741_cxx2c)
        set(_ogk_cpp26_std_flag "-std=c++2c")
    else()
        set(CMAKE_REQUIRED_FLAGS "-std=c++26")
        check_cxx_source_compiles("${_ogk_p2741_check_source}" _ogk_p2741_cxx26)
        if(_ogk_p2741_cxx26)
            set(_ogk_cpp26_std_flag "-std=c++26")
        endif()
    endif()
    unset(CMAKE_REQUIRED_FLAGS)
elseif(MSVC)
    set(CMAKE_REQUIRED_FLAGS "/std:c++latest")
    check_cxx_source_compiles("${_ogk_p2741_check_source}" _ogk_p2741_latest)
    unset(CMAKE_REQUIRED_FLAGS)
    if(_ogk_p2741_latest)
        set(_ogk_cpp26_std_flag "/std:c++latest")
    endif()
endif()

if(NOT _ogk_cpp26_std_flag)
    if(OGK_REQUIRE_CPP26_TEST)
        message(FATAL_ERROR
            "OGK_REQUIRE_CPP26_TEST is ON but no C++26 mode of "
            "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} "
            "compiles the P2741R3 check. Refusing to configure without "
            "C++26 verification.")
    endif()
    message(WARNING
        "C++26 P2741R3 verification unavailable with "
        "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}; "
        "ogk_cpp26_compile_test target will not be created.")
    return()
endif()

message(STATUS
    "C++26 P2741R3 verified with ${CMAKE_CXX_COMPILER_ID} "
    "${CMAKE_CXX_COMPILER_VERSION} using '${_ogk_cpp26_std_flag}'")

add_executable(ogk_cpp26_compile_test p2741_static_assert.cpp)

target_compile_options(ogk_cpp26_compile_test PRIVATE "${_ogk_cpp26_std_flag}")
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ogk_cpp26_compile_test PRIVATE -Wall -Wextra -Wpedantic -pedantic-errors)
elseif(MSVC)
    target_compile_options(ogk_cpp26_compile_test PRIVATE /W4)
endif()
