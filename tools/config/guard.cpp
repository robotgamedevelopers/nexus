#include "config.hpp"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace nexus::config {
namespace {

constexpr const char* kGuardFormat = "--format=%H%x1f%P%x1f%an%x1f%ae%x1f%cn%x1f%ce%x1f%B";
constexpr size_t kMaxGuardLogBytes = 4U << 20;

std::string to_lower_str(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim_ws(std::string_view s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

bool is_hex_str(std::string_view s, bool lower_only) {
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                        (!lower_only && c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

bool all_zeros(std::string_view s) {
    for (char c : s) {
        if (c != '0') return false;
    }
    return true;
}

Status read_guard_rules(const std::string& name, GuardRules& out) {
    const int fd = ::open(name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return Status::Error("install commit-guard rules in the fleet-config directory");
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 65536 ||
        (st.st_mode & 0022) != 0 || st.st_uid != ::geteuid()) {
        ::close(fd);
        return Status::Error("invalid commit-guard rules file");
    }
    std::string raw;
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return Status::Error("could not read commit-guard rules");
        }
        if (n == 0) break;
        raw.append(buf, static_cast<size_t>(n));
        if (raw.size() > 65536) {
            ::close(fd);
            return Status::Error("could not read commit-guard rules");
        }
    }
    ::close(fd);
    std::string err;
    if (!parse_guard_rules(raw, out, err)) {
        return Status::Error(err);
    }
    return Status::Ok();
}

Status read_guard_log(const std::string& project, const std::vector<std::string>& revisions,
                      std::vector<GuardCommit>& commits) {
    int pipefd[2] = {-1, -1};
#ifdef __linux__
    if (::pipe2(pipefd, O_CLOEXEC) != 0) {
        return Status::Error("read commits in the bound project: pipe failed");
    }
#else
    if (::pipe(pipefd) != 0) {
        return Status::Error("read commits in the bound project: pipe failed");
    }
    (void)::fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
#endif

    const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    const pid_t pid = ::fork();
    if (pid < 0) {
        if (devnull >= 0) ::close(devnull);
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return Status::Error("read commits in the bound project: fork failed");
    }
    if (pid == 0) {
        (void)::dup2(pipefd[1], STDOUT_FILENO);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::close(pipefd[0]);
        ::close(pipefd[1]);

        std::vector<std::string> args = {
            "/usr/bin/git", "--no-replace-objects", "--no-pager", "-C", project,
            "-c", "log.showSignature=false", "log", "--no-decorate", "--no-notes",
            "--no-show-signature", "-z", kGuardFormat};
        for (const auto& r : revisions) args.push_back(r);
        args.emplace_back("--");

        std::vector<char*> c_args;
        c_args.reserve(args.size() + 1);
        for (auto& a : args) c_args.push_back(const_cast<char*>(a.c_str()));
        c_args.push_back(nullptr);

        const char* env_strs[] = {
            "PATH=/usr/bin:/bin",
            "GIT_CONFIG_NOSYSTEM=1",
            "GIT_CONFIG_GLOBAL=/dev/null",
            "GIT_TERMINAL_PROMPT=0",
            "GIT_NO_LAZY_FETCH=1",
            "GIT_ALLOW_PROTOCOL=",
            nullptr,
        };
        ::execve("/usr/bin/git", c_args.data(), const_cast<char* const*>(env_strs));
        _exit(127);
    }

    if (devnull >= 0) ::close(devnull);
    ::close(pipefd[1]);
    (void)::fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    std::string data;
    bool overflow = false;
    bool timed_out = false;
    bool eof = false;
    while (!eof) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        const int rem_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        struct pollfd pfd {
            pipefd[0], POLLIN, 0
        };
        const int prc = ::poll(&pfd, 1, rem_ms > 0 ? rem_ms : 1);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (prc == 0) {
            timed_out = true;
            break;
        }
        char buf[8192];
        while (true) {
            const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                eof = true;
                break;
            }
            if (n == 0) {
                eof = true;
                break;
            }
            if (data.size() + static_cast<size_t>(n) > kMaxGuardLogBytes) {
                overflow = true;
                eof = true;
                break;
            }
            data.append(buf, static_cast<size_t>(n));
        }
    }
    ::close(pipefd[0]);
    if (overflow || timed_out) {
        (void)::kill(pid, SIGKILL);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (overflow) {
        return Status::Error("read commits in the bound project: commit range exceeds 4 MiB; use a smaller range");
    }
    if (timed_out) {
        return Status::Error("read commits in the bound project: timed out");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return Status::Error("read commits in the bound project: git log failed");
    }
    std::string err;
    if (!parse_guard_log(data, commits, err)) {
        return Status::Error(err);
    }
    return Status::Ok();
}

}  // namespace

bool parse_guard_rules(std::string_view text, GuardRules& out, std::string& err) {
    out = GuardRules{};
    size_t pos = 0;
    int line_no = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        ++line_no;
        const std::string line = trim_ws(text.substr(pos, nl - pos));
        if (!line.empty() && line[0] != '#') {
            const size_t sp = line.find(' ');
            const std::string kind = (sp == std::string::npos) ? line : line.substr(0, sp);
            const std::string val = to_lower_str(trim_ws((sp == std::string::npos) ? "" : line.substr(sp + 1)));
            if (val.empty()) {
                err = "line " + std::to_string(line_no) + ": " + kind + " has no value";
                return false;
            }
            if (kind == "person") {
                out.people[val] = true;
            } else if (kind == "marker") {
                out.markers.push_back(val);
            } else {
                err = "line " + std::to_string(line_no) + ": " + json_quote(kind, false) +
                      " is neither person nor marker";
                return false;
            }
        }
        if (nl == text.size()) break;
        pos = nl + 1;
    }
    if (out.people.empty() || out.markers.empty()) {
        err = "want at least one person and one marker line, have " + std::to_string(out.people.size()) +
              " and " + std::to_string(out.markers.size());
        return false;
    }
    return true;
}

bool parse_guard_log(std::string_view out, std::vector<GuardCommit>& commits, std::string& err) {
    commits.clear();
    size_t pos = 0;
    while (pos < out.size()) {
        size_t nul = out.find('\0', pos);
        if (nul == std::string_view::npos) nul = out.size();
        std::string_view rec = out.substr(pos, nul - pos);
        if (!rec.empty() && rec[0] == '\n') rec.remove_prefix(1);
        if (!rec.empty()) {
            std::vector<std::string> fields;
            size_t fp = 0;
            for (int k = 0; k < 6; ++k) {
                const size_t sep = rec.find('\x1f', fp);
                if (sep == std::string_view::npos) break;
                fields.emplace_back(rec.substr(fp, sep - fp));
                fp = sep + 1;
            }
            fields.emplace_back(rec.substr(fp));
            if (fields.size() != 7) {
                err = "git log printed a record of " + std::to_string(fields.size()) + " fields, want 7";
                return false;
            }
            commits.push_back({std::move(fields[0]), std::move(fields[1]), std::move(fields[2]),
                               std::move(fields[3]), std::move(fields[4]), std::move(fields[5]),
                               std::move(fields[6])});
        }
        if (nul == out.size()) break;
        pos = nul + 1;
    }
    return true;
}

std::string GuardRules::judge(std::string_view author_mail, std::string_view committer_mail,
                              std::string_view body) const {
    const std::string am = to_lower_str(author_mail);
    const std::string cm = to_lower_str(committer_mail);
    if (people.find(am) == people.end() && people.find(cm) == people.end()) return "";
    size_t pos = 0;
    while (pos <= body.size()) {
        size_t nl = body.find('\n', pos);
        if (nl == std::string_view::npos) nl = body.size();
        const std::string_view line = body.substr(pos, nl - pos);
        const std::string low = to_lower_str(line);
        for (const auto& m : markers) {
            if (low.find(m) != std::string::npos) return trim_ws(line);
        }
        if (nl == body.size()) break;
        pos = nl + 1;
    }
    return "";
}

bool is_guard_revision(std::string_view rev) {
    auto is_rev_atom = [](std::string_view s) {
        if (s == "HEAD") return true;
        return s.size() >= 7 && s.size() <= 64 && is_hex_str(s, false);
    };
    const size_t dots = rev.find("..");
    if (dots == std::string_view::npos) return is_rev_atom(rev);
    return is_rev_atom(rev.substr(0, dots)) && is_rev_atom(rev.substr(dots + 2));
}

bool is_git_object_id(std::string_view id) {
    return (id.size() == 40 || id.size() == 64) && is_hex_str(id, true);
}

Status check_commits(const std::string& dir, const std::string& project, const std::string& rev, std::string& out) {
    if (project.empty() || project[0] != '/' || !is_guard_revision(rev)) {
        return Status::Error("commit guard needs the bound project and a commit or range");
    }
    GuardRules rules;
    Status rs = read_guard_rules(dir + "/commit-guard", rules);
    if (!rs.ok()) return rs;

    std::vector<std::string> revs;
    if (rev.find("..") == std::string::npos) {
        revs = {"-1", rev};
    } else {
        revs = {rev};
    }
    std::vector<GuardCommit> commits;
    Status ls = read_guard_log(project, revs, commits);
    if (!ls.ok()) return ls;

    Json flagged = Json::make_array();
    for (const auto& c : commits) {
        if (!rules.judge(c.author_mail, c.committer_mail, c.body).empty()) {
            flagged.arr.push_back(Json::make_string(c.sha));
        }
    }
    Json resp = Json::make_object({
        {"ok", Json::make_bool(flagged.arr.empty())},
        {"checked", Json::make_int(static_cast<int64_t>(commits.size()))},
        {"refused", std::move(flagged)},
    });
    out = json_dump(resp, true, false) + "\n";
    return Status::Ok();
}

Status check_push(const std::string& rules_path, std::string_view updates, std::string& err) {
    GuardRules rules;
    Status rs = read_guard_rules(rules_path, rules);
    if (!rs.ok()) {
        err = rs.msg;
        return rs;
    }
    if (updates.size() > (1U << 20)) {
        err = "could not read bounded pre-push updates";
        return Status::Error(err);
    }
    std::vector<std::string> tips;
    std::vector<std::string> exclusions;
    size_t pos = 0;
    while (pos <= updates.size()) {
        size_t nl = updates.find('\n', pos);
        if (nl == std::string_view::npos) nl = updates.size();
        const std::string_view line = updates.substr(pos, nl - pos);
        if (!line.empty()) {
            std::vector<std::string> fields;
            size_t i = 0;
            while (i < line.size()) {
                while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
                if (i >= line.size()) break;
                const size_t s = i;
                while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
                fields.emplace_back(line.substr(s, i - s));
            }
            if (fields.size() != 4 || !is_git_object_id(fields[1]) || !is_git_object_id(fields[3])) {
                err = "invalid pre-push update";
                return Status::Error(err);
            }
            if (!all_zeros(fields[1])) {
                tips.push_back(fields[1]);
                if (!all_zeros(fields[3])) {
                    exclusions.push_back("^" + fields[3]);
                }
            }
        }
        if (nl == updates.size()) break;
        pos = nl + 1;
    }
    if (tips.empty()) return Status::Ok();
    std::vector<std::string> revs = {"--ignore-missing"};
    revs.insert(revs.end(), tips.begin(), tips.end());
    revs.insert(revs.end(), exclusions.begin(), exclusions.end());
    revs.emplace_back("--not");
    revs.emplace_back("--remotes");

    std::vector<GuardCommit> commits;
    Status ls = read_guard_log(".", revs, commits);
    if (!ls.ok()) {
        err = ls.msg;
        return ls;
    }
    for (const auto& c : commits) {
        if (!rules.judge(c.author_mail, c.committer_mail, c.body).empty()) {
            err = "nexus refused commit " + c.sha + " under a guarded identity";
            return Status::Refused(err);
        }
    }
    return Status::Ok();
}

}  // namespace nexus::config
