// Helper process for native Windows process tests.
// Modes (first argument):
//   echo-args        : print each subsequent argument on its own line to stdout
//   write-stdout N   : write N 'a' bytes to stdout
//   write-stderr N   : write N 'e' bytes to stderr
//   write-both N     : write N bytes to each stream (interleaved)
//   sleep-sec S      : sleep S seconds, then print "slept"
//   exit-code C      : exit with code C
//   env NAME         : print value of env var NAME (or "<unset>")
//   spawn-hold FILE  : spawn self (mode hold), write child pid to FILE, then sleep 60s
//   hold             : sleep 60s
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>

static void write_utf8(HANDLE h, const std::string& s) {
    DWORD written = 0;
    WriteFile(h, s.data(), (DWORD)s.size(), &written, nullptr);
}
static std::string to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring get_env_w(const wchar_t* name) {
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n == 0) return L"<unset>";
    std::wstring v(n - 1, L'\0');
    GetEnvironmentVariableW(name, v.data(), n);
    return v;
}

int wmain(int argc, wchar_t** argv) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (argc < 2) {
        fprintf(stderr, "[OGK-DIAG] helper: argc=%d < 2, returning 2\n", argc);
        return 2;
    }
    std::wstring mode = argv[1];
    fprintf(stderr, "[OGK-DIAG] helper: mode=%ls, argc=%d\n", mode.c_str(), argc);
    if (mode == L"echo-args") {
        for (int i = 2; i < argc; ++i) { write_utf8(out, to_utf8(argv[i]) + "\n"); }
        fprintf(stderr, "[OGK-DIAG] helper: echo-args complete, argc=%d\n", argc);
        return 0;
    }
    if (mode == L"write-stdout" && argc >= 3) {
        long n = wcstol(argv[2], nullptr, 10);
        std::string chunk(4096, 'a');
        long left = n;
        while (left > 0) { long c = left > 4096 ? 4096 : left; write_utf8(out, chunk.substr(0, c)); left -= c; }
        fprintf(stderr, "[OGK-DIAG] helper: write-stdout complete, n=%ld\n", n);
        return 0;
    }
    if (mode == L"write-stderr" && argc >= 3) {
        long n = wcstol(argv[2], nullptr, 10);
        std::string chunk(4096, 'e');
        long left = n;
        while (left > 0) { long c = left > 4096 ? 4096 : left; write_utf8(err, chunk.substr(0, c)); left -= c; }
        fprintf(stderr, "[OGK-DIAG] helper: write-stderr complete, n=%ld\n", n);
        return 0;
    }
    if (mode == L"write-both" && argc >= 3) {
        long n = wcstol(argv[2], nullptr, 10);
        std::string co(1024, 'a'), ce(1024, 'e');
        long left = n;
        while (left > 0) { long c = left > 1024 ? 1024 : left; write_utf8(out, co.substr(0, c)); write_utf8(err, ce.substr(0, c)); left -= c; }
        fprintf(stderr, "[OGK-DIAG] helper: write-both complete, n=%ld\n", n);
        return 0;
    }
    static const std::string kUnicodePayload = "ti\u1EBFng Vi\u1EC7t \U0001F525";
    if (mode == L"write-unicode-stdout") {
        write_utf8(out, kUnicodePayload);
        fprintf(stderr, "[OGK-DIAG] helper: write-unicode-stdout complete\n");
        return 0;
    }
    if (mode == L"write-unicode-stderr") {
        write_utf8(err, kUnicodePayload);
        fprintf(stderr, "[OGK-DIAG] helper: write-unicode-stderr complete\n");
        return 0;
    }
    if (mode == L"sleep-sec" && argc >= 3) {
        long s = wcstol(argv[2], nullptr, 10);
        Sleep((DWORD)(s * 1000));
        write_utf8(out, "slept\n");
        return 0;
    }
    if (mode == L"exit-code" && argc >= 3) {
        return (int)wcstol(argv[2], nullptr, 10);
    }
    if (mode == L"env" && argc >= 3) {
        write_utf8(out, to_utf8(get_env_w(argv[2])) + "\n");
        return 0;
    }
    if (mode == L"hold") {
        Sleep(60000);
        return 0;
    }
    if (mode == L"spawn-hold" && argc >= 3) {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring cmd = std::wstring(L"\"") + self + L"\" hold";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(self, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 3;
        FILE* f = nullptr;
        _wfopen_s(&f, argv[2], L"w");
        if (f) { fprintf(f, "%lu", pi.dwProcessId); fclose(f); }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        Sleep(60000);
        return 0;
    }
    if (mode == L"spawn-and-exit" && argc >= 3) {
        // Spawn a child that holds inherited pipe handles, write its PID,
        // then exit immediately. The child keeps running with inherited
        // stdout/stderr handles, simulating a descendant that outlives root.
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring cmd = std::wstring(L"\"") + self + L"\" hold";
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(self, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return 3;
        FILE* f = nullptr;
        _wfopen_s(&f, argv[2], L"w");
        if (f) { fprintf(f, "%lu", pi.dwProcessId); fclose(f); }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0; // root exits, child keeps running
    }
    if (mode == L"marker" && argc >= 3) {
        // Creates a marker file so tests can verify the process was started.
        FILE* f = nullptr;
        _wfopen_s(&f, argv[2], L"w");
        if (f) { fprintf(f, "marker"); fclose(f); }
        fprintf(stderr, "[OGK-DIAG] helper: marker mode, returning 0\n");
        return 0;
    }
    fprintf(stderr, "[OGK-DIAG] helper: unknown mode=%ls, returning 2\n", mode.c_str());
    return 2;
}
