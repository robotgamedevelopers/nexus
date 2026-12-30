#include "memory_loader.h"

#include "json.h"
#include "pq_sign.h"
#include "rooms.h"
#include "startup_text.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <system_error>

#if !defined(_WIN32)
#include "spawn_posix.h"

#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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

bool is_word_character(std::uint32_t c) {
    static constexpr std::uint32_t kRuns[][2] = {
#include "word_characters.inc"
    };
    const auto after = std::upper_bound(std::begin(kRuns), std::end(kRuns), c,
                                        [](std::uint32_t v, const auto& run) { return v < run[0]; });
    return after != std::begin(kRuns) && c <= (*std::prev(after))[1];
}

// The character past ASCII at the front of `s`, and its length; 0 when it is not UTF-8.
std::size_t utf8_front(std::string_view s, std::uint32_t& c) {
    const auto at = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    const std::size_t n = at(0) >= 0xF0 ? 4 : at(0) >= 0xE0 ? 3 : 2;
    if (at(0) < 0xC2 || at(0) > 0xF4 || s.size() < n) return 0;
    c = at(0) & (0xFFu >> (n + 1));
    for (std::size_t i = 1; i < n; ++i) {
        if ((at(i) & 0xC0) != 0x80) return 0;
        c = (c << 6) | (at(i) & 0x3Fu);
    }
    if ((n == 3 && c < 0x800) || (n == 4 && c < 0x10000) || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return 0;
    return n;
}

bool is_valid_rel_file(std::string_view rel) {
    if (rel.empty()) return false;
    std::size_t start = 0;
    while (start <= rel.size()) {
        const std::size_t slash = rel.find('/', start);
        const std::string_view seg = (slash == std::string_view::npos) ? rel.substr(start)
                                                                       : rel.substr(start, slash - start);
        if (seg.empty() || seg == "." || seg == "..") return false;
        for (std::size_t i = 0; i < seg.size();) {
            const auto c = static_cast<unsigned char>(seg[i]);
            if (c < 0x80) {
                if (!(std::isalnum(c) || c == '_' || c == '.' || c == '-')) return false;
                ++i;
                continue;
            }
            std::uint32_t wide = 0;
            const std::size_t n = utf8_front(seg.substr(i), wide);
            if (n == 0 || !is_word_character(wide)) return false;
            i += n;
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

// A string as Python's json.dumps(..., ensure_ascii=False) writes it: \" \\ \n \r \t \b \f, any other byte below
// 0x20 as \u00XX, everything else (UTF-8 included) as it is.
std::string python_json_string(std::string_view v) {
    static const char* hex = "0123456789abcdef";
    std::string out = "\"";
    for (const char ch : v) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += hex[c >> 4];
                    out += hex[c & 0xf];
                } else {
                    out += ch;
                }
        }
    }
    out += "\"";
    return out;
}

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

Status run_git_direct(const std::string& repo_dir, const std::vector<std::string>& git_args, GitExecResult& out) {
#if !defined(_WIN32)
    namespace platform = nexus::core::platform;
    out = GitExecResult{};
    platform::Handle stdout_read, stdout_write, stderr_read, stderr_write;
    if (!posix_spawn_detail::make_pipe(stdout_read, stdout_write) ||
        !posix_spawn_detail::make_pipe(stderr_read, stderr_write)) {
        return Status::failed("pipe failed for git");
    }
    platform::Handle null_input(::open("/dev/null", O_RDONLY | O_CLOEXEC));
    if (!null_input.valid() || !posix_spawn_detail::move_above_stdio(null_input))
        return Status::failed("prepare /dev/null failed for git");

    platform::SpawnOptions options;
    options.argv = {"", "-C", repo_dir};
    options.argv.insert(options.argv.end(), git_args.begin(), git_args.end());
    options.handles = {{STDIN_FILENO, null_input.get()}, {STDOUT_FILENO, stdout_write.get()},
                       {STDERR_FILENO, stderr_write.get()}};

    std::string path;
    if (!platform::environment_value("PATH", path)) {
        std::vector<char> default_path(::confstr(_CS_PATH, nullptr, 0));
        path = !default_path.empty() && ::confstr(_CS_PATH, default_path.data(), default_path.size()) != 0
                   ? default_path.data() : "/bin:/usr/bin";
    }

    // Resolve each PATH entry before spawn. A relative or empty entry is relative to this process,
    // since git changes directories through its -C argument only after exec.
    std::error_code cwd_error;
    const auto cwd = std::filesystem::current_path(cwd_error);
    platform::Process child;
    std::size_t start = 0;
    for (;;) {
        const auto end = path.find(':', start);
        const auto directory = std::filesystem::path(path.substr(start, end - start));
        if (directory.is_absolute() || !cwd_error) {
            options.argv[0] = ((directory.is_absolute() ? directory : cwd / directory) / "git").string();
            const auto spawned = platform::Process::spawn(options, child);
            if (spawned.ok()) break;
            if (spawned.os_error == ENOEXEC) {
                // Match execvp's treatment of an executable text file without an interpreter line.
                options.argv.insert(options.argv.begin(), "/bin/sh");
                const auto shell = platform::Process::spawn(options, child);
                if (!shell.ok() && shell.os_error != ENOENT && shell.os_error != EACCES)
                    return Status::failed(shell.what);
                break;
            }
            if (spawned.os_error != ENOENT && spawned.os_error != ENOTDIR && spawned.os_error != EACCES)
                return Status::failed(spawned.what);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (!child.running()) {
        out.exit_status = 127;
        return Status::ok();
    }

    stdout_write.reset();
    stderr_write.reset();
    null_input.reset();
    pollfd outputs[] = {{static_cast<int>(stdout_read.get()), POLLIN, 0},
                        {static_cast<int>(stderr_read.get()), POLLIN, 0}};
    std::string* captures[] = {&out.stdout_bytes, &out.stderr_bytes};
    constexpr std::size_t capture_limit = kMaxStartupContextBytes * 2;
    while (outputs[0].fd >= 0 || outputs[1].fd >= 0) {
        const int ready = ::poll(outputs, 2, -1);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) return Status::failed("poll failed for git output");
        for (std::size_t i = 0; i < 2; ++i) {
            if (outputs[i].revents == 0) continue;
            char buf[4096];
            const ssize_t n = ::read(outputs[i].fd, buf, sizeof(buf));
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) return Status::failed("read failed for git output");
            if (n == 0) {
                outputs[i].fd = -1;
                continue;
            }
            auto& capture = *captures[i];
            const std::size_t room = capture_limit - capture.size();
            capture.append(buf, std::min<std::size_t>(static_cast<std::size_t>(n), room));
        }
    }

    platform::ExitStatus exit;
    if (const auto waited = child.wait(exit); !waited.ok()) return Status::failed(waited.what);
    out.exit_status = exit.signaled ? 128 : exit.code;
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

    std::vector<std::string> full_args = {"git", "-C", repo_dir};
    full_args.insert(full_args.end(), git_args.begin(), git_args.end());
    std::wstring cmdline;
    for (std::size_t i = 0; i < full_args.size(); ++i) {
        if (i > 0) cmdline.push_back(L' ');
        cmdline += quote_win_arg(widen_utf8(full_args[i]));
    }
    std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
    cmd_mut.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = (nul_in != INVALID_HANDLE_VALUE) ? nul_in : ::GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out_wr;
    si.hStdError = err_wr;

    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                     nullptr, nullptr, &si, &pi);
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

    // v1: json.dumps(definition, ensure_ascii=False), its keys in the row's order and Python's ", " and ": ".
    std::string def_json = "{";
    auto add_field = [&](const char* key, const std::string& value) {
        if (def_json.size() > 1) def_json += ", ";
        def_json += python_json_string(key) + ": " + python_json_string(value);
    };
    add_field("name", req.ai_name);
    add_field("harness", req.harness);
    if (!req.model.empty()) add_field("model", req.model);
    if (!req.pronouns.empty()) add_field("pronouns", req.pronouns);
    if (!req.note.empty()) add_field("note", req.note);
    def_json += "}";

    std::vector<std::string> pieces;
    pieces.push_back(req.prefix);
    pieces.push_back(home_line);
    pieces.push_back("nova-config friend: " + (req.definition_json.empty() ? def_json : req.definition_json));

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
        // v1 committed_home_file: the blob's size first, so one past the startup context's bound is never read.
        GitExecResult size_res;
        Status ss = git(req.home_repo_dir, {"cat-file", "-s", revision + ":" + file}, size_res);
        if (!ss.is_ok() || size_res.exit_status != 0) {
            return Status::refused(req.ai_name + ": cannot read committed blob " + revision + ":" + file);
        }
        const std::string size_text = trim_right_ws(size_res.stdout_bytes);
        if (size_text.empty() || size_text.size() > 19 ||
            size_text.find_first_not_of("0123456789") != std::string::npos ||
            std::stoull(size_text) > kMaxStartupContextBytes) {
            return Status::refused(req.ai_name + ": " + file + " exceeds the startup context limit");
        }
        GitExecResult cat_res;
        Status cs = git(req.home_repo_dir, {"cat-file", "blob", revision + ":" + file}, cat_res);
        if (!cs.is_ok() || cat_res.exit_status != 0) {
            return Status::refused(req.ai_name + ": cannot read committed blob " + revision + ":" + file);
        }
        if (cat_res.stdout_bytes.find('\0') != std::string::npos || !has_non_ws(cat_res.stdout_bytes) ||
            !valid_utf8(cat_res.stdout_bytes)) {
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

Status open_own_memory(const std::vector<std::string>& written, const std::string& memory_dir, OwnMemory& out) {
    out = {};
#if defined(_WIN32)
    (void)written;
    (void)memory_dir;
#else
    // A directory on the way is only passed through: it may be one this user cannot list.
#if defined(O_PATH)
    constexpr int kPass = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#elif defined(O_SEARCH)
    constexpr int kPass = O_SEARCH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#else
    constexpr int kPass = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
#endif
    const auto refuse = [&](const std::string& why) {
        return Status::refused("the AI's memory directory " + memory_dir + " cannot be opened: " + why);
    };
    if (memory_dir.empty() || memory_dir[0] != '/') return refuse("it is not an absolute path");
    std::vector<struct stat> own;
    for (const std::string& dir : written) {
        struct stat st{};
        if (!dir.empty() && dir[0] == '/' && ::stat(dir.c_str(), &st) == 0) own.push_back(st);
    }
    // The parts still to take, the next one last.
    std::vector<std::string> parts;
    const auto put = [&parts](const std::string& path) {
        std::size_t end = path.size();
        while (end > 0) {
            const std::size_t slash = path.rfind('/', end - 1);
            const std::size_t from = slash == std::string::npos ? 0 : slash + 1;
            if (from < end && path.compare(from, end - from, ".") != 0) parts.push_back(path.substr(from, end - from));
            end = slash == std::string::npos ? 0 : slash;
        }
    };
    put(memory_dir);
    int at = ::open("/", kPass);
    for (int links = 0; at >= 0 && !parts.empty();) {
        const std::string part = parts.back();
        parts.pop_back();
        const int next = ::openat(at, part.c_str(), parts.empty() ? O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC : kPass);
        if (next < 0) {
            const int error = errno;
            char to[4096];
            const ssize_t n = ::readlinkat(at, part.c_str(), to, sizeof(to));
            if (n <= 0 || n == static_cast<ssize_t>(sizeof(to))) {
                ::close(at);
                return refuse(std::generic_category().message(error));
            }
            // Where the AI writes, a link is of its making; and one in the memory's own place may have been.
            if (out.inside || parts.empty() || ++links > 40) {
                ::close(at);
                return refuse(part + " is a link, which is not followed there");
            }
            const std::string target(to, static_cast<std::size_t>(n));
            put(target);
            if (target[0] != '/') continue;
        }
        ::close(at);
        at = next >= 0 ? next : ::open("/", kPass);
        struct stat st{};
        if (at < 0 || ::fstat(at, &st) != 0) break;
        out.inside = out.inside || std::any_of(own.begin(), own.end(), [&st](const struct stat& d) {
            return d.st_dev == st.st_dev && d.st_ino == st.st_ino;
        });
    }
    if (at < 0 || !parts.empty()) {
        const int error = errno;
        if (at >= 0) ::close(at);
        return refuse(std::generic_category().message(error));
    }
    out.fd = at;
#endif
    return Status::ok();
}

Status open_memory_dir(const std::string& memory_dir, const std::string& server_home,
                       const std::vector<std::string>& keep_out) {
    Status vs = validate_memory_dir(memory_dir, server_home, keep_out);
    if (!vs.is_ok()) return Status::refused("the AI's memory directory cannot be used: " + vs.message());
#if !defined(_WIN32)
    struct stat st{};
    if (::stat(memory_dir.c_str(), &st) != 0) {
        std::string own = server_home;
        while (own.size() > 1 && own.back() == '/') own.pop_back();
        own += "/.nexus/";
        if (errno != ENOENT || memory_dir.rfind(own, 0) != 0) {
            return Status::refused("the AI's memory directory " + memory_dir + " does not exist");
        }
        for (std::size_t i = own.size(); i <= memory_dir.size(); ++i) {
            if (i != memory_dir.size() && memory_dir[i] != '/') continue;
            if (::mkdir(memory_dir.substr(0, i).c_str(), 0700) != 0 && errno != EEXIST) {
                return Status::refused("cannot make the AI's memory directory " + memory_dir + ": errno " +
                                       std::to_string(errno));
            }
        }
        // Checked again as it now resolves: a link above it must not have led the new directory elsewhere.
        vs = validate_memory_dir(memory_dir, server_home, keep_out);
        if (!vs.is_ok()) return Status::refused("the AI's memory directory cannot be used: " + vs.message());
        if (::stat(memory_dir.c_str(), &st) != 0) {
            return Status::refused("the AI's memory directory " + memory_dir + " does not exist");
        }
    }
    if (!S_ISDIR(st.st_mode)) return Status::refused("the AI's memory directory " + memory_dir + " is not a directory");
    if (st.st_uid != ::getuid()) {
        return Status::refused("the AI's memory directory " + memory_dir + " belongs to another user");
    }
#endif
    return Status::ok();
}

std::string compose_startup_context(Harness harness, std::string_view committed_prompt,
                                    std::string_view memory_markdown, std::string_view project_dir,
                                    bool include_project_tools, bool native_bus_sender, bool child_batches,
                                    const std::vector<std::string>& grok_efforts,
                                    const std::optional<std::vector<MuseChildModel>>& child_models) {
    std::string out(committed_prompt);
    if (native_bus_sender) {
        out += "\nUse nexus_bus_send to send or reply as yourself. Keep routine sends and their receipts out of the "
               "conversation unless the person asks.";
    }
    // v1 driver.py:1766-1809, in its order. Claude and Codex work with their own shells, so none of it is theirs.
    if (include_project_tools && uses_project_shell(harness)) {
        std::string project(project_dir);
        if (!project_dir.empty()) {
            (void)posix_realpath(std::string(project_dir), project);
            out += "\nYour assigned project is " + project +
                   ". Use the nexus_project project_shell tool there for files, Git, builds, tests and your project "
                   "initialization.";
        }
        if (harness == Harness::Muse) {
            out += "\nMuse's own shell and file tools are off here by design: your shell is the nexus MCP tool "
                   "mcp__nexus__project_shell.";
            out += muse_subagent_instructions(child_models);
        } else if (harness == Harness::Grok) {
            out += "\nFind nexus_project tools with search_tool. Only use_tool with listed names. Board actions use "
                   "nexus_project__nexus_bus_status. A refused call can cancel all children. Tell workers too. Direct "
                   "children need subagent_type nexus-worker (depth 1).";
            if (child_batches) {
                out += " For parallel independent work call nexus_project__nexus_child_batch once with action submit, "
                       "tasks and the requested limit. Batches refill automatically.";
            }
            out += " Background children can outlive your reply.\n";
            out += kChildChoice;
            out += " nexus-worker runs at medium";
            // v1 grok_account.py child_line. An AI is not told of types that are not there: none before its account's
            // first answer.
            std::string levels;
            const auto types = grok_worker_types(grok_efforts);
            for (const auto& effort : grok_efforts) {
                if (effort != "medium" && types.count("nexus-worker-" + effort)) levels += (levels.empty() ? "" : ", ") + effort;
            }
            if (!levels.empty()) out += ", nexus-worker-<effort> (" + levels + ") at that effort";
            out += child_batches ? "; a nexus_child_batch task takes an effort." : ".";
        } else {
            out += "\nYou can start sub-agents with invoke_subagent, TypeName nexus-worker: each has your nexus tools "
                   "and no others.";
        }
        if (!project_dir.empty()) out += place_text(project);
    }
    if (!memory_markdown.empty()) {
        out += "\n\n# MEMORY.md\n\n";
        out += memory_markdown;
    }
    return out;
}

} // namespace nexus::app::drivers
