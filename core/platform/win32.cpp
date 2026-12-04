// nexus core, layer 1: the platform on Windows. platform.h says what each call promises; the comments here say how.
// Paths and names are UTF-8 in the interface and UTF-16 to the OS.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "internal.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace nexus::core::platform {
namespace {

HANDLE as_handle(native_handle h) { return reinterpret_cast<HANDLE>(h); }
native_handle as_native(HANDLE h) {
    return h == nullptr ? invalid_handle : reinterpret_cast<native_handle>(h);
}

Code code_for(DWORD err) {
    switch (err) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_BAD_NETPATH:
        case ERROR_DIRECTORY: return Code::not_found;
        case ERROR_LOCK_VIOLATION:
        case ERROR_SHARING_VIOLATION:
        case ERROR_PIPE_BUSY: return Code::busy;
        case ERROR_FILENAME_EXCED_RANGE: return Code::too_long;
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS: return Code::exists;
        case ERROR_INVALID_NAME: return Code::invalid;
        case ERROR_BROKEN_PIPE:
        case ERROR_NO_DATA:
        case ERROR_PIPE_NOT_CONNECTED: return Code::closed;
        default: return Code::os;
    }
}

Status refuse(Code code, DWORD err, const std::string& what) {
    Status s;
    s.code = code;
    s.os_error = static_cast<int>(err);
    s.what = what;
    if (err != 0) {
        char text[512] = {};
        DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, err, 0, text,
                                 sizeof text, nullptr);
        while (n > 0 && (text[n - 1] == '\r' || text[n - 1] == '\n' || text[n - 1] == ' ')) text[--n] = '\0';
        s.what += ": " + (n > 0 ? std::string(text, n) : "error " + std::to_string(err));
    }
    return s;
}

Status from_last(const std::string& what) {
    DWORD err = GetLastError();
    return refuse(code_for(err), err, what);
}

bool has_nul(const std::string& s) { return s.find('\0') != std::string::npos; }

bool widen(const std::string& s, std::wstring& out) {
    out.clear();
    if (s.empty()) return true;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return false;
    out.resize(static_cast<std::size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), &out[0], n) == n;
}

std::string narrow(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr);
    return out;
}

// A file path, checked and in UTF-16: refuses an empty path, a NUL, a trailing separator and invalid UTF-8.
Status file_path(const std::string& call, const std::string& path, std::wstring& out) {
    if (path.empty() || has_nul(path) || path.back() == '/' || path.back() == '\\' || !widen(path, out)) {
        return refuse(Code::invalid, 0, call + ": not a file path");
    }
    return Status{};
}

bool is_directory(const std::wstring& path) {
    DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// Security attributes that let only the current user open what they guard (the local endpoints), never inherited.
class OwnerOnly {
public:
    OwnerOnly() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        user_.resize(size);
        BOOL got = size > 0 && GetTokenInformation(token, TokenUser, user_.data(), size, &size);
        CloseHandle(token);
        if (!got) return;
        PSID sid = reinterpret_cast<TOKEN_USER*>(user_.data())->User.Sid;
        acl_.resize(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(sid));
        PACL acl = reinterpret_cast<PACL>(acl_.data());
        if (!InitializeAcl(acl, static_cast<DWORD>(acl_.size()), ACL_REVISION) ||
            !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, sid) ||
            !InitializeSecurityDescriptor(&descriptor_, SECURITY_DESCRIPTOR_REVISION) ||
            !SetSecurityDescriptorDacl(&descriptor_, TRUE, acl, FALSE)) {
            return;
        }
        attributes_.nLength = sizeof attributes_;
        attributes_.lpSecurityDescriptor = &descriptor_;
        attributes_.bInheritHandle = FALSE;
        ok_ = true;
    }
    SECURITY_ATTRIBUTES* get() { return ok_ ? &attributes_ : nullptr; }

private:
    std::vector<unsigned char> user_;
    std::vector<unsigned char> acl_;
    SECURITY_DESCRIPTOR descriptor_ = {};
    SECURITY_ATTRIBUTES attributes_ = {};
    bool ok_ = false;
};

}  // namespace

void Handle::reset(native_handle h) {
    if (h_ != invalid_handle) CloseHandle(as_handle(h_));
    h_ = h;
}

// ---- Durable files ----

namespace internal {

// FlushFileBuffers puts the temporary's bytes on stable storage; MoveFileExW with MOVEFILE_WRITE_THROUGH returns only
// once the rename itself is on disk, so there is no directory to flush (sync_dir does nothing here).
Status durable_replace_until(const std::string& path, const void* data, std::size_t size, int stop_after) {
    const std::string call = "durable_replace " + path;
    std::wstring wpath, wtemp;
    Status s = file_path(call, path, wpath);
    if (!s.ok()) return s;
    if (is_directory(wpath)) return refuse(Code::invalid, 0, call + ": a directory");
    const std::string temp = temp_path(path);
    widen(temp, wtemp);
    auto stopped = [&](int step) { return refuse(Code::os, 0, call + ": stopped after step " + std::to_string(step)); };

    Handle file(as_native(CreateFileW(wtemp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!file.valid()) return from_last(call + ": open " + temp);
    if (stop_after == open_temp) return stopped(open_temp);
    auto give_up = [&](const std::string& step) {
        Status r = from_last(call + ": " + step);
        file.reset();
        DeleteFileW(wtemp.c_str());
        return r;
    };
    const char* bytes = static_cast<const char*>(data);
    std::size_t done = 0;
    while (done < size) {
        DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 30));
        DWORD wrote = 0;
        if (!WriteFile(as_handle(file.get()), bytes + done, chunk, &wrote, nullptr)) return give_up("write " + temp);
        done += wrote;
    }
    if (stop_after == write_temp) return stopped(write_temp);
    if (!FlushFileBuffers(as_handle(file.get()))) return give_up("flush " + temp);
    if (stop_after == sync_temp) return stopped(sync_temp);
    if (!CloseHandle(as_handle(file.release()))) {
        Status r = from_last(call + ": close " + temp);
        DeleteFileW(wtemp.c_str());
        return r;
    }
    if (stop_after == close_temp) return stopped(close_temp);
    if (!MoveFileExW(wtemp.c_str(), wpath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        Status r = from_last(call + ": rename " + temp);
        DeleteFileW(wtemp.c_str());
        return r;
    }
    if (stop_after == rename_temp) return stopped(rename_temp);
    if (stop_after == sync_dir) return stopped(sync_dir);
    return Status{};
}

}  // namespace internal

Status read_file(const std::string& path, std::size_t limit, std::string& out) {
    const std::string call = "read_file " + path;
    std::wstring wpath;
    if (path.empty() || has_nul(path) || !widen(path, wpath)) return refuse(Code::invalid, 0, call + ": not a file path");
    if (is_directory(wpath)) return refuse(Code::invalid, 0, call + ": a directory");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!file.valid()) return from_last(call);
    std::string bytes;
    char buffer[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(as_handle(file.get()), buffer, sizeof buffer, &got, nullptr)) return from_last(call + ": read");
        if (got == 0) break;
        if (bytes.size() + got > limit) {
            return refuse(Code::too_long, 0, call + ": larger than " + std::to_string(limit) + " bytes");
        }
        bytes.append(buffer, got);
    }
    out = std::move(bytes);
    return Status{};
}

// ---- The single-owner lock ----

// LockFileEx on one byte at 4 GiB, past the holder's id at the start (a locked range cannot be read by others): the OS
// releases it when the holding process ends. The handle is not inheritable, and the file is never deleted.
namespace {
OVERLAPPED lock_range() {
    OVERLAPPED range = {};
    range.Offset = 0;
    range.OffsetHigh = 1;
    return range;
}
}  // namespace

Status Lock::try_acquire(const std::string& path, Lock& out) {
    const std::string call = "lock " + path;
    std::wstring wpath;
    Status s = file_path(call, path, wpath);
    if (!s.ok()) return s;
    if (is_directory(wpath)) return refuse(Code::invalid, 0, call + ": a directory");
    Handle file(as_native(CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr)));
    if (!file.valid()) return from_last(call);
    OVERLAPPED range = lock_range();
    if (!LockFileEx(as_handle(file.get()), LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &range)) {
        DWORD err = GetLastError();
        if (err != ERROR_LOCK_VIOLATION && err != ERROR_IO_PENDING) return refuse(code_for(err), err, call + ": LockFileEx");
        char holder[32] = {};
        DWORD n = 0;
        OVERLAPPED start = {};
        ReadFile(as_handle(file.get()), holder, sizeof holder - 1, &n, &start);
        std::string who(holder, n);
        who.erase(std::remove_if(who.begin(), who.end(), [](char c) { return c == '\n' || c == '\r'; }), who.end());
        return refuse(Code::busy, 0, call + ": held" + (who.empty() ? std::string() : " by process " + who));
    }
    const std::string pid = std::to_string(GetCurrentProcessId()) + "\n";
    DWORD wrote = 0;
    LARGE_INTEGER zero = {};
    if (!SetFilePointerEx(as_handle(file.get()), zero, nullptr, FILE_BEGIN) || !SetEndOfFile(as_handle(file.get())) ||
        !WriteFile(as_handle(file.get()), pid.data(), static_cast<DWORD>(pid.size()), &wrote, nullptr) ||
        wrote != pid.size()) {
        return from_last(call + ": write the holder's process id");
    }
    out.release();
    out.file_ = std::move(file);
    return Status{};
}

void Lock::release() {
    if (!file_.valid()) return;
    HANDLE h = as_handle(file_.get());
    LARGE_INTEGER zero = {};
    // Empty the holder's id while still holding; a failure only affects a later refusal's message.
    if (SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) SetEndOfFile(h);
    OVERLAPPED range = lock_range();
    UnlockFileEx(h, 0, 1, 0, &range);
    file_.reset();
}

// ---- Processes ----

namespace {

// One argument quoted so that the C runtime's parser gives it back unchanged (backslashes are literal except before
// a quote).
void append_argument(std::wstring& line, const std::wstring& arg) {
    if (!line.empty()) line += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        line += arg;
        return;
    }
    line += L'"';
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            line.append(backslashes * 2 + 1, L'\\');
            line += L'"';
            backslashes = 0;
        } else {
            line.append(backslashes, L'\\');
            line += c;
            backslashes = 0;
        }
    }
    line.append(backslashes * 2, L'\\');
    line += L'"';
}

bool absolute(const std::string& p) {
    return (p.size() >= 3 && ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' &&
            (p[2] == '\\' || p[2] == '/')) ||
           (p.size() >= 2 && (p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/'));
}

}  // namespace

// The child is created suspended, put in a job object of its own (which kills every process in it when the job is
// closed), and only then started, so nothing it starts escapes the group. It inherits exactly the handles named:
// inheritable copies listed in PROC_THREAD_ATTRIBUTE_HANDLE_LIST.
Status Process::spawn(const SpawnOptions& options, Process& out) {
    const std::string call = "spawn " + (options.argv.empty() ? std::string("(nothing)") : options.argv[0]);
    if (options.argv.empty()) return refuse(Code::invalid, 0, call + ": no program");
    if (!absolute(options.argv[0])) return refuse(Code::invalid, 0, call + ": the program is not an absolute path");
    std::wstring program, line, directory, wide;
    for (const auto& a : options.argv) {
        if (has_nul(a) || !widen(a, wide)) return refuse(Code::invalid, 0, call + ": an argument is not text");
        append_argument(line, wide);
    }
    widen(options.argv[0], program);
    std::wstring environment;
    if (!options.inherit_environment) {
        for (const auto& e : options.environment) {
            if (has_nul(e) || e.find('=') == std::string::npos || !widen(e, wide)) {
                return refuse(Code::invalid, 0, call + ": an environment entry is not NAME=value");
            }
            environment += wide;
            environment += L'\0';
        }
        environment += L'\0';
    }
    if (has_nul(options.directory) || !widen(options.directory, directory)) {
        return refuse(Code::invalid, 0, call + ": the directory is not text");
    }
    HANDLE standard[3] = {nullptr, nullptr, nullptr};
    std::vector<Handle> copies;
    std::vector<HANDLE> inherit;
    for (std::size_t i = 0; i < options.handles.size(); ++i) {
        int target = options.handles[i].first;
        if (target < 0 || target > 2) {
            return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " (only 0, 1 and 2 on Windows)");
        }
        if (standard[target] != nullptr) return refuse(Code::invalid, 0, call + ": descriptor " + std::to_string(target) + " given twice");
        HANDLE copy = nullptr;
        DWORD info = 0;
        native_handle given = options.handles[i].second;
        // -1 is also the pseudo-handle of this process, which DuplicateHandle would accept.
        if (given == invalid_handle || given == 0 || !GetHandleInformation(as_handle(given), &info) ||
            !DuplicateHandle(GetCurrentProcess(), as_handle(given), GetCurrentProcess(), &copy, 0, TRUE,
                             DUPLICATE_SAME_ACCESS)) {
            return refuse(Code::invalid, GetLastError(), call + ": descriptor " + std::to_string(target) + " is given no open handle");
        }
        copies.emplace_back(as_native(copy));
        standard[target] = copy;
        inherit.push_back(copy);
    }

    Handle job(as_native(CreateJobObjectW(nullptr, nullptr)));
    if (!job.valid()) return from_last(call + ": CreateJobObject");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(as_handle(job.get()), JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
        return from_last(call + ": SetInformationJobObject");
    }

    STARTUPINFOEXW info = {};
    info.StartupInfo.cb = sizeof info;
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    info.StartupInfo.hStdInput = standard[0];
    info.StartupInfo.hStdOutput = standard[1];
    info.StartupInfo.hStdError = standard[2];
    std::vector<unsigned char> list;
    if (!inherit.empty()) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        list.resize(size);
        info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
        if (!InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) return from_last(call + ": attribute list");
        if (!UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit.data(),
                                       inherit.size() * sizeof(HANDLE), nullptr, nullptr)) {
            Status r = from_last(call + ": handle list");
            DeleteProcThreadAttributeList(info.lpAttributeList);
            return r;
        }
    }
    PROCESS_INFORMATION created = {};
    DWORD flags = CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW;
    // No message box from the OS for a program it cannot load (an incompatible or damaged image): with one, the
    // call would wait for a click nobody can give.
    DWORD old_mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX, &old_mode);
    BOOL made = CreateProcessW(program.c_str(), &line[0], nullptr, nullptr, inherit.empty() ? FALSE : TRUE, flags,
                               options.inherit_environment ? nullptr : &environment[0],
                               directory.empty() ? nullptr : directory.c_str(), &info.StartupInfo, &created);
    DWORD err = GetLastError();
    SetThreadErrorMode(old_mode, nullptr);
    if (info.lpAttributeList != nullptr) DeleteProcThreadAttributeList(info.lpAttributeList);
    if (!made) return refuse(code_for(err), err, call);
    Handle process(as_native(created.hProcess));
    Handle thread(as_native(created.hThread));
    if (!AssignProcessToJobObject(as_handle(job.get()), created.hProcess)) {
        Status r = from_last(call + ": AssignProcessToJobObject");
        TerminateProcess(created.hProcess, 1);
        WaitForSingleObject(created.hProcess, INFINITE);
        return r;
    }
    if (ResumeThread(created.hThread) == static_cast<DWORD>(-1)) {
        Status r = from_last(call + ": ResumeThread");
        TerminateJobObject(as_handle(job.get()), 1);
        WaitForSingleObject(created.hProcess, INFINITE);
        return r;
    }
    out = Process();
    out.pid_ = created.dwProcessId;
    out.process_ = std::move(process);
    out.job_ = std::move(job);
    return Status{};
}

Process::Process(Process&& other) noexcept
    : pid_(other.pid_), reaped_(other.reaped_), process_(std::move(other.process_)), job_(std::move(other.job_)),
      killed_(other.killed_) {
    other.pid_ = 0;
}

Process& Process::operator=(Process&& other) noexcept {
    if (this != &other) {
        drop();
        pid_ = other.pid_;
        reaped_ = other.reaped_;
        process_ = std::move(other.process_);
        job_ = std::move(other.job_);
        killed_ = other.killed_;
        other.pid_ = 0;
    }
    return *this;
}

Process::~Process() { drop(); }

void Process::drop() {
    if (running()) {
        kill_group();
        ExitStatus ignored;
        wait(ignored);
    }
    job_.reset();  // kills whatever is left in the group
    process_.reset();
    pid_ = 0;
    reaped_ = false;
    killed_ = false;
}

namespace {
Status ended_status(Process& p, HANDLE process, bool killed, ExitStatus& status) {
    DWORD code = 0;
    if (!GetExitCodeProcess(process, &code)) return from_last("process " + std::to_string(p.pid()) + ": exit code");
    status.signaled = killed;
    status.code = static_cast<int>(code);
    return Status{};
}
}  // namespace

Status Process::poll(bool& ended, ExitStatus& status) {
    ended = false;
    if (!running()) return refuse(Code::closed, 0, "poll process " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    DWORD r = WaitForSingleObject(as_handle(process_.get()), 0);
    if (r == WAIT_TIMEOUT) return Status{};
    if (r != WAIT_OBJECT_0) return from_last("poll process " + std::to_string(pid_));
    Status s = ended_status(*this, as_handle(process_.get()), killed_, status);
    if (!s.ok()) return s;
    reaped_ = true;
    ended = true;
    return Status{};
}

Status Process::wait(ExitStatus& status) {
    if (!running()) return refuse(Code::closed, 0, "wait process " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    if (WaitForSingleObject(as_handle(process_.get()), INFINITE) != WAIT_OBJECT_0) {
        return from_last("wait process " + std::to_string(pid_));
    }
    Status s = ended_status(*this, as_handle(process_.get()), killed_, status);
    if (!s.ok()) return s;
    reaped_ = true;
    return Status{};
}

Status Process::kill_group() {
    if (!running()) return refuse(Code::closed, 0, "kill group " + std::to_string(pid_) + ": not ours (reaped or never spawned)");
    if (!TerminateJobObject(as_handle(job_.get()), 1)) return from_last("kill group " + std::to_string(pid_));
    killed_ = true;
    return Status{};
}

Status self_path(std::string& out) {
    std::wstring path(260, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, &path[0], static_cast<DWORD>(path.size()));
        if (n == 0) return from_last("self_path: GetModuleFileName");
        if (n < path.size()) {
            path.resize(n);
            out = narrow(path);
            return Status{};
        }
        path.resize(path.size() * 2);
    }
}

// ---- Local connections: named pipes ----

namespace {

constexpr DWORD pipe_buffer = 65536;

Status pipe_name(const std::string& call, const std::string& name, std::wstring& out) {
    std::wstring wide;
    if (name.empty() || has_nul(name) || name.find('\\') != std::string::npos || !widen(name, wide)) {
        return refuse(Code::invalid, 0, call + ": not a pipe name");
    }
    out = L"\\\\.\\pipe\\" + wide;
    if (out.size() > 256) return refuse(Code::too_long, 0, call + ": longer than the 256 characters a pipe name can hold");
    return Status{};
}

HANDLE make_instance(const std::wstring& full, bool first) {
    OwnerOnly owner;
    DWORD open = PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    return CreateNamedPipeW(full.c_str(), open, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, pipe_buffer, pipe_buffer, 0, owner.get());
}

Status open_client(const std::string& call, const std::wstring& full, Handle& out) {
    for (;;) {
        HANDLE h = CreateFileW(full.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            out = Handle(as_native(h));
            return Status{};
        }
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) return refuse(Code::not_found, err, call + ": nobody listens there");
        if (err != ERROR_PIPE_BUSY) return refuse(code_for(err), err, call);
        // Every instance is taken this moment: wait for one to come free (no clock: until the OS says so).
        if (!WaitNamedPipeW(full.c_str(), NMPWAIT_WAIT_FOREVER)) {
            DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND) return refuse(Code::not_found, e, call + ": nobody listens there");
            return refuse(code_for(e), e, call + ": WaitNamedPipe");
        }
    }
}

}  // namespace

// Two instances are kept: the one accept waits on, and a spare, so a client that arrives while accept hands one out
// finds the other.
Status Listener::listen(const std::string& name, Listener& out) {
    const std::string call = "listen " + name;
    std::wstring full;
    Status s = pipe_name(call, name, full);
    if (!s.ok()) return s;
    HANDLE first = make_instance(full, true);
    if (first == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED || err == ERROR_PIPE_BUSY) return refuse(Code::busy, err, call + ": a live listener has it");
        return refuse(code_for(err), err, call);
    }
    Handle a(as_native(first));
    HANDLE second = make_instance(full, false);
    if (second == INVALID_HANDLE_VALUE) return from_last(call + ": second instance");
    out.close();
    out.handle_ = std::move(a);
    out.spare_ = Handle(as_native(second));
    out.name_ = name;
    return Status{};
}

Status Listener::accept(Handle& out) {
    if (!handle_.valid()) return refuse(Code::closed, 0, "accept: not listening");
    if (!ConnectNamedPipe(as_handle(handle_.get()), nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
        return from_last("accept " + name_);
    }
    Handle connected = std::move(handle_);
    handle_ = std::move(spare_);
    std::wstring full;
    pipe_name("accept", name_, full);
    HANDLE next = make_instance(full, false);
    if (next == INVALID_HANDLE_VALUE) return from_last("accept " + name_ + ": next instance");
    spare_ = Handle(as_native(next));
    out = std::move(connected);
    return Status{};
}

void Listener::close() {
    handle_.reset();
    spare_.reset();
    name_.clear();
}

Status connect_local(const std::string& name, Handle& out) {
    const std::string call = "connect " + name;
    std::wstring full;
    Status s = pipe_name(call, name, full);
    if (!s.ok()) return s;
    return open_client(call, full, out);
}

// A pipe of a name no one else has (FILE_FLAG_FIRST_PIPE_INSTANCE refuses a name already taken: then the next one),
// its one instance connected to a client end at once.
Status local_pair(Handle& a, Handle& b) {
    static std::atomic<unsigned> counter{0};
    for (int attempt = 0; attempt < 64; ++attempt) {
        std::wstring full = L"\\\\.\\pipe\\nexus-core-pair-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                            std::to_wstring(counter.fetch_add(1));
        HANDLE server = make_instance(full, true);
        if (server == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_ACCESS_DENIED || GetLastError() == ERROR_PIPE_BUSY) continue;
            return from_last("local_pair: CreateNamedPipe");
        }
        Handle first(as_native(server));
        Handle second;
        Status s = open_client("local_pair", full, second);
        if (!s.ok()) return s;
        if (!ConnectNamedPipe(server, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return from_last("local_pair: connect");
        a = std::move(first);
        b = std::move(second);
        return Status{};
    }
    return refuse(Code::os, 0, "local_pair: no free pipe name in 64 tries");
}

Status write_all(const Handle& connection, const void* data, std::size_t size) {
    const char* bytes = static_cast<const char*>(data);
    std::size_t done = 0;
    while (done < size) {
        DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 30));
        DWORD wrote = 0;
        if (!WriteFile(as_handle(connection.get()), bytes + done, chunk, &wrote, nullptr)) return from_last("write");
        done += wrote;
    }
    return Status{};
}

Status read_some(const Handle& connection, void* data, std::size_t capacity, std::size_t& got) {
    got = 0;
    DWORD n = 0;
    DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(capacity, 1u << 30));
    if (!ReadFile(as_handle(connection.get()), data, chunk, &n, nullptr)) {
        DWORD err = GetLastError();
        if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED) return Status{};  // the other end closed
        return refuse(code_for(err), err, "read");
    }
    got = n;
    return Status{};
}

// The handle is duplicated into the process at the other end of the pipe, and its value there sent as 'H' and eight
// bytes. If the value cannot be sent, the copy in the other process is closed again.
Status send_handle(const Handle& connection, native_handle handle) {
    DWORD info = 0;
    if (handle == invalid_handle || handle == 0 || !GetHandleInformation(as_handle(handle), &info)) {
        return refuse(Code::invalid, 0, "send_handle: not an open handle");
    }
    ULONG peer = 0;
    HANDLE pipe = as_handle(connection.get());
    if (!GetNamedPipeClientProcessId(pipe, &peer)) return from_last("send_handle: the other end's process");
    if (peer == GetCurrentProcessId() && !GetNamedPipeServerProcessId(pipe, &peer)) {
        return from_last("send_handle: the other end's process");
    }
    Handle target(as_native(OpenProcess(PROCESS_DUP_HANDLE, FALSE, peer)));
    if (!target.valid()) return from_last("send_handle: open process " + std::to_string(peer));
    HANDLE copy = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), as_handle(handle), as_handle(target.get()), &copy, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
        return from_last("send_handle: DuplicateHandle");
    }
    unsigned char message[9];
    message[0] = 'H';
    std::uint64_t value = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(copy));
    std::memcpy(message + 1, &value, sizeof value);
    Status s = write_all(connection, message, sizeof message);
    if (!s.ok()) {
        DuplicateHandle(as_handle(target.get()), copy, nullptr, nullptr, 0, FALSE, DUPLICATE_CLOSE_SOURCE);
        return s;
    }
    return Status{};
}

Status recv_handle(const Handle& connection, Handle& out) {
    unsigned char message[9];
    std::size_t have = 0;
    while (have < sizeof message) {
        std::size_t got = 0;
        Status s = read_some(connection, message + have, sizeof message - have, got);
        if (!s.ok()) return s;
        if (got == 0) return refuse(Code::closed, 0, "recv_handle: the other end closed");
        have += got;
    }
    std::uint64_t value = 0;
    std::memcpy(&value, message + 1, sizeof value);
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(value));
    DWORD info = 0;
    if (message[0] != 'H' || h == nullptr || !GetHandleInformation(h, &info)) {
        return refuse(Code::invalid, 0, "recv_handle: the message carried no handle");
    }
    out = Handle(as_native(h));
    return Status{};
}

}  // namespace nexus::core::platform
