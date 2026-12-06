#include "memory_loader.h"

#include "json.h"
#include "pq_sign.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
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
    real_out = path;
    return Status::ok();
#endif
}

Status run_git_direct(const std::string& repo_dir, const std::vector<std::string>& git_args, GitExecResult& out) {
#if !defined(_WIN32)
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0) return Status::failed("pipe failed");
    if (::pipe(err_pipe) != 0) {
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        return Status::failed("pipe failed");
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        return Status::failed("fork failed for git");
    }
    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]); ::close(out_pipe[1]);
        ::close(err_pipe[0]); ::close(err_pipe[1]);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) { ::dup2(devnull, STDIN_FILENO); ::close(devnull); }

        std::vector<char*> argv;
        std::vector<std::string> storage;
        storage.push_back("git");
        storage.push_back("-C");
        storage.push_back(repo_dir);
        for (const auto& a : git_args) storage.push_back(a);
        for (auto& s : storage) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execvp("git", argv.data());
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    auto read_all = [](int fd, std::string& dst) {
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            if (dst.size() < kMaxStartupContextBytes * 2) {
                dst.append(buf, static_cast<std::size_t>(n));
            }
        }
        ::close(fd);
    };
    out = GitExecResult{};
    read_all(out_pipe[0], out.stdout_bytes);
    read_all(err_pipe[0], out.stderr_bytes);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    out.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    return Status::ok();
#else
    (void)repo_dir; (void)git_args; (void)out;
    return Status::failed("run_git_direct not supported on Win32");
#endif
}

Status read_committed_instructions(const CommittedInstructionsRequest& req, CommittedInstructionsResult& out,
                                   const GitRunner& git_arg, const RealpathFn& realpath_arg) {
    out = CommittedInstructionsResult{};
    if (req.ai_name.empty() || !is_valid_identifier(req.harness) || req.home_repo_dir.empty() ||
        req.home_repo_dir[0] != '/' || !has_non_ws(req.prefix) || req.files.empty() || req.files.size() > 32) {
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
    if (!rt.is_ok() || real_top != real_home) {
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
    while (trimmed_home.size() > 1 && trimmed_home.back() == '/') trimmed_home.pop_back();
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
    (void)max_bytes;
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
