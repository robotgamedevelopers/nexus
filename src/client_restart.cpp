#include "client_restart.h"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "tab_order.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cwchar>

#include "relay/relay_words.h"
#else
#include <cerrno>
#include <climits>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
extern char** environ;
#endif

namespace nexus {

namespace {

constexpr std::string_view kHeader = "nexus restart 1\n";

bool readLine(std::string_view* text, std::string_view* line) {
    const auto end = text->find('\n');
    if (end == text->npos) return false;
    *line = text->substr(0, end);
    text->remove_prefix(end + 1);
    return true;
}

template <typename T>
bool number(std::string_view word, T* out) {
    const auto parsed = std::from_chars(word.data(), word.data() + word.size(), *out);
    return parsed.ec == std::errc{} && parsed.ptr == word.data() + word.size();
}

std::vector<std::string_view> words(std::string_view line) {
    std::vector<std::string_view> out;
    while (!line.empty()) {
        const auto space = line.find(' ');
        out.push_back(line.substr(0, space));
        if (space == line.npos) break;
        line.remove_prefix(space + 1);
    }
    return out;
}

} // namespace

std::string formatRestartState(const RestartState& state) {
    std::string out(kHeader);
    out += state.overlayVisible ? "overlay visible\n" : "overlay hidden\n";
    if (state.havePosition) {
        char line[160];
        std::snprintf(line, sizeof line, "window %llu %.1f %.1f %u %u\n",
            static_cast<unsigned long long>(state.display), double(state.x), double(state.y), state.width, state.height);
        out += line;
    }
    for (const auto& [name, text] : state.drafts) {
        out += "draft " + name + " " + std::to_string(text.size()) + "\n";
        out += text;
        out += '\n';
    }
    return out;
}

bool parseRestartState(std::string_view text, RestartState* state, std::string* error) {
    RestartState out;
    if (!text.starts_with(kHeader)) {
        *error = "not a restart file (its first line is not \"nexus restart 1\")";
        return false;
    }
    text.remove_prefix(kHeader.size());
    std::string_view line;
    if (!readLine(&text, &line) || (line != "overlay visible" && line != "overlay hidden")) {
        *error = "the second line is not \"overlay visible\" or \"overlay hidden\"";
        return false;
    }
    out.overlayVisible = line == "overlay visible";
    while (readLine(&text, &line)) {
        const auto w = words(line);
        if (w.size() == 6 && w[0] == "window" && !out.havePosition) {
            double x = 0, y = 0;
            // from_chars for floating point is missing from some standard libraries the window builds with.
            const std::string xs(w[2]), ys(w[3]);
            char* xe = nullptr;
            char* ye = nullptr;
            x = std::strtod(xs.c_str(), &xe);
            y = std::strtod(ys.c_str(), &ye);
            const double max_coord = double(std::numeric_limits<float>::max());
            if (!number(w[1], &out.display) || xs.empty() || ys.empty() ||
                    std::isspace(static_cast<unsigned char>(xs[0])) ||
                    std::isspace(static_cast<unsigned char>(ys[0])) || *xe || *ye ||
                    !std::isfinite(x) || !std::isfinite(y) ||
                    std::fabs(x) > max_coord || std::fabs(y) > max_coord ||
                    !number(w[4], &out.width) || !number(w[5], &out.height)) {
                *error = "a malformed window line";
                return false;
            }
            out.x = float(x);
            out.y = float(y);
            out.havePosition = true;
            continue;
        }
        std::size_t bytes = 0;
        if (w.size() != 3 || w[0] != "draft" || w[1].empty() || !number(w[2], &bytes) || bytes >= text.size() ||
                text[bytes] != '\n') {
            *error = "a malformed line: " + std::string(line.substr(0, 80));
            return false;
        }
        out.drafts.emplace_back(std::string(w[1]), std::string(text.substr(0, bytes)));
        text.remove_prefix(bytes + 1);
    }
    if (!text.empty()) {
        *error = "the file ends without a line feed";
        return false;
    }
    *state = std::move(out);
    return true;
}

std::vector<std::pair<std::string, std::string>> restartDrafts(const Model& model) {
    std::vector<std::pair<std::string, std::string>> out;
    for (std::size_t i = 0; i < model.tab_count(); ++i) {
        const Tab& tab = model.tab(i);
        if (tab.kind != TabKind::AI || tab.name.empty() || (tab.draft.empty() && tab.held.empty())) continue;
        std::string text = tab.held;
        if (!text.empty() && !tab.draft.empty()) text += kKeptJoin;
        text += tab.draft;
        out.emplace_back(tab.name, std::move(text));
    }
    return out;
}

void carryRestartDrafts(std::map<std::string, std::string>* kept,
        const std::vector<std::pair<std::string, std::string>>& carried) {
    for (const auto& [name, text] : carried)
        kept->emplace(name, text);  // emplace keeps what the file holds
}

std::vector<std::string> restartArguments(const std::vector<std::string>& args) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--tab" && i + 1 < args.size()) {
            ++i;
            continue;
        }
        out.push_back(args[i]);
    }
    return out;
}

std::optional<int> restartFd(const char* value) {
    if (value == nullptr) return std::nullopt;
    int fd = -1;
    if (!number(std::string_view(value), &fd) || fd < 3 || fd > 1023) return std::nullopt;
    return fd;
}

std::optional<RestartHandles> restartHandles(const char* value) {
    if (value == nullptr) return std::nullopt;
    const std::string_view text(value);
    const auto comma = text.find(',');
    if (comma == text.npos) return std::nullopt;
    RestartHandles handles;
    constexpr std::uint64_t kMost = 0xFFFFFFFFull;
    if (!number(text.substr(0, comma), &handles.pipe) || !number(text.substr(comma + 1), &handles.process) ||
            handles.pipe == 0 || handles.process == 0 || handles.pipe > kMost || handles.process > kMost ||
            handles.pipe == handles.process)
        return std::nullopt;
    return handles;
}

std::string formatRestartHandles(const RestartHandles& handles) {
    return std::to_string(handles.pipe) + "," + std::to_string(handles.process);
}

bool ClientRestart::begin(double now) {
    if (phase_ != RestartPhase::Idle) return false;
    std::string why;
    if (!ports_.save(&why)) {
        ports_.failed("the window's state could not be saved (" + why + ")");
        return false;
    }
    if (!ports_.spawn(&why)) {
        // Nothing else started: the old window gives nothing up, and takes back only what it saved.
        std::string ignored;
        ports_.reclaim(&ignored);
        ports_.failed("the new window could not be started (" + why + ")");
        return false;
    }
    ports_.release();
    phase_ = RestartPhase::Waiting;
    deadline_ = now + kRestartReadySeconds;
    return true;
}

void ClientRestart::fail(double now, std::string why) {
    why_ = std::move(why);
    ports_.stop(false);
    killed_ = false;
    phase_ = RestartPhase::Stopping;
    deadline_ = now + kRestartStopSeconds;
}

void ClientRestart::tick(double now) {
    if (phase_ == RestartPhase::Waiting) {
        switch (ports_.poll()) {
        case RestartSignal::Ready:
            phase_ = RestartPhase::Exiting;
            ports_.exit();
            return;
        case RestartSignal::Gone:
            fail(now, "the new window ended before it was up");
            return;
        case RestartSignal::None:
            if (now >= deadline_)
                fail(now, "the new window was not up within " + std::to_string(int(kRestartReadySeconds)) + " seconds");
            return;
        }
    }
    if (phase_ == RestartPhase::Stopping) {
        // The lock is taken back only once the new window has ended: two windows never both hold it.
        if (!ports_.ended()) {
            if (now >= deadline_ && !killed_) {
                ports_.stop(true);
                killed_ = true;
            }
            return;
        }
        std::string why;
        const bool back = ports_.reclaim(&why);
        phase_ = RestartPhase::Idle;
        ports_.failed(why_ + (back ? "" : "; and " + why));
    }
}

#if defined(_WIN32)

namespace {

std::wstring widen(const std::string& text, UINT codePage) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(codePage, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(std::size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(codePage, 0, text.data(), int(text.size()), out.data(), n);
    return out;
}

std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(std::size_t(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string lastError(const char* what) {
    return std::string(what) + ": Windows error " + std::to_string(GetLastError());
}

// This process's environment without NEXUS_RESTART_FD, with it set to `value`: a CreateProcessW block (each
// "NAME=value" ended by a NUL, the block by another).
std::wstring restartEnvironment(const std::wstring& value) {
    const std::wstring variable = widen(kRestartFdVariable, CP_UTF8) + L"=";
    std::wstring block;
    if (wchar_t* all = GetEnvironmentStringsW()) {
        for (const wchar_t* e = all; *e != L'\0'; e += wcslen(e) + 1) {
            const std::wstring entry(e);
            if (_wcsnicmp(entry.c_str(), variable.c_str(), variable.size()) == 0) continue;
            block += entry;
            block += L'\0';
        }
        FreeEnvironmentStringsW(all);
    }
    block += variable + value;
    block += L'\0';
    block += L'\0';
    return block;
}

} // namespace

std::string currentExecutable() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        if (n == 0) return {};
        if (n < path.size()) {
            path.resize(n);
            return narrow(path);
        }
        if (path.size() >= 32768) return {};
        path.resize(path.size() * 2);
    }
}

RestartChild::~RestartChild() {
    if (pipe_) CloseHandle(pipe_);
    if (process_) CloseHandle(process_);
}

bool RestartChild::start(const std::string& program, const std::vector<std::string>& args, std::string* why) {
    if (program.empty()) {
        *why = "this process's executable is unknown";
        return false;
    }
    // The pipe: its read end stays here and is never inherited; its write end and a handle to this process are the new
    // window's, inherited by it alone (the handle list below), never by anything else this process starts meanwhile.
    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0)) {
        *why = lastError("CreatePipe");
        return false;
    }
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    HANDLE self = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self,
            SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0)) {
        *why = lastError("DuplicateHandle");
        CloseHandle(readEnd);
        CloseHandle(writeEnd);
        return false;
    }
    const std::string value = formatRestartHandles(RestartHandles{
        std::uint64_t(reinterpret_cast<std::uintptr_t>(writeEnd)), std::uint64_t(reinterpret_cast<std::uintptr_t>(self))});
    std::wstring environment = restartEnvironment(widen(value, CP_UTF8));

    std::wstring line = widen(relay::windowsCommandLine({program}), CP_UTF8);
    if (!args.empty()) line += L" " + widen(relay::windowsCommandLine(args), CP_ACP);

    HANDLE handles[2] = {writeEnd, self};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> storage(size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    bool made = InitializeProcThreadAttributeList(attributes, 1, 0, &size) &&
        UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof handles, nullptr,
            nullptr);
    PROCESS_INFORMATION info{};
    bool started = false;
    if (made) {
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.lpAttributeList = attributes;
        const std::wstring exe = widen(program, CP_UTF8);
        // Out of this process's job where the job lets it (as a new process group is on macOS: the end of whatever
        // started the old window does not end the new one); a job that forbids breaking away keeps it.
        const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_NEW_PROCESS_GROUP;
        for (const DWORD breakaway : {DWORD(CREATE_BREAKAWAY_FROM_JOB), DWORD(0)}) {
            std::wstring mutableLine = line;
            started = CreateProcessW(exe.c_str(), mutableLine.data(), nullptr, nullptr, TRUE, flags | breakaway,
                environment.data(), nullptr, &startup.StartupInfo, &info) != 0;
            if (started || GetLastError() != ERROR_ACCESS_DENIED) break;
        }
        if (!started) *why = program + ": Windows error " + std::to_string(GetLastError());
        DeleteProcThreadAttributeList(attributes);
    } else {
        *why = lastError("the handle list");
    }
    CloseHandle(writeEnd);
    CloseHandle(self);
    if (!started) {
        CloseHandle(readEnd);
        return false;
    }
    // Windows gives the foreground only to the program the person last used: the new window may take it, as the old
    // one had it.
    AllowSetForegroundWindow(info.dwProcessId);
    CloseHandle(info.hThread);
    process_ = info.hProcess;
    pipe_ = readEnd;
    return true;
}

RestartSignal RestartChild::poll() {
    if (!pipe_) return RestartSignal::Gone;
    DWORD waiting = 0;
    if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &waiting, nullptr)) return RestartSignal::Gone;  // broken: it ended
    if (waiting > 0) {
        char byte = 0;
        DWORD read = 0;
        if (ReadFile(pipe_, &byte, 1, &read, nullptr) && read == 1 && byte == 'R') return RestartSignal::Ready;
        return RestartSignal::Gone;
    }
    return ended() ? RestartSignal::Gone : RestartSignal::None;
}

void RestartChild::stop(bool) {
    if (process_ && !ended()) TerminateProcess(process_, 1);
}

bool RestartChild::ended() {
    return !process_ || WaitForSingleObject(process_, 0) == WAIT_OBJECT_0;
}

bool RestartParent::take() {
    const DWORD n = GetEnvironmentVariableA(kRestartFdVariable, nullptr, 0);
    std::string value(n, '\0');
    if (n > 0) value.resize(GetEnvironmentVariableA(kRestartFdVariable, value.data(), n));
    SetEnvironmentVariableA(kRestartFdVariable, nullptr);
    if (n == 0) return false;
    const auto handles = restartHandles(value.c_str());
    if (!handles) return false;
    HANDLE pipe = reinterpret_cast<HANDLE>(std::uintptr_t(handles->pipe));
    HANDLE parent = reinterpret_cast<HANDLE>(std::uintptr_t(handles->process));
    DWORD flags = 0;
    // Only what an old window hands over: a pipe, and a process (a stray variable names nothing of the kind).
    if (!GetHandleInformation(pipe, &flags) || GetFileType(pipe) != FILE_TYPE_PIPE ||
            !GetHandleInformation(parent, &flags) || GetProcessId(parent) == 0)
        return false;
    // Never handed on to this window's own children.
    SetHandleInformation(pipe, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parent, HANDLE_FLAG_INHERIT, 0);
    pipe_ = pipe;
    parent_ = parent;
    return true;
}

void RestartParent::ready() {
    if (!pipe_) return;
    const char byte = 'R';
    DWORD written = 0;
    WriteFile(pipe_, &byte, 1, &written, nullptr);
}

bool RestartParent::parentGone() {
    return !parent_ || WaitForSingleObject(parent_, 0) == WAIT_OBJECT_0;
}

void RestartParent::close() {
    if (pipe_) CloseHandle(pipe_);
    if (parent_) CloseHandle(parent_);
    pipe_ = nullptr;
    parent_ = nullptr;
}

RestartParent::RestartParent(RestartParent&& other) noexcept : pipe_(other.pipe_), parent_(other.parent_) {
    other.pipe_ = nullptr;
    other.parent_ = nullptr;
}

RestartParent& RestartParent::operator=(RestartParent&& other) noexcept {
    if (this != &other) {
        close();
        pipe_ = other.pipe_;
        parent_ = other.parent_;
        other.pipe_ = nullptr;
        other.parent_ = nullptr;
    }
    return *this;
}

#else

std::string currentExecutable() {
#if defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    path.resize(std::strlen(path.c_str()));
    return path;
#else
    char path[PATH_MAX];
    const auto n = readlink("/proc/self/exe", path, sizeof path - 1);
    return n > 0 ? std::string(path, std::size_t(n)) : std::string();
#endif
}

RestartChild::~RestartChild() {
    if (fd_ >= 0) ::close(fd_);
}

bool RestartChild::start(const std::string& program, const std::vector<std::string>& args, std::string* why) {
    if (program.empty()) {
        *why = "this process's executable is unknown";
        return false;
    }
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        *why = std::string("socketpair: ") + std::strerror(errno);
        return false;
    }
    for (int fd : pair) fcntl(fd, F_SETFD, FD_CLOEXEC);
    constexpr int kChildFd = 3;
    std::vector<std::string> env;
    const std::string variable = std::string(kRestartFdVariable) + "=";
    for (char** e = environ; e && *e; ++e)
        if (std::strncmp(*e, variable.c_str(), variable.size()) != 0) env.emplace_back(*e);
    env.push_back(variable + std::to_string(kChildFd));
    std::vector<char*> envp, argv;
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    std::vector<std::string> all{program};
    all.insert(all.end(), args.begin(), args.end());
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
    for (int fd = 0; fd <= 2; ++fd) posix_spawn_file_actions_addinherit_np(&actions, fd);
#endif
    posix_spawnattr_setflags(&attr, flags);
    posix_spawnattr_setpgroup(&attr, 0);
    sigset_t none, all_signals;
    sigemptyset(&none);
    sigfillset(&all_signals);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &all_signals);
    posix_spawn_file_actions_adddup2(&actions, pair[1], kChildFd);
    pid_t pid = -1;
    const int status = posix_spawn(&pid, program.c_str(), &actions, &attr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    ::close(pair[1]);
    if (status != 0) {
        ::close(pair[0]);
        *why = program + ": " + std::strerror(status);
        return false;
    }
    fcntl(pair[0], F_SETFL, fcntl(pair[0], F_GETFL) | O_NONBLOCK);
    pid_ = pid;
    fd_ = pair[0];
    return true;
}

RestartSignal RestartChild::poll() {
    if (fd_ < 0) return RestartSignal::Gone;
    char byte = 0;
    const auto n = ::read(fd_, &byte, 1);
    if (n == 1 && byte == 'R') return RestartSignal::Ready;
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) || n == 1) return RestartSignal::Gone;
    return ended() ? RestartSignal::Gone : RestartSignal::None;
}

void RestartChild::stop(bool force) {
    if (pid_ > 0 && !reaped_) ::kill(pid_, force ? SIGKILL : SIGTERM);
}

bool RestartChild::ended() {
    if (pid_ <= 0 || reaped_) return true;
    int status = 0;
    const pid_t done = waitpid(pid_, &status, WNOHANG);
    if (done == pid_ || (done < 0 && errno == ECHILD)) reaped_ = true;
    return reaped_;
}

bool RestartParent::take() {
    const auto fd = restartFd(std::getenv(kRestartFdVariable));
    unsetenv(kRestartFdVariable);
    if (!fd || fcntl(*fd, F_GETFD) < 0) return false;
    fcntl(*fd, F_SETFD, FD_CLOEXEC);
    fd_ = *fd;
    return true;
}

void RestartParent::ready() {
    if (fd_ < 0) return;
    const char byte = 'R';
    while (::write(fd_, &byte, 1) < 0 && errno == EINTR) {}
    fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
}

bool RestartParent::parentGone() {
    if (fd_ < 0) return true;
    char byte = 0;
    const auto n = ::read(fd_, &byte, 1);
    return n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
}

void RestartParent::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

#endif

} // namespace nexus
