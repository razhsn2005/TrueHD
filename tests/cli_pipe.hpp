#pragma once
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <thread>
#include <vector>

#include <string>

namespace thdtest::pipe {
using Bytes = std::vector<unsigned char>;

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void close() {
        if (value)
            CloseHandle(value);
        value = nullptr;
    }
    ~Handle() { close(); }
};

struct Result {
    DWORD code = INFINITE;
    DWORD launch_error = 0;
    Bytes bytes;
    std::string text() const { return {bytes.begin(), bytes.end()}; }
};

inline std::string quote(const std::string& s) { return "\"" + s + "\""; }
inline const std::string cli = quote(THD_CLI_PATH);

inline Result run(std::string cmd, const Bytes& input = {}) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    Handle child_in, send, receive, child_out;
    if (!CreatePipe(&child_in.value, &send.value, &sa, 0) ||
        !CreatePipe(&receive.value, &child_out.value, &sa, 0) ||
        !SetHandleInformation(send.value, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(receive.value, HANDLE_FLAG_INHERIT, 0))
        return {};
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = child_in.value;
    si.hStdOutput = child_out.value;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        Result failed;
        failed.launch_error = GetLastError();
        std::fprintf(stderr, "CreateProcess error %lu: %s\n", failed.launch_error, cmd.c_str());
        return failed;
    }
    CloseHandle(pi.hThread);
    Handle process;
    process.value = pi.hProcess;
    child_in.close();
    child_out.close();

    // Feed concurrently: a decoder can fill its stdout before consuming stdin.
    DWORD written = 0;
    std::thread writer([&] {
        if (!input.empty())
            WriteFile(send.value, input.data(), static_cast<DWORD>(input.size()), &written, nullptr);
        send.close();
    });
    Result r;
    unsigned char buf[65536];
    DWORD n;
    while (ReadFile(receive.value, buf, sizeof(buf), &n, nullptr))
        r.bytes.insert(r.bytes.end(), buf, buf + n);
    const bool eof = GetLastError() == ERROR_BROKEN_PIPE;
    receive.close();
    writer.join();
    if (WaitForSingleObject(process.value, INFINITE) == WAIT_OBJECT_0 && eof && written == input.size())
        GetExitCodeProcess(process.value, &r.code);
    return r;
}
} // namespace thdtest::pipe
