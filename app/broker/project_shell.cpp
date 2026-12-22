// project_shell: the root rule (drivers/rpc/nexus_rpc/roots.py) and v1's Exit / timeout words.
#include "app/broker/missing_tools.h"

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <limits.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

constexpr std::size_t kCommandMax = 131072;
constexpr int kDefaultSeconds = 600;
constexpr std::size_t kHead = 12288;
constexpr std::size_t kTail = 4096;
constexpr std::size_t kLastLines = 8;
constexpr std::size_t kLastBytes = 1024;

const char* kRule =
    "nexus forbids any command that acts on the root directory, the home directory, /Users, /Volumes, /Library, "
    "/System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind anywhere): such a "
    "walk reaches private folders and puts up macOS privacy prompts. Locate a program with `command -v <name>` or a "
    "known path, and search only inside your own directory or /tmp.";

const char* kForbidden[] = {"/", "/Users", "/Volumes", "/Library", "/System", "/home", "/private", "/private/var"};
constexpr const char* kFirmlink = "/System/Volumes/Data";

BrokerInfraResult ok_text(std::string text) {
    BrokerInfraResult r;
    r.ok = true;
    r.text = std::move(text);
    r.action = "shell";
    return r;
}
BrokerInfraResult err_text(std::string text) {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.text = std::move(text);
    r.action = "shell";
    return r;
}

std::string basename_of(const std::string& p) {
    auto s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string normpath(std::string p) {
    if (p.empty()) return ".";
    const bool abs = p[0] == '/';
    std::vector<std::string> parts;
    std::string cur;
    auto flush = [&] {
        if (cur.empty() || cur == ".") { cur.clear(); return; }
        if (cur == "..") {
            if (!parts.empty() && parts.back() != "..") parts.pop_back();
            else if (!abs) parts.push_back(cur);
        } else parts.push_back(cur);
        cur.clear();
    };
    for (char c : p) {
        if (c == '/') flush();
        else cur.push_back(c);
    }
    flush();
    std::string out = abs ? "/" : "";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i || !abs) { if (!(abs && out == "/" && i == 0)) { if (out != "/" && !out.empty()) out.push_back('/'); } }
        if (abs && out == "/") out += parts[i];
        else {
            if (!out.empty() && out.back() != '/') out.push_back('/');
            out += parts[i];
        }
    }
    if (out.empty()) return abs ? "/" : ".";
    return out;
}

std::string join_path(const std::string& a, const std::string& b) {
    if (b.empty()) return a.empty() ? "." : a;
    if (b[0] == '/') return b;
    if (a.empty() || a == ".") return b;
    if (a == "/") return "/" + b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

std::optional<std::string> real_strict(const std::string& path) {
#if !defined(_WIN32)
    char buf[PATH_MAX];
    if (::realpath(path.c_str(), buf) == nullptr) return std::nullopt;
    return std::string(buf);
#else
    (void)path;
    return std::nullopt;
#endif
}

std::string landing(std::string raw, const std::string& cwd, const std::string& home) {
    for (const char* h : {"${HOME}", "$HOME", "~"}) {
        const std::string key = h;
        if (raw == key || (raw.size() > key.size() && raw.compare(0, key.size(), key) == 0 && raw[key.size()] == '/')) {
            raw = home + raw.substr(key.size());
            break;
        }
    }
    std::string at = normpath(join_path(cwd, raw));
    while (at.size() >= 2 && at[0] == '/' && at[1] == '/') at.erase(at.begin());
    if (auto real = real_strict(at)) at = *real;
    if (at == kFirmlink) return "/";
    const std::string prefix = std::string(kFirmlink) + "/";
    if (at.compare(0, prefix.size(), prefix) == 0) at = at.substr(std::strlen(kFirmlink));
    return at;
}

bool pathlike(const std::string& w) {
    if (w.empty()) return false;
    if (w[0] == '/' || w[0] == '~' || w[0] == '.') return true;
    return w.rfind("$HOME", 0) == 0 || w.rfind("${HOME}", 0) == 0;
}

std::optional<std::string> path_of(std::string w) {
    auto eq = w.find('=');
    if (!w.empty() && w[0] == '-' && eq != std::string::npos && eq > 0) w = w.substr(eq + 1);
    if (!pathlike(w)) return std::nullopt;
    std::size_t glob = std::string::npos;
    for (char g : {'*', '?', '['}) {
        auto at = w.find(g);
        if (at != std::string::npos && (glob == std::string::npos || at < glob)) glob = at;
    }
    if (glob != std::string::npos) {
        std::string fixed = w.substr(0, glob);
        if (!fixed.empty() && fixed.back() == '/') w = fixed == "/" ? "/" : fixed.substr(0, fixed.size() - 1);
        else {
            auto slash = fixed.rfind('/');
            w = slash == std::string::npos ? "." : (slash == 0 ? "/" : fixed.substr(0, slash));
        }
    }
    return w;
}

std::vector<std::vector<std::string>> simple_commands(const std::string& line) {
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> words;
    std::string word;
    bool in_word = false;
    std::optional<std::string> heredoc;
    auto flush = [&] {
        if (in_word) words.push_back(word);
        word.clear();
        in_word = false;
    };
    auto end = [&] {
        flush();
        if (!words.empty()) out.push_back(words);
        words.clear();
    };
    for (std::size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '\n' && heredoc) {
            end();
            const std::string marker = *heredoc;
            std::size_t j = i;
            bool found = false;
            while (j < line.size()) {
                if (line[j] == '\n') {
                    std::size_t k = j + 1;
                    while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) ++k;
                    if (line.compare(k, marker.size(), marker) == 0) {
                        std::size_t e = k + marker.size();
                        while (e < line.size() && (line[e] == ' ' || line[e] == '\t')) ++e;
                        if (e == line.size() || line[e] == '\n') {
                            i = e == line.size() ? e - 1 : e - (line[e] == '\n' ? 0 : 0);
                            if (e < line.size() && line[e] == '\n') i = e;
                            else i = e - 1;
                            found = true;
                            break;
                        }
                    }
                }
                ++j;
            }
            if (!found) i = line.size() - 1;
            heredoc.reset();
            continue;
        }
        if (c == '\\' && i + 1 < line.size()) {
            word.push_back(line[++i]);
            in_word = true;
            continue;
        }
        if (c == '\'' || c == '"') {
            auto close = line.find(c, i + 1);
            std::size_t stop = close == std::string::npos ? line.size() : close;
            word.append(line, i + 1, stop - (i + 1));
            in_word = true;
            i = stop == line.size() ? stop - 1 : stop;
            continue;
        }
        if (c == '<' && i + 1 < line.size() && line[i + 1] == '<' && !(i + 2 < line.size() && line[i + 2] == '<')) {
            flush();
            std::size_t k = i + 2;
            while (k < line.size() && (line[k] == ' ' || line[k] == '\t')) ++k;
            char q = 0;
            if (k < line.size() && (line[k] == '\'' || line[k] == '"')) q = line[k++];
            std::size_t b = k;
            if (k < line.size() && (std::isalpha(static_cast<unsigned char>(line[k])) || line[k] == '_')) {
                ++k;
                while (k < line.size() && (std::isalnum(static_cast<unsigned char>(line[k])) || line[k] == '_')) ++k;
                if (!q || (k < line.size() && line[k] == q)) {
                    heredoc = line.substr(b, k - b);
                    i = (q ? k : k - 1);
                    continue;
                }
            }
            continue;
        }
        if (c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '\n') { end(); continue; }
        if (c == ' ' || c == '\t') { flush(); continue; }
        word.push_back(c);
        in_word = true;
    }
    end();
    return out;
}

bool is_forbidden_root(const std::string& at) {
    for (const char* f : kForbidden)
        if (at == f) return true;
    return false;
}

bool is_search_tool(const std::string& name) {
    return name == "grep" || name == "egrep" || name == "fgrep" || name == "rg" || name == "ag";
}

std::string join_words(const std::vector<std::string>& words);

std::string refusal(const std::string& line, const std::string& cwd, const std::string& ai_dir, const std::string& home) {
    const std::string own = real_strict(ai_dir).value_or(ai_dir);
    const std::string real_home = real_strict(home).value_or(home);
    auto forbidden = [&](const std::string& at) {
        if (is_forbidden_root(at) || at == home || at == real_home) return true;
        if (at == own) return false;
        if (at == "/") return true;
        return own.compare(0, at.size() + 1, at + "/") == 0;
    };
    auto refuse = [&](const std::string& what) { return std::string(kRule) + " (refused: " + what + ")"; };
    std::string here = landing(cwd, "/", home);
    if (forbidden(here)) return refuse("the command would run in " + here);
    for (const auto& words : simple_commands(line)) {
        if (words.empty()) continue;
        const std::string name = basename_of(words[0]);
        if (name == "mdfind") return refuse("mdfind searches the whole machine");
        if (name == "cd" || name == "pushd") {
            std::string target = "~";
            for (std::size_t i = 1; i < words.size(); ++i)
                if (words[i].empty() || words[i][0] != '-') { target = words[i]; break; }
            std::string at = landing(target, here, home);
            if (forbidden(at)) return refuse(join_words(words) + " goes to " + at);
            here = at;
            continue;
        }
        std::vector<std::string> args(words.begin() + 1, words.end());
        if (is_search_tool(name)) {
            bool has_e = false;
            for (const auto& a : args)
                if (a == "-e") has_e = true;
            if (!has_e) {
                for (std::size_t i = 0; i < args.size(); ++i) {
                    if (args[i].empty() || args[i][0] != '-') { args.erase(args.begin() + static_cast<std::ptrdiff_t>(i)); break; }
                }
            }
        }
        for (const auto& w : args) {
            std::optional<std::string> p = path_of(w);
            if (!p) {
                if ((!w.empty() && w[0] == '-') || w.find('=') != std::string::npos || !real_strict(join_path(here, w)))
                    continue;
                p = w;
            }
            std::string at = landing(*p, here, home);
            if (forbidden(at)) return refuse(w + " is " + at);
        }
    }
    return {};
}

std::string join_words(const std::vector<std::string>& words) {
    std::string s;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (i) s.push_back(' ');
        s += words[i];
    }
    return s;
}

struct Capture {
    std::string head, tail;
    std::size_t total = 0;
    void feed(std::string_view chunk) {
        for (char c : chunk) {
            ++total;
            if (head.size() < kHead) head.push_back(c);
            else {
                tail.push_back(c);
                if (tail.size() > kTail) tail.erase(tail.begin());
            }
        }
    }
    std::string body() const {
        std::string out = head;
        if (total > kHead + kTail) {
            const std::size_t first = kHead + 1;
            const std::size_t last = total - kTail;
            out += "\n[project_shell: bytes " + std::to_string(first) + "-" + std::to_string(last) + " of " +
                   std::to_string(total) + " were left out here; a result holds the first " + std::to_string(kHead) +
                   " and the last " + std::to_string(kTail) + ". Read them with: <command> | tail -c +" +
                   std::to_string(first) + " | head -c " + std::to_string(last - first + 1) +
                   ", or a smaller range of them]\n";
        }
        out += tail;
        return out;
    }
    std::string last_lines() const {
        std::string end = total > kHead + kTail ? tail : head + tail;
        while (!end.empty() && end.back() == '\n') end.pop_back();
        std::vector<std::string> lines;
        std::string cur;
        for (char c : end) {
            if (c == '\n') { lines.push_back(cur); cur.clear(); }
            else cur.push_back(c);
        }
        lines.push_back(cur);
        std::string last;
        const std::size_t from = lines.size() > kLastLines ? lines.size() - kLastLines : 0;
        for (std::size_t i = from; i < lines.size(); ++i) {
            if (i != from) last.push_back('\n');
            last += lines[i];
        }
        if (last.size() > kLastBytes) last = last.substr(last.size() - kLastBytes);
        const bool whole = total <= kHead + kTail;
        if (whole && last.size() == end.size()) return "";
        return "[project_shell: the output's last lines]\n" + last + "\n[project_shell: the output from its start]\n";
    }
};

std::string format_output(const std::string& bytes, int exit_code, bool timed_out, std::int64_t seconds,
                           const std::string& spawn_error) {
    if (!spawn_error.empty()) return spawn_error;
    Capture cap;
    cap.feed(bytes);
    if (timed_out) {
        return "Timed out after " + std::to_string(seconds) +
               " s (the limit), killed: the command was stopped, its process group with it, "
               "when its timeoutSeconds ran out. Run it again with a higher timeoutSeconds if it needs longer (any "
               "length; there is no upper limit). Its output so far:\n" +
               cap.body();
    }
    const std::string first = exit_code != 0 ? cap.last_lines() : "";
    return "Exit " + std::to_string(exit_code) + "\n" + first + cap.body();
}

#if !defined(_WIN32)
CommandOutput posix_run(const std::string& command, const std::string& cwd, int seconds) {
    CommandOutput out;
    int fds[2];
    if (::pipe(fds) != 0) {
        out.spawn_error = std::string("cannot pipe: ") + std::strerror(errno);
        return out;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        out.spawn_error = std::string("cannot fork: ") + std::strerror(errno);
        return out;
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::dup2(fds[1], 1);
        ::dup2(fds[1], 2);
        ::close(fds[0]);
        ::close(fds[1]);
        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) { ::dup2(devnull, 0); ::close(devnull); }
        if (!cwd.empty()) ::chdir(cwd.c_str());
        ::execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    ::setpgid(pid, pid);
    ::close(fds[1]);
    std::string bytes;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    bool timed = false;
    while (true) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() < 0) left = std::chrono::milliseconds(0);
        pollfd pfd {};
        pfd.fd = fds[0];
        pfd.events = POLLIN;
        int pr = ::poll(&pfd, 1, left.count() > 1000 ? 1000 : static_cast<int>(left.count()));
        if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
            char buf[4096];
            ssize_t n = ::read(fds[0], buf, sizeof buf);
            if (n > 0) bytes.append(buf, static_cast<std::size_t>(n));
            else break;
        }
        if (std::chrono::steady_clock::now() >= deadline) { timed = true; break; }
        int st = 0;
        pid_t got = ::waitpid(pid, &st, WNOHANG);
        if (got == pid) {
            // drain
            char buf[4096];
            while (true) {
                ssize_t n = ::read(fds[0], buf, sizeof buf);
                if (n <= 0) break;
                bytes.append(buf, static_cast<std::size_t>(n));
            }
            ::close(fds[0]);
            out.exit_code = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
            out.stdout_text = std::move(bytes);
            out.timed_out = false;
            return out;
        }
    }
    ::kill(-pid, SIGKILL);
    ::close(fds[0]);
    int st = 0;
    ::waitpid(pid, &st, 0);
    out.timed_out = timed;
    out.exit_code = 128;
    out.stdout_text = std::move(bytes);
    return out;
}
#endif

}  // namespace

BrokerInfraResult PortedTools::project_shell(const CallerContext& caller, const JsonValue& args,
                                             ProcessRunner* runner) const {
    if (!args.is_object()) return err_text("Supply a nonempty project command");
    for (const auto& kv : args.object_val) {
        if (kv.first != "command" && kv.first != "timeoutSeconds")
            return err_text("Unknown field \"" + kv.first + "\".");
    }
    const JsonValue* command_v = args.find("command");
    if (command_v == nullptr || !command_v->is_string()) return err_text("Supply a nonempty project command");
    const std::string& command = command_v->string_val;
    bool blank = true;
    for (char c : command)
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') blank = false;
    if (blank || command.size() > kCommandMax) return err_text("Supply a nonempty project command");
    std::int64_t seconds = kDefaultSeconds;
    if (const JsonValue* t = args.find("timeoutSeconds")) {
        if (!t->is_int() || t->int_val < 1) return err_text("timeoutSeconds is a whole number of seconds from 1.");
        seconds = t->int_val;
    }
    const int run_seconds = seconds > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max()
                                                                      : static_cast<int>(seconds);
    std::string root = project_root_;
    if (root.empty() && !work_base_.empty() && !caller.ai_name.empty()) root = work_base_ + "/" + caller.ai_name;
    if (root.empty()) root = ".";
    std::string home = project_home_;
    if (home.empty()) {
        const char* env = std::getenv("HOME");
        home = env && env[0] ? env : "/";
    }
    const std::string why = refusal(command, root, root, home);
    if (!why.empty()) return err_text(why);
    CommandOutput ran;
    if (runner != nullptr) {
        CommandSpec spec;
        spec.program = "/bin/sh";
        spec.argv = {"/bin/sh", "-c", command};
        spec.cwd = root;
        ran = runner->run(spec, run_seconds, {});
    } else {
#if !defined(_WIN32)
        ran = posix_run(command, root, run_seconds);
#else
        ran.spawn_error = "no process runner installed in broker";
#endif
    }
    if (!ran.spawn_error.empty()) return err_text(ran.spawn_error);
    const std::string bytes = ran.stdout_text + ran.stderr_text;
    const bool bad = ran.timed_out || ran.exit_code != 0;
    return bad ? err_text(format_output(bytes, ran.exit_code, ran.timed_out, seconds, {}))
               : ok_text(format_output(bytes, ran.exit_code, false, seconds, {}));
}

}  // namespace nexus::app::broker
