#include "foreground.h"

#include <algorithm>
#include <cstring>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#include "wsl_foreground.h"
#else
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace nexus {

int terminalGroupOfStat(std::string_view stat) {
    // pid (comm) state ppid pgrp session tty_nr tpgid ...: after the last ") ", tpgid is the sixth field.
    const std::size_t close = stat.rfind(')');
    if (close == std::string_view::npos) {
        return -1;
    }
    std::string_view rest = stat.substr(close + 1);
    for (int field = 0; field < 6; ++field) {
        const std::size_t start = rest.find_first_not_of(' ');
        if (start == std::string_view::npos) {
            return -1;
        }
        rest = rest.substr(start);
        const std::size_t end = std::min(rest.find(' '), rest.size());
        const std::string_view value = rest.substr(0, end);
        if (field == 5) {
            // A number, -1 (no terminal) included, that fits an int; anything else is not a stat line.
            const bool negative = !value.empty() && value[0] == '-';
            const std::string_view digits = negative ? value.substr(1) : value;
            if (digits.empty() || digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string_view::npos) {
                return -1;
            }
            int n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return negative || n == 0 ? -1 : n;
        }
        rest = rest.substr(end);
    }
    return -1;
}

std::vector<std::string> argumentsOfCmdline(std::string_view cmdline) {
    std::vector<std::string> argv;
    std::size_t at = 0;
    while (at < cmdline.size()) {
        const std::size_t end = std::min(cmdline.find('\0', at), cmdline.size());
        argv.emplace_back(cmdline.substr(at, end - at));
        at = end + 1;
    }
    return argv;
}

#if defined(__APPLE__)

namespace {

bool processInfo(int pid, kinfo_proc* out) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    size_t size = sizeof(*out);
    std::memset(out, 0, sizeof(*out));
    return sysctl(mib, 4, out, &size, nullptr, 0) == 0 && size == sizeof(*out);
}

} // namespace

int foregroundGroup(int shell) {
    kinfo_proc info{};
    if (shell <= 0 || !processInfo(shell, &info) || info.kp_eproc.e_tpgid <= 0) {
        return -1;
    }
    return info.kp_eproc.e_tpgid;
}

std::vector<std::string> processArguments(int leader) {
    if (leader <= 0) {
        return {};
    }
    int argmax = 0;
    size_t size = sizeof(argmax);
    int mibMax[2] = {CTL_KERN, KERN_ARGMAX};
    if (sysctl(mibMax, 2, &argmax, &size, nullptr, 0) != 0 || argmax <= 0)
        return {};
    // KERN_PROCARGS2: argc, the executable's path, padding, then argc arguments, each ended by a NUL, then the
    // environment.
    // Kept between calls, one a thread: it is as large as the system's argument limit.
    static thread_local std::vector<char> buffer;
    if (buffer.size() < static_cast<std::size_t>(argmax))
        buffer.resize(static_cast<std::size_t>(argmax));
    size = buffer.size();
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, leader};
    if (sysctl(mib, 3, buffer.data(), &size, nullptr, 0) != 0 || size < sizeof(int))
        return {};
    int argc = 0;
    std::memcpy(&argc, buffer.data(), sizeof(argc));
    const char* p = buffer.data() + sizeof(argc);
    const char* end = buffer.data() + size;
    while (p < end && *p != 0)
        ++p;                    // the executable's path
    while (p < end && *p == 0)
        ++p;                    // its padding
    std::vector<std::string> argv;
    for (int i = 0; i < argc && p < end; ++i) {
        const char* s = p;
        while (p < end && *p != 0)
            ++p;
        argv.emplace_back(s, std::size_t(p - s));
        ++p;
    }
    return argv;
}

#elif defined(_WIN32)

namespace {

double secondsNow() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A started helper: its process, the window's end of its standard input, and the window's end of its standard output,
// opened for overlapped reads so that a read waits no longer than a deadline.
struct Spawned {
    HANDLE process = nullptr;
    HANDLE input = nullptr;
    HANDLE output = nullptr;
};

void closeHandle(HANDLE& h) {
    if (h != nullptr && h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
    }
    h = nullptr;
}

// Writes all of `bytes` to `pipe`.
bool writeAll(HANDLE pipe, const char* bytes, std::size_t size) {
    while (size > 0) {
        DWORD n = 0;
        if (!WriteFile(pipe, bytes, DWORD(std::min<std::size_t>(size, 1u << 16)), &n, nullptr)) {
            return false;
        }
        bytes += n;
        size -= n;
    }
    return true;
}

// Starts `wsl.exe --exec /bin/bash --noprofile --norc -s` (System32's, never one found elsewhere on the search path),
// inheriting only its three standard handles (standard error is NUL), and gives it kWslForegroundScript. Nothing on
// failure.
Spawned spawnHelper() {
    static std::atomic<unsigned> serial{0};
    Spawned out;
    wchar_t system[MAX_PATH];
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return out;
    }
    const std::wstring program = std::wstring(system, length) + L"\\wsl.exe";
    std::wstring line = L"\"" + program + L"\" --exec /bin/bash --noprofile --norc -s";

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    // Standard output: a named pipe, so that the window's end can be read with a deadline.
    const std::wstring name = L"\\\\.\\pipe\\nexus-wsl-foreground-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(serial.fetch_add(1));
    HANDLE output = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED |
        FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0,
        1 << 16, 0, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        return out;
    }
    HANDLE childOutput = CreateFileW(name.c_str(), GENERIC_WRITE, 0, &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
        nullptr);
    HANDLE childInput = nullptr;
    HANDLE input = nullptr;
    HANDLE childError = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = childOutput != INVALID_HANDLE_VALUE && childError != INVALID_HANDLE_VALUE &&
        CreatePipe(&childInput, &input, &inherit, 1 << 16) && SetHandleInformation(input, HANDLE_FLAG_INHERIT, 0);
    if (ok) {
        // The client end is open: the pipe is connected (ConnectNamedPipe says so).
        OVERLAPPED connect{};
        connect.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ConnectNamedPipe(output, &connect)) {
            const DWORD code = GetLastError();
            if (code == ERROR_IO_PENDING) {
                DWORD ignored = 0;
                ok = GetOverlappedResult(output, &connect, &ignored, TRUE) != 0;
            } else {
                ok = code == ERROR_PIPE_CONNECTED;
            }
        }
        closeHandle(connect.hEvent);
    }
    PROCESS_INFORMATION info{};
    LPPROC_THREAD_ATTRIBUTE_LIST attributes = nullptr;
    std::vector<char> attributeBytes;
    if (ok) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        attributeBytes.resize(size);
        attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeBytes.data());
        HANDLE handles[] = {childInput, childOutput, childError};
        ok = InitializeProcThreadAttributeList(attributes, 1, 0, &size) &&
            UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr,
                nullptr);
        if (ok) {
            STARTUPINFOEXW start{};
            start.StartupInfo.cb = sizeof(start);
            start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            start.StartupInfo.hStdInput = childInput;
            start.StartupInfo.hStdOutput = childOutput;
            start.StartupInfo.hStdError = childError;
            start.lpAttributeList = attributes;
            ok = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE,
                CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &start.StartupInfo, &info) != 0;
        }
        DeleteProcThreadAttributeList(attributes);
    }
    closeHandle(childInput);
    closeHandle(childOutput);
    closeHandle(childError);
    if (ok) {
        closeHandle(info.hThread);
        ok = writeAll(input, kWslForegroundScript, std::strlen(kWslForegroundScript));
        if (!ok) {
            TerminateProcess(info.hProcess, 1);
        }
    }
    if (!ok) {
        closeHandle(info.hProcess);
        closeHandle(input);
        if (output != INVALID_HANDLE_VALUE) {
            CloseHandle(output);
        }
        return out;
    }
    out.process = info.hProcess;
    out.input = input;
    out.output = output;
    return out;
}

// The window's one helper (wsl_foreground.h): its life is WslForeground's; this is its I/O. A request is made under the
// mutex, by the terminals' thread or the frame thread. The helper is started on a thread of its own, so that neither
// waits for wsl.exe to start: until it has said it is ready every request answers nothing.
class Helper {
public:
    Helper() { event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }

    ~Helper() {
        std::thread launcher;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            launcher = std::move(launcher_);
        }
        if (launcher.joinable()) {
            launcher.join();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        end(secondsNow());
        closeHandle(event_);
    }

    // The answer to `op arg`: true with `bytes` (`none` if the helper has none), false if there is no answer now.
    bool request(const char* op, const std::string& arg, std::string* bytes, bool* none) {
        std::lock_guard<std::mutex> lock(mutex_);
        double now = secondsNow();
        if (life_.shouldLaunch(now) && !launching_) {
            launch();
            return false;
        }
        if (life_.state() == WslForeground::State::Starting) {
            if (!drain(now)) {
                return false;
            }
        }
        if (life_.state() != WslForeground::State::Ready) {
            return false;
        }
        const std::string line = life_.ask(op, arg, now);
        if (line.empty()) {
            return false;
        }
        if (!writeAll(helper_.input, line.data(), line.size())) {
            end(now);
            return false;
        }
        const double deadline = now + WslForeground::kReplySeconds;
        for (;;) {
            const WslForeground::Answer answer = life_.take(bytes);
            if (answer != WslForeground::Answer::Waiting) {
                *none = answer == WslForeground::Answer::None;
                return true;
            }
            now = secondsNow();
            if (life_.overdue(now)) {
                std::fprintf(stderr, "nexus: the helper that reads a terminal's foreground process inside WSL2 did not "
                    "answer within %.0f ms; it is started again in %.0f s\n", WslForeground::kReplySeconds * 1000,
                    WslForeground::kRetrySeconds);
                end(now);
                return false;
            }
            if (read(deadline) == Read::Broken) {
                end(secondsNow());
                return false;
            }
        }
    }

private:
    enum class Read { Got, Nothing, Broken };

    // Starts a helper on the launcher thread. Under the mutex.
    void launch() {
        launching_ = true;
        if (launcher_.joinable()) {
            launcher_.join();   // the last one, done: launching_ was false
        }
        launcher_ = std::thread([this] {
            Spawned spawned = spawnHelper();
            std::lock_guard<std::mutex> lock(mutex_);
            launching_ = false;
            const double now = secondsNow();
            if (spawned.process == nullptr) {
                std::fprintf(stderr, "nexus: the helper that reads a terminal's foreground process inside WSL2 could "
                    "not start (wsl.exe); terminal tabs show no ssh destination until it does, tried again in %.0f s\n",
                    WslForeground::kRetrySeconds);
                life_.launchFailed(now);
                return;
            }
            helper_ = spawned;
            reading_ = false;
            life_.launched(now);
        });
    }

    // What the helper has printed so far, without waiting, while it starts. False if it is not ready.
    bool drain(double now) {
        for (;;) {
            const Read r = read(now);
            if (r == Read::Broken) {
                end(now);
                return false;
            }
            if (life_.state() == WslForeground::State::Ready) {
                return true;
            }
            if (life_.overdue(now)) {
                std::fprintf(stderr, "nexus: the helper that reads a terminal's foreground process inside WSL2 did not "
                    "start within %.0f s; it is started again in %.0f s\n", WslForeground::kStartSeconds,
                    WslForeground::kRetrySeconds);
                end(now);
                return false;
            }
            if (r == Read::Nothing) {
                return false;
            }
        }
    }

    // One read of the helper's output, waiting until `until` at most; what it read goes to life_.
    Read read(double until) {
        if (helper_.output == nullptr) {
            return Read::Broken;
        }
        DWORD n = 0;
        if (!reading_) {
            ResetEvent(event_);
            overlapped_ = OVERLAPPED{};
            overlapped_.hEvent = event_;
            if (ReadFile(helper_.output, chunk_, DWORD(sizeof chunk_), &n, &overlapped_)) {
                life_.received(std::string_view(chunk_, n));
                return Read::Got;
            }
            if (GetLastError() != ERROR_IO_PENDING) {
                return Read::Broken;
            }
            reading_ = true;
        }
        const double left = until - secondsNow();
        const DWORD wait = left <= 0 ? 0 : DWORD(left * 1000) + 1;
        if (WaitForSingleObject(event_, wait) != WAIT_OBJECT_0) {
            return Read::Nothing;
        }
        reading_ = false;
        if (!GetOverlappedResult(helper_.output, &overlapped_, &n, FALSE)) {
            return Read::Broken;
        }
        life_.received(std::string_view(chunk_, n));
        return Read::Got;
    }

    // Ends the helper, with whatever it had still to say. Under the mutex.
    void end(double now) {
        if (reading_ && helper_.output != nullptr) {
            CancelIoEx(helper_.output, &overlapped_);
            DWORD ignored = 0;
            GetOverlappedResult(helper_.output, &overlapped_, &ignored, TRUE);
        }
        reading_ = false;
        if (helper_.process != nullptr) {
            TerminateProcess(helper_.process, 1);
        }
        closeHandle(helper_.process);
        closeHandle(helper_.input);
        closeHandle(helper_.output);
        if (life_.state() != WslForeground::State::Off) {
            life_.ended(now);
        }
    }

    std::mutex mutex_;
    WslForeground life_;
    Spawned helper_;
    bool launching_ = false;
    std::thread launcher_;
    HANDLE event_ = nullptr;
    OVERLAPPED overlapped_{};
    bool reading_ = false;
    char chunk_[1 << 16];
};

Helper& helper() {
    static Helper h;
    return h;
}

} // namespace

int foregroundGroup(int shell) {
    if (shell <= 0) {
        return -1;
    }
    std::string stat;
    bool none = false;
    if (!helper().request("fg", wslShellMark(GetCurrentProcessId(), shell), &stat, &none) || none) {
        return -1;
    }
    return terminalGroupOfStat(stat);
}

std::vector<std::string> processArguments(int leader) {
    if (leader <= 0) {
        return {};
    }
    std::string cmdline;
    bool none = false;
    if (!helper().request("args", std::to_string(leader), &cmdline, &none) || none) {
        return {};
    }
    return argumentsOfCmdline(cmdline);
}

#else

namespace {

// The bytes of /proc/<pid>/<what>, up to `limit`: false if it cannot be read.
bool readProc(int pid, const char* what, std::size_t limit, std::string* out) {
    out->clear();
    const std::string path = "/proc/" + std::to_string(pid) + "/" + what;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buffer[4096];
    while (out->size() < limit) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return false;
        }
        out->append(buffer, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return true;
}

} // namespace

int foregroundGroup(int shell) {
    std::string stat;
    if (shell <= 0 || !readProc(shell, "stat", 4096, &stat)) {
        return -1;
    }
    return terminalGroupOfStat(stat);
}

std::vector<std::string> processArguments(int leader) {
    std::string cmdline;
    // The system's argument limit is 2 MiB at most on Linux (a quarter of the stack limit, capped): more is never read.
    if (leader <= 0 || !readProc(leader, "cmdline", std::size_t(4) << 20, &cmdline)) {
        return {};
    }
    return argumentsOfCmdline(cmdline);
}

#endif

std::vector<std::string> foregroundArguments(int shell) {
    return processArguments(foregroundGroup(shell));
}

std::string terminalMark(int shell) {
#if defined(_WIN32)
    return wslShellMark(GetCurrentProcessId(), shell);
#else
    (void)shell;
    return {};
#endif
}

} // namespace nexus
