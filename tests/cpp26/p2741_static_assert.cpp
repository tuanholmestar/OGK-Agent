// WP7.4: independent C++26 verification for P2741R3
// (user-generated static_assert messages). This file is intentionally
// NOT part of the C++23 framework build; it is compiled only by the
// ogk_cpp26_compile_test target (see tests/cpp26/CMakeLists.txt).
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
