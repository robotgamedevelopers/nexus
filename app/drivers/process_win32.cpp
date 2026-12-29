#include <cstdio>
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "child_process.h"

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
    Win32Handle(HANDLE proc, DWORD pid, HANDLE in_wr, HANDLE out_rd)
        : proc_(proc), pid_(pid), in_wr_(in_wr), out_rd_(out_rd), reader_(proto::kMaxVendorLineBytes) {}

    ~Win32Handle() override {
        if (in_wr_ != INVALID_HANDLE_VALUE) ::CloseHandle(in_wr_);
        if (out_rd_ != INVALID_HANDLE_VALUE) ::CloseHandle(out_rd_);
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
        return write_line_with_evidence(line).status;
    }

    ProcessWriteResult write_line_with_evidence(std::string_view line) override {
        if (in_wr_ == INVALID_HANDLE_VALUE) return {Status::failed("driver stdin closed"), true};
        if (line.size() > proto::kMaxWriteLineBytes) {
            return {Status::refused("line exceeds kMaxWriteLineBytes"), true};
        }
        std::string framed(line);
        framed.push_back('\n');
        std::size_t off = 0;
        while (off < framed.size()) {
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(framed.size() - off, 65536u));
            DWORD wrote = 0;
            if (!::WriteFile(in_wr_, framed.data() + off, chunk, &wrote, nullptr)) {
                const DWORD error = ::GetLastError();
                // WriteFile initializes the byte count to zero before doing work. On failure that
                // zero is no evidence that the pipe received nothing.
                return {Status::failed("WriteFile to driver stdin failed: win32 error " +
                                       std::to_string(error))};
            }
            if (wrote == 0) {
                return {Status::failed("WriteFile to driver stdin made zero progress"), off == 0};
            }
            off += static_cast<std::size_t>(wrote);
        }
        return {Status::ok()};
    }

    Status close_stdin() override {
        if (in_wr_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(in_wr_);
            in_wr_ = INVALID_HANDLE_VALUE;
        }
        return Status::ok();
    }

    Status read_lines(int timeout_ms, std::vector<std::string>& lines_out, bool& eof_out) override {
        read_slice_full_ = false;
        unsigned chunks = 0;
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
                    if (Status fs = finish_stdout(lines_out); !fs.is_ok()) return fs;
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
                        if (Status fs = finish_stdout(lines_out); !fs.is_ok()) return fs;
                        break;
                    }
                    return Status::failed("ReadFile driver stdout failed: win32 error " + std::to_string(err));
                }
                if (nr > 0) {
                    any_read = true;
                    // The same rule as the POSIX reader: a line that passes kMaxVendorLineBytes is reported by
                    // take_oversized_lines and not held; the lines around it come through.
                    Status fs = reader_.scan(std::string_view(buf, static_cast<std::size_t>(nr)),
                                             [&](std::string_view line) {
                                                 lines_out.emplace_back(line);
                                                 return Status::ok();
                                             });
                    if (!fs.is_ok()) return fs;
                }
                if (timeout_ms == 0 && ++chunks == kReadChunksPerTick) {
                    read_slice_full_ = true;
                    break;
                }
                continue;
            }
            if (any_read || timeout_ms <= 0 || ::GetTickCount64() >= deadline) break;
            ::Sleep(2);
        }
        return Status::ok();
    }

    bool read_slice_full() const override { return read_slice_full_; }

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
        /* Windows ends the root process only. force is ignored: TerminateProcess has no TERM-then-KILL
           grace, and this path does not create a job object, so a child the root already spawned is not signaled. */
        (void)force;
        if (proc_ != INVALID_HANDLE_VALUE && !reaped_ && !::TerminateProcess(proc_, 1)) {
            const DWORD error = ::GetLastError();
            return Status::failed("terminating Windows driver failed: error " + std::to_string(error));
        }
        return Status::ok();
    }

    std::int64_t pid() const override { return static_cast<std::int64_t>(pid_); }
    void take_oversized_lines(std::vector<proto::OversizedLine>& out) override { reader_.take_oversized(out); }

    // At the pipe's end, a last line with no newline is read, as v1's readline reads it (row 2.18).
    Status finish_stdout(std::vector<std::string>& lines_out) {
        return reader_.finish([&](std::string_view line) {
            lines_out.emplace_back(line);
            return Status::ok();
        });
    }

private:
    HANDLE proc_ = INVALID_HANDLE_VALUE;
    DWORD pid_ = 0;
    HANDLE in_wr_ = INVALID_HANDLE_VALUE;
    HANDLE out_rd_ = INVALID_HANDLE_VALUE;
    bool read_slice_full_ = false;
    bool reaped_ = false;
    std::optional<int> exit_status_;
    proto::LineReader reader_;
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

        HANDLE nul_err = INVALID_HANDLE_VALUE;
        HANDLE err_handle = ::GetStdHandle(STD_ERROR_HANDLE);
        if (err_handle == nullptr || err_handle == INVALID_HANDLE_VALUE) {
            nul_err = ::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            err_handle = nul_err;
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

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_rd;
        si.hStdOutput = out_wr;
        si.hStdError = err_handle;

        const std::wstring wexe = widen_utf8(exe);
        PROCESS_INFORMATION pi{};
        const BOOL ok = ::CreateProcessW(
            wexe.c_str(), cmd_mut.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env_block.data(), cwd_ptr, &si, &pi);

        ::CloseHandle(in_rd);
        ::CloseHandle(out_wr);
        if (nul_err != INVALID_HANDLE_VALUE) ::CloseHandle(nul_err);

        if (!ok) {
            const DWORD err = ::GetLastError();
            ::CloseHandle(in_wr);
            ::CloseHandle(out_rd);
            return Status::failed("CreateProcessW failed: win32 error " + std::to_string(err));
        }

        ::CloseHandle(pi.hThread);
        out = std::make_unique<Win32Handle>(pi.hProcess, pi.dwProcessId, in_wr, out_rd);
        return Status::ok();
    }
};

} // namespace

std::unique_ptr<ProcessHost> make_os_process_host() {
    return std::make_unique<Win32ProcessHost>();
}

} // namespace nexus::app::drivers

#endif // defined(_WIN32)
