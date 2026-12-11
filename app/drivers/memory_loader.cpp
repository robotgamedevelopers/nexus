#include "memory_loader.h"

#include "json.h"
#include "pq_sign.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#endif

namespace nexus::app::drivers {

namespace {

bool is_valid_identifier(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    const unsigned char f = static_cast<unsigned char>(s.front());
    if (!std::isalnum(f)) return false;
    for (unsigned char c : s) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == ':' || c == '/' || c == '-')) return false;
    }
    return true;
}

bool is_valid_rel_file(std::string_view rel) {
    if (rel.empty()) return false;
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t slash = rel.find('/', start);
        const std::string_view seg = (slash == std::string_view::npos) ? rel.substr(start)
                                                                       : rel.substr(start, slash - start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        for (unsigned char c : seg) {
            if (!(std::isalnum(c) || c == '_' || c == '.' || c == '-')) return false;
        }
        if (slash == std::string_view::npos) break;
        start = slash + 1;
    }
    return true;
}

std::string trim_right_ws(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    return s;
}

bool has_non_ws(std::string_view s) {
    for (unsigned char c : s) {
        if (!std::isspace(c)) return true;
    }
    return false;
}

bool is_drive_abs(std::string_view p) {
    return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' &&
           (p[2] == '/' || p[2] == '\\');
}

bool is_abs_path(std::string_view p) {
    return (!p.empty() && p[0] == '/') || is_drive_abs(p);
}

bool paths_equal(std::string_view a, std::string_view b) {
#if defined(_WIN32)
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const char ca = (a[i] == '\\') ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(a[i])));
        const char cb = (b[i] == '\\') ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(b[i])));
        if (ca != cb) return false;
    }
    return true;
#else
    return a == b;
#endif
}

#if defined(_WIN32)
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
#endif

} // namespace

Status posix_realpath(const std::string& path, std::string& real_out) {
#if !defined(_WIN32)
    char* resolved = ::realpath(path.c_str(), nullptr);
    if (!resolved) {
        return Status::failed("realpath(" + path + ") failed: errno " + std::to_string(errno));
    }
    real_out = resolved;
    std::free(resolved);
    return Status::ok();
#else
    std::error_code ec;
    const std::filesystem::path c = std::filesystem::canonical(std::filesystem::path(path), ec);
    if (ec) {
        return Status::failed("canonical(" + path + ") failed: " + ec.message());
    }
    std::string s = c.generic_string();
    if (s.size() >= 2 && s[1] == ':' && std::isalpha(static_cast<unsigned char>(s[0]))) {
        s[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
    }
    real_out = std::move(s);
    return Status::ok();
#endif
}

std::vector<std::string> build_hardened_git_argv(std::string_view git_bin, std::string_view repo_dir,
                                                 const std::vector<std::string>& git_args, bool is_windows) {
    const std::string null_dev = is_windows ? "NUL" : "/dev/null";
    std::vector<std::string> argv;
    argv.reserve(26 + git_args.size());
    argv.emplace_back(git_bin);
    argv.emplace_back("--no-optional-locks");
    // Neutralise repo-controlled .git/config execution vectors (fable-whole.md H13).
    argv.emplace_back("-c"); argv.emplace_back("protocol.allow=never");
    argv.emplace_back("-c"); argv.emplace_back("protocol.ext.allow=never");
    argv.emplace_back("-c"); argv.emplace_back("core.fsmonitor=false");
    argv.emplace_back("-c"); argv.emplace_back("core.hooksPath=" + null_dev);
    argv.emplace_back("-c"); argv.emplace_back("core.sshCommand=false");
    argv.emplace_back("-c"); argv.emplace_back("core.pager=cat");
    argv.emplace_back("-c"); argv.emplace_back("credential.helper=");
    argv.emplace_back("-c"); argv.emplace_back("diff.external=");
    argv.emplace_back("-c"); argv.emplace_back("core.attributesFile=" + null_dev);
    argv.emplace_back("-c"); argv.emplace_back("core.excludesFile=" + null_dev);
    argv.emplace_back("-c"); argv.emplace_back("safe.bareRepository=explicit");
    argv.emplace_back("-C");
    argv.emplace_back(repo_dir);
    for (const auto& a : git_args) argv.push_back(a);
    return argv;
}

std::vector<std::string> build_hardened_git_env(bool is_windows) {
    const std::string null_dev = is_windows ? "NUL" : "/dev/null";
    std::vector<std::string> env;
    // Block promisor lazy-fetch, all transport protocols, system/global configs, and prompts (fable-whole.md H13).
    env.emplace_back("GIT_NO_LAZY_FETCH=1");
    env.emplace_back("GIT_ALLOW_PROTOCOL=");
    env.emplace_back("GIT_CONFIG_NOSYSTEM=1");
    env.emplace_back("GIT_CONFIG_GLOBAL=" + null_dev);
    env.emplace_back("GIT_TERMINAL_PROMPT=0");
    env.emplace_back("GIT_ASKPASS=");
    env.emplace_back("GIT_SSH_COMMAND=false");
    env.emplace_back("GIT_PAGER=cat");
    env.emplace_back("LC_ALL=C");
    if (!is_windows) {
        env.emplace_back("PATH=/usr/bin:/bin");
    }
    return env;
}

namespace {
#if !defined(_WIN32)
std::string resolve_trusted_posix_git() {
    static constexpr const char* kTrustedGitPaths[] = {
        "/usr/bin/git",
        "/opt/homebrew/bin/git",
        "/usr/local/bin/git",
        "/bin/git",
    };
    for (const char* p : kTrustedGitPaths) {
        if (::access(p, X_OK) == 0) return std::string(p);
    }
    return {};
}

std::uint64_t monotonic_ms() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}
#endif
} // namespace

Status run_git_direct(const std::string& repo_dir, const std::vector<std::string>& git_args, GitExecResult& out) {
#if !defined(_WIN32)
    out = GitExecResult{};
    const std::string git_bin = resolve_trusted_posix_git();
    if (git_bin.empty()) {
        return Status::failed("trusted absolute git binary not found");
    }

    // Build argv and scrubbed envp strictly before fork() (async-signal-safe; never inherits parent environ).
    std::vector<std::string> arg_storage = build_hardened_git_argv(git_bin, repo_dir, git_args, false);
    std::vector<char*> argv;
    argv.reserve(arg_storage.size() + 1);
    for (auto& s : arg_storage) argv.push_back(s.data());
    argv.push_back(nullptr);

    std::vector<std::string> env_storage = build_hardened_git_env(false);
    std::vector<char*> envp;
    envp.reserve(env_storage.size() + 1);
    for (auto& s : env_storage) envp.push_back(s.data());
    envp.push_back(nullptr);

    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0) return Status::failed("pipe failed");
    if (::pipe(err_pipe) != 0) {
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        return Status::failed("pipe failed");
    }
    (void)::fcntl(out_pipe[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(err_pipe[0], F_SETFD, FD_CLOEXEC);

    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return Status::failed("fork failed for git");
    }
    if (pid == 0) {
        (void)::setpgid(0, 0);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) { ::dup2(devnull, STDIN_FILENO); ::close(devnull); }
        ::execve(git_bin.c_str(), argv.data(), envp.data());
        ::_exit(127);
    }
    (void)::setpgid(pid, pid);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    (void)::fcntl(out_pipe[0], F_SETFL, ::fcntl(out_pipe[0], F_GETFL) | O_NONBLOCK);
    (void)::fcntl(err_pipe[0], F_SETFL, ::fcntl(err_pipe[0], F_GETFL) | O_NONBLOCK);

    // Drain stdout and stderr concurrently via poll() with a bounded deadline (drivers.md L5).
    static constexpr std::uint64_t kGitDeadlineMs = 10000;
    const std::uint64_t deadline_ms = monotonic_ms() + kGitDeadlineMs;
    int out_fd = out_pipe[0];
    int err_fd = err_pipe[0];
    bool timed_out = false;

    auto drain_fd = [](int& fd, std::string& dst) {
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n > 0) {
                const std::size_t cap = kMaxStartupContextBytes * 2;
                if (dst.size() < cap) {
                    const std::size_t room = cap - dst.size();
                    dst.append(buf, std::min<std::size_t>(static_cast<std::size_t>(n), room));
                }
                continue;
            }
            if (n == 0) {
                ::close(fd);
                fd = -1;
                return;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            ::close(fd);
            fd = -1;
            return;
        }
    };

    while (out_fd >= 0 || err_fd >= 0) {
        const std::uint64_t now = monotonic_ms();
        if (now >= deadline_ms) {
            timed_out = true;
            break;
        }
        struct pollfd pfds[2]{};
        nfds_t nfds = 0;
        int out_slot = -1;
        int err_slot = -1;
        if (out_fd >= 0) {
            out_slot = static_cast<int>(nfds);
            pfds[nfds++] = pollfd{out_fd, POLLIN, 0};
        }
        if (err_fd >= 0) {
            err_slot = static_cast<int>(nfds);
            pfds[nfds++] = pollfd{err_fd, POLLIN, 0};
        }
        const std::uint64_t rem = deadline_ms - now;
        const int wait_ms = static_cast<int>(std::min<std::uint64_t>(rem, 100));
        const int pr = ::poll(pfds, nfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        if (out_slot >= 0 && (pfds[out_slot].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
            drain_fd(out_fd, out.stdout_bytes);
        }
        if (err_slot >= 0 && (pfds[err_slot].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
            drain_fd(err_fd, out.stderr_bytes);
        }
    }

    if (out_fd >= 0) ::close(out_fd);
    if (err_fd >= 0) ::close(err_fd);

    if (timed_out) {
        (void)::kill(-pid, SIGKILL);
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        return Status::failed("git timed out after " + std::to_string(kGitDeadlineMs) + " ms");
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    out.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    return Status::ok();
#else
    out = GitExecResult{};
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE out_rd = INVALID_HANDLE_VALUE, out_wr = INVALID_HANDLE_VALUE;
    HANDLE err_rd = INVALID_HANDLE_VALUE, err_wr = INVALID_HANDLE_VALUE;
    if (!::CreatePipe(&out_rd, &out_wr, &sa, 0)) return Status::failed("CreatePipe stdout failed");
    if (!::CreatePipe(&err_rd, &err_wr, &sa, 0)) {
        ::CloseHandle(out_rd); ::CloseHandle(out_wr);
        return Status::failed("CreatePipe stderr failed");
    }
    (void)::SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    (void)::SetHandleInformation(err_rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul_in = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    std::vector<std::string> full_args = build_hardened_git_argv("git", repo_dir, git_args, true);
    std::wstring cmdline;
    for (std::size_t i = 0; i < full_args.size(); ++i) {
        if (i > 0) cmdline.push_back(L' ');
        cmdline += quote_win_arg(widen_utf8(full_args[i]));
    }
    std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
    cmd_mut.push_back(L'\0');

    // Minimal scrubbed Unicode environment block (only OS loader vars + hardened GIT_* vars).
    std::vector<std::wstring> env_entries;
    static constexpr const wchar_t* kKeepWinVars[] = {L"SYSTEMROOT", L"WINDIR", L"TEMP", L"TMP", L"PATH"};
    for (const wchar_t* k : kKeepWinVars) {
        const DWORD len = ::GetEnvironmentVariableW(k, nullptr, 0);
        if (len > 0) {
            std::wstring val(len, L'\0');
            const DWORD got = ::GetEnvironmentVariableW(k, val.data(), len);
            if (got > 0) {
                val.resize(got);
                env_entries.push_back(std::wstring(k) + L"=" + val);
            }
        }
    }
    for (const auto& kv : build_hardened_git_env(true)) {
        env_entries.push_back(widen_utf8(kv));
    }
    std::wstring env_block;
    for (const auto& e : env_entries) {
        env_block.append(e);
        env_block.push_back(L'\0');
    }
    env_block.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = (nul_in != INVALID_HANDLE_VALUE) ? nul_in : ::GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out_wr;
    si.hStdError = err_wr;

    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, TRUE,
                                     CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                     env_block.data(), nullptr, &si, &pi);
    ::CloseHandle(out_wr);
    ::CloseHandle(err_wr);
    if (nul_in != INVALID_HANDLE_VALUE) ::CloseHandle(nul_in);
    if (!ok) {
        ::CloseHandle(out_rd);
        ::CloseHandle(err_rd);
        return Status::failed("CreateProcessW failed for git: win32 error " + std::to_string(::GetLastError()));
    }
    ::CloseHandle(pi.hThread);

    auto drain_pipe = [](HANDLE& h, std::string& dst) -> bool {
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD avail = 0;
        if (!::PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
            ::CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            return false;
        }
        if (avail == 0) return false;
        char buf[4096];
        const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
        DWORD nr = 0;
        if (!::ReadFile(h, buf, want, &nr, nullptr) || nr == 0) {
            ::CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            return false;
        }
        if (dst.size() < kMaxStartupContextBytes * 2) {
            const std::size_t room = (kMaxStartupContextBytes * 2) - dst.size();
            dst.append(buf, std::min<std::size_t>(static_cast<std::size_t>(nr), room));
        }
        return true;
    };

    while (out_rd != INVALID_HANDLE_VALUE || err_rd != INVALID_HANDLE_VALUE) {
        const bool a = drain_pipe(out_rd, out.stdout_bytes);
        const bool b = drain_pipe(err_rd, out.stderr_bytes);
        if (!a && !b) {
            if (::WaitForSingleObject(pi.hProcess, 5) == WAIT_OBJECT_0) {
                while (drain_pipe(out_rd, out.stdout_bytes) || drain_pipe(err_rd, out.stderr_bytes)) {}
                if (out_rd != INVALID_HANDLE_VALUE) { ::CloseHandle(out_rd); out_rd = INVALID_HANDLE_VALUE; }
                if (err_rd != INVALID_HANDLE_VALUE) { ::CloseHandle(err_rd); err_rd = INVALID_HANDLE_VALUE; }
            }
        }
    }
    ::WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 128;
    ::GetExitCodeProcess(pi.hProcess, &code);
    ::CloseHandle(pi.hProcess);
    out.exit_status = static_cast<int>(code);
    return Status::ok();
#endif
}

Status read_committed_instructions(const CommittedInstructionsRequest& req, CommittedInstructionsResult& out,
                                   const GitRunner& git_arg, const RealpathFn& realpath_arg) {
    out = CommittedInstructionsResult{};
    if (req.ai_name.empty() || !is_valid_identifier(req.harness) || !is_abs_path(req.home_repo_dir) ||
        !has_non_ws(req.prefix) || req.files.empty() || req.files.size() > 32) {
        return Status::refused("invalid committed instructions startup definition for AI '" + req.ai_name + "'");
    }

    const GitRunner git = git_arg ? git_arg : GitRunner(run_git_direct);
    const RealpathFn realpath_fn = realpath_arg ? realpath_arg : RealpathFn(posix_realpath);

    std::string real_home;
    Status rs = realpath_fn(req.home_repo_dir, real_home);
    if (!rs.is_ok()) return rs;

    GitExecResult top_res;
    Status ts = git(req.home_repo_dir, {"rev-parse", "--show-toplevel"}, top_res);
    if (!ts.is_ok() || top_res.exit_status != 0) {
        return Status::refused(req.ai_name + "'s home checkout is not a git repository: " + req.home_repo_dir);
    }
    std::string real_top;
    Status rt = realpath_fn(trim_right_ws(top_res.stdout_bytes), real_top);
    if (!rt.is_ok() || !paths_equal(real_top, real_home)) {
        return Status::refused(req.ai_name + "'s home must be the root of its git checkout (" + real_home + ")");
    }

    GitExecResult rev_res;
    Status vs = git(req.home_repo_dir, {"rev-parse", "--verify", "HEAD^{commit}"}, rev_res);
    if (!vs.is_ok() || rev_res.exit_status != 0) {
        return Status::refused(req.ai_name + "'s home has no committed HEAD^{commit} revision");
    }
    const std::string revision = trim_right_ws(rev_res.stdout_bytes);
    if (revision.size() < 7) {
        return Status::refused(req.ai_name + ": invalid HEAD^{commit} revision");
    }

    std::string trimmed_home = req.home_repo_dir;
    while (trimmed_home.size() > 1 && (trimmed_home.back() == '/' || trimmed_home.back() == '\\') &&
           !(trimmed_home.size() == 3 && trimmed_home[1] == ':')) {
        trimmed_home.pop_back();
    }
    const std::string home_line = "Home checkout: " + real_home +
                                  (real_home == trimmed_home ? "" : " (the same folder as " + trimmed_home +
                                                                        ", a link to it)");

    JsonValue::Object def_obj;
    def_obj["name"] = req.ai_name;
    def_obj["harness"] = req.harness;
    if (!req.model.empty()) def_obj["model"] = req.model;
    if (!req.pronouns.empty()) def_obj["pronouns"] = req.pronouns;
    if (!req.note.empty()) def_obj["note"] = req.note;

    std::vector<std::string> pieces;
    pieces.push_back(req.prefix);
    pieces.push_back(home_line);
    pieces.push_back("nova-config friend: " + JsonValue(std::move(def_obj)).dump());

    for (const auto& file : req.files) {
        if (!is_valid_rel_file(file)) {
            return Status::refused(req.ai_name + ": invalid relative startup file path '" + file + "'");
        }
        GitExecResult ls_res;
        Status ls = git(req.home_repo_dir, {"ls-tree", "-z", revision, "--", file}, ls_res);
        if (!ls.is_ok() || ls_res.exit_status != 0) {
            return Status::refused(req.ai_name + ": cannot inspect committed tree for " + file);
        }
        const bool is_blob = ls_res.stdout_bytes.rfind("100644 blob ", 0) == 0 ||
                             ls_res.stdout_bytes.rfind("100755 blob ", 0) == 0;
        if (!is_blob) {
            return Status::refused(req.ai_name + ": " + file + " is not a committed regular file at HEAD^{commit}");
        }
        GitExecResult cat_res;
        Status cs = git(req.home_repo_dir, {"cat-file", "blob", revision + ":" + file}, cat_res);
        if (!cs.is_ok() || cat_res.exit_status != 0) {
            return Status::refused(req.ai_name + ": cannot read committed blob " + revision + ":" + file);
        }
        if (cat_res.stdout_bytes.find('\0') != std::string::npos || !has_non_ws(cat_res.stdout_bytes)) {
            return Status::refused(req.ai_name + ": " + file + " must be non-empty UTF-8 text");
        }
        pieces.push_back("# " + file + "\n\n" + cat_res.stdout_bytes);
    }

    std::string combined;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        if (i > 0) combined += "\n\n";
        combined += pieces[i];
        if (combined.size() > kMaxStartupContextBytes) {
            return Status::refused(req.ai_name + "'s committed startup context exceeds maximum bytes");
        }
    }

    out.commit_sha = revision;
    out.real_home_dir = real_home;
    out.sha256_hex = sha256_hex(ByteSpan(reinterpret_cast<const std::uint8_t*>(combined.data()), combined.size()));
    out.prompt_text = std::move(combined);
    return Status::ok();
}

Status read_memory_markdown(std::string_view memory_dir, std::string_view server_home,
                            const std::vector<std::string>& keep_out, std::string& content_out,
                            std::size_t max_bytes) {
    content_out.clear();
    Status vs = validate_memory_dir(memory_dir, server_home, keep_out);
    if (!vs.is_ok()) return vs;

#if !defined(_WIN32)
    const std::string dir_str(memory_dir);
    const int dfd = ::open(dir_str.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd < 0) {
        if (errno == ENOENT) return Status::ok();
        return Status::failed("cannot open AI memory directory " + dir_str + ": errno " + std::to_string(errno));
    }
    const int mfd = ::openat(dfd, "MEMORY.md", O_RDONLY | O_NOFOLLOW);
    ::close(dfd);
    if (mfd < 0) {
        if (errno == ENOENT) return Status::ok();
        return Status::refused("cannot open MEMORY.md safely (symlink or permission error): errno " +
                               std::to_string(errno));
    }
    struct stat st{};
    if (::fstat(mfd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(mfd);
        return Status::refused("MEMORY.md must be a regular file");
    }
    if (static_cast<std::size_t>(st.st_size) > max_bytes) {
        ::close(mfd);
        return Status::refused("MEMORY.md exceeds maximum size");
    }
    std::string buf;
    buf.reserve(static_cast<std::size_t>(st.st_size));
    char tmp[4096];
    for (;;) {
        const ssize_t n = ::read(mfd, tmp, sizeof(tmp));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(mfd);
            return Status::failed("failed reading MEMORY.md");
        }
        if (n == 0) break;
        if (buf.size() + static_cast<std::size_t>(n) > max_bytes) {
            ::close(mfd);
            return Status::refused("MEMORY.md exceeded maximum size while reading");
        }
        buf.append(tmp, static_cast<std::size_t>(n));
    }
    ::close(mfd);
    if (buf.find('\0') != std::string::npos) {
        return Status::refused("MEMORY.md contains binary NUL byte");
    }
    content_out = std::move(buf);
    return Status::ok();
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir{std::string(memory_dir)};
    if (!fs::exists(dir, ec)) return Status::ok();
    if (fs::is_symlink(dir, ec)) {
        return Status::refused("cannot open AI memory directory safely (symlink)");
    }
    const fs::path file = dir / "MEMORY.md";
    if (!fs::exists(file, ec)) return Status::ok();
    if (fs::is_symlink(file, ec) || !fs::is_regular_file(file, ec)) {
        return Status::refused("MEMORY.md must be a regular file");
    }
    const auto sz = fs::file_size(file, ec);
    if (ec || sz > max_bytes) {
        return Status::refused("MEMORY.md exceeds maximum size");
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) return Status::refused("cannot open MEMORY.md");
    std::string buf(static_cast<std::size_t>(sz), '\0');
    if (sz > 0 && !in.read(buf.data(), static_cast<std::streamsize>(sz))) {
        return Status::failed("failed reading MEMORY.md");
    }
    if (buf.find('\0') != std::string::npos) {
        return Status::refused("MEMORY.md contains binary NUL byte");
    }
    content_out = std::move(buf);
    return Status::ok();
#endif
}

std::string compose_startup_context(Harness harness, std::string_view committed_prompt,
                                    std::string_view memory_markdown, std::string_view project_dir,
                                    bool include_project_tools, bool native_bus_sender) {
    std::string out(committed_prompt);
    if (native_bus_sender) {
        out += "\nUse nexus_bus_send to send or reply as yourself. Keep routine sends and their receipts out of the "
               "conversation unless the person asks.";
    }
    if (!project_dir.empty() && include_project_tools) {
        out += "\nYour assigned project is " + std::string(project_dir) +
               ". Use the nexus_project project_shell tool there for files, Git, builds, tests and your project initialization.";
    }
    if (harness == Harness::Antigravity && include_project_tools) {
        out += "\nYou can start sub-agents with invoke_subagent, TypeName nexus-worker: each has your nexus tools and no others.";
    } else if (harness == Harness::Muse && include_project_tools) {
        out += muse_subagent_instructions();
    } else if (harness == Harness::Grok && include_project_tools) {
        out += "\nYour nexus tools are MCP tools of the nexus_project server: find them with search_tool and call them "
               "with use_tool by their full names, for example nexus_project__project_shell.";
    }
    if (!memory_markdown.empty()) {
        out += "\n\n# MEMORY.md\n\n";
        out += memory_markdown;
    }
    return out;
}

} // namespace nexus::app::drivers
