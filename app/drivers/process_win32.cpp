#include <cstdio>
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "process.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace nexus::app::drivers {

namespace {

std::wstring widen_utf8(std::string_view s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring quote_win_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out;
    out.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        std::size_t bs = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++bs;
        }
        if (it == arg.end()) {
            out.append(bs * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(bs, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

bool ascii_ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string to_ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::vector<wchar_t> build_env_block(const std::map<std::string, std::string>& env) {
    std::vector<std::pair<std::string, std::string>> items;
    items.reserve(env.size() + 2);
    bool has_sysroot = false;
    bool has_windir = false;
    for (const auto& [k, v] : env) {
        const std::string kl = to_ascii_lower(k);
        if (kl == "ssh_auth_sock" || kl == "ssh_agent_pid" ||
            kl.rfind("ld_", 0) == 0 || kl.rfind("dyld_", 0) == 0) {
            continue;
        }
        if (ascii_ieq(k, "SystemRoot")) has_sysroot = true;
        if (ascii_ieq(k, "windir")) has_windir = true;
        items.emplace_back(k, v);
    }
    auto add_parent_var = [&](const wchar_t* wname, const char* cname) {
        wchar_t buf[1024];
        const DWORD n = ::GetEnvironmentVariableW(wname, buf, 1024);
        if (n > 0 && n < 1024) {
            const int u8 = ::WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
            if (u8 > 0) {
                std::string val(static_cast<std::size_t>(u8), '\0');
                ::WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), val.data(), u8, nullptr, nullptr);
                items.emplace_back(cname, std::move(val));
            }
        }
    };
    if (!has_sysroot) add_parent_var(L"SystemRoot", "SystemRoot");
    if (!has_windir) add_parent_var(L"windir", "windir");

    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        return to_ascii_lower(a.first) < to_ascii_lower(b.first);
    });

    std::vector<wchar_t> block;
    for (const auto& [k, v] : items) {
        const std::wstring w = widen_utf8(k + "=" + v);
        block.insert(block.end(), w.begin(), w.end());
        block.push_back(L'\0');
    }
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

class Win32Handle final : public ProcessHandle {
public:
    Win32Handle(HANDLE proc, DWORD pid, HANDLE job, HANDLE in_wr, HANDLE out_rd)
        : proc_(proc), pid_(pid), job_(job), in_wr_(in_wr), out_rd_(out_rd), reader_(proto::kMaxLineBytes) {}

    ~Win32Handle() override {
        if (in_wr_ != INVALID_HANDLE_VALUE) ::CloseHandle(in_wr_);
        if (out_rd_ != INVALID_HANDLE_VALUE) ::CloseHandle(out_rd_);
        if (job_ != nullptr) {
            (void)::TerminateJobObject(job_, 1);
            ::CloseHandle(job_);
            job_ = nullptr;
        }
        if (proc_ != INVALID_HANDLE_VALUE) {
            if (!reaped_) {
                if (::WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT) {
                    (void)::TerminateProcess(proc_, 1);
                    (void)::WaitForSingleObject(proc_, 5000);
                }
            }
            ::CloseHandle(proc_);
        }
    }

    Status write_line(std::string_view line) override {
        if (in_wr_ == INVALID_HANDLE_VALUE) return Status::failed("driver stdin closed");
        if (line.size() > proto::kMaxWriteLineBytes) return Status::refused("line exceeds kMaxWriteLineBytes");
        std::string framed(line);
        framed.push_back('\n');
        std::size_t off = 0;
        while (off < framed.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(framed.size() - off, 65536u));
            DWORD wrote = 0;
            if (!::WriteFile(in_wr_, framed.data() + off, chunk, &wrote, nullptr)) {
                return Status::failed("WriteFile to driver stdin failed: win32 error " +
                                      std::to_string(::GetLastError()));
            }
            if (wrote == 0) {
                return Status::failed("WriteFile to driver stdin made zero progress");
            }
            off += static_cast<std::size_t>(wrote);
        }
        return Status::ok();
    }

    Status close_stdin() override {
        if (in_wr_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(in_wr_);
            in_wr_ = INVALID_HANDLE_VALUE;
        }
        return Status::ok();
    }

    Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) override {
        lines_out.clear();
        eof_out = false;
        if (out_rd_ == INVALID_HANDLE_VALUE) {
            eof_out = true;
            return Status::ok();
        }
        const ULONGLONG deadline = ::GetTickCount64() + static_cast<ULONGLONG>(std::max(timeout_ms, 0));
        char buf[16384];
        bool any_read = false;
        for (;;) {
            DWORD avail = 0;
            if (!::PeekNamedPipe(out_rd_, nullptr, 0, nullptr, &avail, nullptr)) {
                const DWORD err = ::GetLastError();
                if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED) {
                    ::CloseHandle(out_rd_);
                    out_rd_ = INVALID_HANDLE_VALUE;
                    eof_out = true;
                    break;
                }
                return Status::failed("PeekNamedPipe driver stdout failed: win32 error " + std::to_string(err));
            }
            if (avail > 0) {
                const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
                DWORD nr = 0;
                if (!::ReadFile(out_rd_, buf, want, &nr, nullptr)) {
                    const DWORD err = ::GetLastError();
                    if (err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED) {
                        ::CloseHandle(out_rd_);
                        out_rd_ = INVALID_HANDLE_VALUE;
                        eof_out = true;
                        break;
                    }
                    return Status::failed("ReadFile driver stdout failed: win32 error " + std::to_string(err));
                }
                if (nr > 0) {
                    any_read = true;
                    std::vector<std::string> chunk_lines;
                    Status fs = reader_.feed(std::string_view(buf, static_cast<std::size_t>(nr)), chunk_lines);
                    lines_out.insert(lines_out.end(), std::make_move_iterator(chunk_lines.begin()),
                                     std::make_move_iterator(chunk_lines.end()));
                    if (!fs.is_ok()) {
                        std::fprintf(stderr, "nexus drivers: discarded oversized stdout line (%s)\n",
                                     fs.message().c_str());
                    }
                }
                continue;
            }
            if (any_read || timeout_ms <= 0 || ::GetTickCount64() >= deadline) break;
            ::Sleep(2);
        }
        return Status::ok();
    }

    ProcessExit poll_exit() override {
        if (proc_ == INVALID_HANDLE_VALUE) return {};
        if (!reaped_) {
            const DWORD rc = ::WaitForSingleObject(proc_, 0);
            if (rc == WAIT_OBJECT_0) {
                reaped_ = true;
                DWORD code = 0;
                if (::GetExitCodeProcess(proc_, &code)) {
                    exit_status_ = static_cast<int>(code);
                }
            }
        }
        return ProcessExit{reaped_, exit_status_, std::nullopt};
    }

    Status terminate(bool force) override {
        (void)force;
        if (job_ != nullptr) {
            (void)::TerminateJobObject(job_, 1);
        } else if (proc_ != INVALID_HANDLE_VALUE && !reaped_) {
            (void)::TerminateProcess(proc_, 1);
        }
        return Status::ok();
    }

    std::int64_t pid() const override { return static_cast<std::int64_t>(pid_); }
    std::size_t take_dropped_oversized_lines() override {
        const std::size_t total = reader_.dropped_oversized_lines();
        const std::size_t delta = total - reported_dropped_;
        reported_dropped_ = total;
        return delta;
    }

private:
    HANDLE proc_ = INVALID_HANDLE_VALUE;
    DWORD pid_ = 0;
    HANDLE job_ = nullptr;
    HANDLE in_wr_ = INVALID_HANDLE_VALUE;
    HANDLE out_rd_ = INVALID_HANDLE_VALUE;
    bool reaped_ = false;
    std::optional<int> exit_status_;
    proto::LineReader reader_;
    std::size_t reported_dropped_ = 0;
};

class Win32ProcessHost final : public ProcessHost {
public:
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        (void)preserve_fds;
        out.reset();
        if (spec.argv.empty()) return Status::refused("empty launch argv");
        const std::string& exe = spec.argv[0];
        const bool is_drive_abs = exe.size() >= 3 && std::isalpha(static_cast<unsigned char>(exe[0])) != 0 &&
                                  exe[1] == ':' && (exe[2] == '\\' || exe[2] == '/');
        const bool is_unc_abs = exe.size() >= 2 && exe[0] == '\\' && exe[1] == '\\';
        if (!is_drive_abs && !is_unc_abs) {
            return Status::refused("executable path must be absolute: " + exe);
        }

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;

        HANDLE in_rd = INVALID_HANDLE_VALUE;
        HANDLE in_wr = INVALID_HANDLE_VALUE;
        HANDLE out_rd = INVALID_HANDLE_VALUE;
        HANDLE out_wr = INVALID_HANDLE_VALUE;
        if (!::CreatePipe(&in_rd, &in_wr, &sa, 0)) {
            return Status::failed("CreatePipe stdin failed: win32 error " + std::to_string(::GetLastError()));
        }
        if (!::CreatePipe(&out_rd, &out_wr, &sa, 0)) {
            ::CloseHandle(in_rd);
            ::CloseHandle(in_wr);
            return Status::failed("CreatePipe stdout failed: win32 error " + std::to_string(::GetLastError()));
        }
        (void)::SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
        (void)::SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);

        // Obtain an inheritable kernel handle for stderr so we can pass an explicit
        // PROC_THREAD_ATTRIBUTE_HANDLE_LIST (never mutating the parent's STD_ERROR_HANDLE).
        HANDLE err_owned = INVALID_HANDLE_VALUE;
        HANDLE raw_err = ::GetStdHandle(STD_ERROR_HANDLE);
        if (raw_err != nullptr && raw_err != INVALID_HANDLE_VALUE) {
            if (!::DuplicateHandle(::GetCurrentProcess(), raw_err, ::GetCurrentProcess(), &err_owned,
                                   0, TRUE, DUPLICATE_SAME_ACCESS)) {
                err_owned = INVALID_HANDLE_VALUE;
            }
        }
        if (err_owned == INVALID_HANDLE_VALUE) {
            err_owned = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        }

        auto close_child_ends = [&]() {
            if (in_rd != INVALID_HANDLE_VALUE) { ::CloseHandle(in_rd); in_rd = INVALID_HANDLE_VALUE; }
            if (out_wr != INVALID_HANDLE_VALUE) { ::CloseHandle(out_wr); out_wr = INVALID_HANDLE_VALUE; }
            if (err_owned != INVALID_HANDLE_VALUE) { ::CloseHandle(err_owned); err_owned = INVALID_HANDLE_VALUE; }
        };
        auto close_parent_ends = [&]() {
            if (in_wr != INVALID_HANDLE_VALUE) { ::CloseHandle(in_wr); in_wr = INVALID_HANDLE_VALUE; }
            if (out_rd != INVALID_HANDLE_VALUE) { ::CloseHandle(out_rd); out_rd = INVALID_HANDLE_VALUE; }
        };

        // Create a Job Object with KILL_ON_JOB_CLOSE so terminating or destroying
        // the handle tears down the entire process tree including grandchildren.
        HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
        if (job == nullptr) {
            const DWORD err = ::GetLastError();
            close_child_ends();
            close_parent_ends();
            return Status::failed("CreateJobObjectW failed: win32 error " + std::to_string(err));
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(job);
            close_child_ends();
            close_parent_ends();
            return Status::failed("SetInformationJobObject failed: win32 error " + std::to_string(err));
        }

        // Restrict inherited handles strictly to the child stdio handles so unrelated
        // parent handles (sockets, other drivers' pipes, locks) are never leaked.
        SIZE_T attr_size = 0;
        (void)::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        std::vector<BYTE> attr_buf(attr_size);
        auto* attr_list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
        if (!::InitializeProcThreadAttributeList(attr_list, 1, 0, &attr_size)) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(job);
            close_child_ends();
            close_parent_ends();
            return Status::failed("InitializeProcThreadAttributeList failed: win32 error " + std::to_string(err));
        }

        HANDLE inherit_handles[3];
        DWORD inherit_count = 0;
        inherit_handles[inherit_count++] = in_rd;
        inherit_handles[inherit_count++] = out_wr;
        if (err_owned != INVALID_HANDLE_VALUE) {
            inherit_handles[inherit_count++] = err_owned;
        }
        if (!::UpdateProcThreadAttribute(attr_list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                         inherit_handles, sizeof(HANDLE) * inherit_count,
                                         nullptr, nullptr)) {
            const DWORD err = ::GetLastError();
            ::DeleteProcThreadAttributeList(attr_list);
            ::CloseHandle(job);
            close_child_ends();
            close_parent_ends();
            return Status::failed("UpdateProcThreadAttribute failed: win32 error " + std::to_string(err));
        }

        std::wstring cmdline;
        for (std::size_t i = 0; i < spec.argv.size(); ++i) {
            if (i > 0) cmdline.push_back(L' ');
            cmdline += quote_win_arg(widen_utf8(spec.argv[i]));
        }
        std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
        cmd_mut.push_back(L'\0');

        const std::wstring wcwd = widen_utf8(spec.cwd);
        const wchar_t* cwd_ptr = wcwd.empty() ? nullptr : wcwd.c_str();
        std::vector<wchar_t> env_block = build_env_block(spec.env);

        STARTUPINFOEXW siex{};
        siex.StartupInfo.cb = sizeof(siex);
        siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        siex.StartupInfo.hStdInput = in_rd;
        siex.StartupInfo.hStdOutput = out_wr;
        siex.StartupInfo.hStdError = err_owned;
        siex.lpAttributeList = attr_list;

        const std::wstring wexe = widen_utf8(exe);
        PROCESS_INFORMATION pi{};
        const DWORD creation_flags = CREATE_SUSPENDED | CREATE_NO_WINDOW |
                                     CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
        const BOOL ok = ::CreateProcessW(
            wexe.c_str(), cmd_mut.data(), nullptr, nullptr, TRUE,
            creation_flags, env_block.data(), cwd_ptr, &siex.StartupInfo, &pi);

        ::DeleteProcThreadAttributeList(attr_list);
        close_child_ends();

        if (!ok) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(job);
            close_parent_ends();
            return Status::failed("CreateProcessW failed: win32 error " + std::to_string(err));
        }

        if (!::AssignProcessToJobObject(job, pi.hProcess)) {
            const DWORD err = ::GetLastError();
            (void)::TerminateProcess(pi.hProcess, 1);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            ::CloseHandle(job);
            close_parent_ends();
            return Status::failed("AssignProcessToJobObject failed: win32 error " + std::to_string(err));
        }

        if (::ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
            const DWORD err = ::GetLastError();
            (void)::TerminateJobObject(job, 1);
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            ::CloseHandle(job);
            close_parent_ends();
            return Status::failed("ResumeThread failed: win32 error " + std::to_string(err));
        }

        ::CloseHandle(pi.hThread);
        out = std::make_unique<Win32Handle>(pi.hProcess, pi.dwProcessId, job, in_wr, out_rd);
        return Status::ok();
    }
};

} // namespace

std::unique_ptr<ProcessHost> make_os_process_host() {
    return std::make_unique<Win32ProcessHost>();
}

} // namespace nexus::app::drivers

#endif // defined(_WIN32)
