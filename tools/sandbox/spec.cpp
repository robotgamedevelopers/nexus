#include "sandbox.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/stat.h>
#include <unistd.h>

namespace sandbox {

namespace {

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool contains_str(const std::vector<std::string>& v, const std::string& item) {
    for (const auto& s : v) {
        if (s == item) return true;
    }
    return false;
}

void push_unique(std::vector<std::string>& v, const std::string& item) {
    if (!contains_str(v, item)) {
        v.push_back(item);
    }
}

std::string join_str(const std::vector<std::string>& v, const std::string& sep) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += sep;
        out += v[i];
    }
    return out;
}

bool iequals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool is_loopback_ip(const std::string& host) {
    struct in_addr addr4 {};
    if (inet_pton(AF_INET, host.c_str(), &addr4) == 1) {
        const std::uint32_t h = ntohl(addr4.s_addr);
        return (h >> 24) == 127U;
    }
    struct in6_addr addr6 {};
    if (inet_pton(AF_INET6, host.c_str(), &addr6) == 1) {
        if (IN6_IS_ADDR_LOOPBACK(&addr6) != 0) {
            return true;
        }
        return IN6_IS_ADDR_V4MAPPED(&addr6) != 0 && addr6.s6_addr[12] == 127;
    }
    return false;
}

std::string abs_path(const std::string& p) {
    if (!p.empty() && p[0] == '/') {
        return clean_path(p);
    }
    char buf[4096];
    if (::getcwd(buf, sizeof(buf)) == nullptr) {
        return clean_path(p);
    }
    return clean_path(std::string(buf) + "/" + p);
}

std::optional<std::string> resolve_dir(const std::string& os, const std::string& flag,
                                       const std::string& raw, std::vector<Refusal>& bad) {
    const std::string reason = "bad_" + flag.substr(2);
    auto fail = [&](const std::string& msg) -> std::optional<std::string> {
        bad.push_back(refuse(reason, flag + " " + msg));
        return std::nullopt;
    };
    if (raw.empty() || raw[0] != '/') {
        return fail(go_quote(raw) + " is not an absolute path");
    }
    struct stat st {};
    if (::stat(raw.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        if (flag == "--write" && errno == ENOENT) {
            return fail(raw + " is not an existing directory; mkdir -p " + raw);
        }
        return fail(raw + " is not an existing directory; none is created");
    }
    auto resolved = eval_symlinks(raw);
    if (!resolved) {
        return fail(raw + " could not be resolved: " + std::strerror(errno));
    }
    const std::string m = bad_path(os, *resolved);
    if (!m.empty()) {
        return fail(*resolved + " " + m);
    }
    return resolved;
}

void add_deny_paths(const std::vector<std::string>& raw_list, const std::string& flag,
                    const std::string& reason, const std::string& root_msg,
                    std::vector<std::string>& dst, std::vector<Refusal>& bad) {
    for (const auto& raw : raw_list) {
        const std::string c = clean_path(raw);
        if (raw.empty() || raw[0] != '/') {
            bad.push_back(refuse(reason, flag + " " + go_quote(raw) + " is not an absolute path"));
            continue;
        }
        if (c == "/") {
            bad.push_back(refuse(reason, root_msg));
            continue;
        }
        const std::string m = bad_path("", c);
        if (!m.empty()) {
            bad.push_back(refuse(reason, flag + " " + c + " " + m));
            continue;
        }
        push_unique(dst, c);
        if (auto got = eval_symlinks(c); got && *got != c) {
            push_unique(dst, *got);
        }
    }
}

void resolve_command(const std::string& name, const std::vector<std::string>& env,
                     std::string& spelled, std::string& target, std::optional<Refusal>& err_out) {
    if (name.empty()) {
        err_out = refuse("not_found", " is on no PATH entry or does not exist");
        return;
    }
    std::string found;
    bool looked_up = false;
    if (name.find('/') != std::string::npos) {
        found = name;
        looked_up = true;
    } else {
        std::string path_val;
        if (auto p = env_lookup(env, "PATH")) {
            path_val = *p;
        } else if (const char* gp = std::getenv("PATH")) {
            path_val = gp;
        }
        if (!path_val.empty()) {
            std::size_t start = 0;
            while (true) {
                const std::size_t colon = path_val.find(':', start);
                const std::string dir = (colon == std::string::npos)
                                            ? path_val.substr(start)
                                            : path_val.substr(start, colon - start);
                const std::string cand = (dir.empty() ? "." : dir) + "/" + name;
                struct stat st {};
                if (::stat(cand.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) && (st.st_mode & 0111) != 0) {
                    found = cand;
                    looked_up = true;
                    break;
                }
                if (colon == std::string::npos) break;
                start = colon + 1;
            }
        }
    }
    if (!looked_up) {
        err_out = refuse("not_found", name + " is on no PATH entry or does not exist");
        return;
    }
    found = abs_path(found);
    struct stat st {};
    if (::stat(found.c_str(), &st) != 0) {
        if (errno == ENOENT) {
            err_out = refuse("not_found", name + " is on no PATH entry or does not exist");
        } else {
            err_out = refuse("not_executable", found + " is not an executable file");
        }
        return;
    }
    if (S_ISDIR(st.st_mode) || (st.st_mode & 0111) == 0) {
        err_out = refuse("not_executable", found + " is not an executable file");
        return;
    }
    spelled = found;
    if (auto resolved = eval_symlinks(found)) {
        target = *resolved;
    } else {
        target = found;
    }
}

bool is_reserve_count_var(const std::string& name) {
    return name == "NOVA_RESERVE_CPUS" || name == "GOMAXPROCS" || name == "CARGO_BUILD_JOBS" ||
           name == "RAYON_NUM_THREADS" || name == "CMAKE_BUILD_PARALLEL_LEVEL";
}

bool is_default_kept_env(const std::string& name) {
    return name == "PATH" || name == "HOME" || name == "LANG" || name == "TERM";
}

}  // namespace

std::string host_os() {
#if defined(__APPLE__)
    return "darwin";
#elif defined(__linux__)
    return "linux";
#else
    return "other";
#endif
}

std::string replace_newlines(std::string s) {
    for (char& c : s) {
        if (c == '\n') c = ' ';
    }
    return s;
}

std::string clean_path(const std::string& path) {
    if (path.empty()) return ".";
    const bool rooted = path[0] == '/';
    const std::size_t n = path.size();
    std::string out;
    out.reserve(n);
    std::size_t r = 0;
    std::size_t dotdot = 0;
    if (rooted) {
        out.push_back('/');
        r = 1;
        dotdot = 1;
    }
    while (r < n) {
        if (path[r] == '/') {
            ++r;
        } else if (path[r] == '.' && (r + 1 == n || path[r + 1] == '/')) {
            ++r;
        } else if (path[r] == '.' && path[r + 1] == '.' && (r + 2 == n || path[r + 2] == '/')) {
            r += 2;
            if (out.size() > dotdot) {
                out.pop_back();
                while (out.size() > dotdot && out.back() != '/') {
                    out.pop_back();
                }
                if (out.size() > dotdot && out.back() == '/') {
                    out.pop_back();
                }
            } else if (!rooted) {
                if (!out.empty()) out.push_back('/');
                out += "..";
                dotdot = out.size();
            }
        } else {
            if ((rooted && out.size() != 1) || (!rooted && !out.empty())) {
                out.push_back('/');
            }
            for (; r < n && path[r] != '/'; ++r) {
                out.push_back(path[r]);
            }
        }
    }
    if (out.empty()) return ".";
    return out;
}

std::optional<std::string> eval_symlinks(const std::string& path) {
    char* res = ::realpath(path.c_str(), nullptr);
    if (res == nullptr) {
        return std::nullopt;
    }
    std::string out(res);
    std::free(res);
    return out;
}

std::string go_quote(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    static const char kHex[] = "0123456789abcdef";
                    out += "\\x";
                    out.push_back(kHex[(c >> 4) & 0xf]);
                    out.push_back(kHex[c & 0xf]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

bool split_host_port(const std::string& hp, std::string& host, std::string& port) {
    if (hp.empty()) return false;
    if (hp[0] == '[') {
        const std::size_t close = hp.find(']');
        if (close == std::string::npos || close + 1 >= hp.size() || hp[close + 1] != ':') {
            return false;
        }
        host = hp.substr(1, close - 1);
        port = hp.substr(close + 2);
        return !port.empty();
    }
    const std::size_t colon = hp.find(':');
    if (colon == std::string::npos || hp.find(':', colon + 1) != std::string::npos) {
        return false;
    }
    host = hp.substr(0, colon);
    port = hp.substr(colon + 1);
    return !port.empty();
}

bool env_name_ok(const std::string& name) {
    if (name.empty()) return false;
    const unsigned char c0 = static_cast<unsigned char>(name[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) {
        return false;
    }
    for (std::size_t i = 1; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool pos_int_ok(const std::string& val) {
    if (val.empty() || val[0] < '1' || val[0] > '9') return false;
    for (std::size_t i = 1; i < val.size(); ++i) {
        if (val[i] < '0' || val[i] > '9') return false;
    }
    return true;
}

const std::vector<std::string>& system_roots(const std::string& os) {
    if (os == "darwin") return darwin_roots();
    return linux_read_roots();
}

std::vector<std::string> Wall::reach(const std::string& os) const {
    const auto& sys = system_roots(os);
    std::vector<std::string> out;
    out.reserve(sys.size() + opt_roots.size() + reads.size() + writes.size());
    out.insert(out.end(), sys.begin(), sys.end());
    out.insert(out.end(), opt_roots.begin(), opt_roots.end());
    out.insert(out.end(), reads.begin(), reads.end());
    out.insert(out.end(), writes.begin(), writes.end());
    return out;
}

std::string bad_path(const std::string& os, const std::string& path) {
    if (os == "darwin") {
        const std::size_t idx = path.find_first_of("\"\\()");
        if (idx != std::string::npos) {
            return "holds " + go_quote(std::string(1, path[idx])) +
                   ", which the generated profile cannot carry";
        }
    }
    for (unsigned char c : path) {
        if (c < 0x20 || c == 0x7f) {
            return "holds a control character, which the generated rules cannot carry";
        }
    }
    return "";
}

bool under_any(const std::string& path, const std::vector<std::string>& roots) {
    for (const auto& d : roots) {
        if (path == d) return true;
        std::string trimmed = d;
        if (!trimmed.empty() && trimmed.back() == '/') trimmed.pop_back();
        if (starts_with(path, trimmed + "/")) return true;
    }
    return false;
}

std::string wall_line(const Wall& w) {
    const std::string net = w.net_deny ? "denied" : "open";
    if (w.reads.empty() && w.writes.empty()) {
        return "WALL grants=none net=" + net;
    }
    std::string s = "WALL";
    if (!w.reads.empty()) s += " read=" + join_str(w.reads, ",");
    if (!w.writes.empty()) s += " write=" + join_str(w.writes, ",");
    return s + " net=" + net;
}

std::optional<Refusal> outside_cwd(const std::string& dir, const Wall& w, const std::string& os) {
    if (under_any(dir, w.reach(os))) {
        return std::nullopt;
    }
    std::string grant = "a granted directory";
    if (!w.writes.empty()) {
        grant = w.writes[0];
    } else if (!w.reads.empty()) {
        grant = w.reads[0];
    }
    return refuse("cwd", dir + " is outside the wall; cd " + grant + " or add --read " + dir);
}

std::vector<std::string> developer_dir(const std::string& link) {
    char buf[4096];
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    std::string t(buf, static_cast<std::size_t>(n));
    if (t[0] != '/') {
        const std::size_t slash = link.rfind('/');
        const std::string parent = (slash == std::string::npos) ? "." : (slash == 0 ? "/" : link.substr(0, slash));
        t = parent + "/" + t;
    }
    if (auto resolved = eval_symlinks(t)) {
        t = *resolved;
    }
    const std::string suffix = "/Developer";
    if (t.size() >= suffix.size() && t.compare(t.size() - suffix.size(), suffix.size(), suffix) == 0) {
        t.resize(t.size() - suffix.size());
    }
    struct stat st {};
    if (t.empty() || ::stat(t.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || t == "/" ||
        under_any(t, darwin_roots()) || t.find_first_of("\"\\") != std::string::npos ||
        !bad_path("", t).empty()) {
        return {};
    }
    return {t};
}

std::vector<std::string> passed_env(const std::vector<std::string>& env, const std::vector<std::string>& extra) {
    std::vector<std::string> out;
    std::vector<std::string> seen;
    for (const auto& e : env) {
        const std::size_t eq = e.find('=');
        if (eq == std::string::npos) continue;
        const std::string n = e.substr(0, eq);
        const std::string v = e.substr(eq + 1);
        if (contains_str(seen, n)) continue;
        const bool keep = is_default_kept_env(n) || contains_str(extra, n) ||
                          (is_reserve_count_var(n) && pos_int_ok(v));
        if (keep) {
            seen.push_back(n);
            out.push_back(e);
        }
    }
    return out;
}

std::vector<Refusal> missing_env(const std::vector<std::string>& env, const std::vector<std::string>& names) {
    std::vector<std::string> have;
    for (const auto& e : env) {
        const std::size_t eq = e.find('=');
        if (eq != std::string::npos) {
            push_unique(have, e.substr(0, eq));
        }
    }
    std::vector<Refusal> bad;
    for (const auto& n : names) {
        if (!env_name_ok(n) || contains_str(have, n)) {
            continue;
        }
        have.push_back(n);
        bad.push_back(refuse("bad_env", "--env " + n + " is not set; set it in the environment, the value is never an argument"));
    }
    return bad;
}

Spec parse_args(const std::vector<std::string>& args, std::vector<Refusal>& bad) {
    Spec s;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--") {
            s.argv.assign(args.begin() + static_cast<std::ptrdiff_t>(i + 1), args.end());
            if (s.argv.empty()) {
                bad.push_back(refuse("no_command", "nothing after --"));
            }
            return s;
        }
        if (a == "--net-deny") {
            s.net_deny = true;
            continue;
        }
        if (a == "--gpu") {
            s.gpu = true;
            continue;
        }
        std::vector<std::string>* dst = nullptr;
        if (a == "--read") dst = &s.reads;
        else if (a == "--write") dst = &s.writes;
        else if (a == "--deny") dst = &s.denies;
        else if (a == "--deny-sockets") dst = &s.deny_sockets;
        else if (a == "--net-allow") dst = &s.net_allow;
        else if (a == "--env") dst = &s.pass_env;

        if (dst == nullptr) {
            bad.push_back(refuse("bad_flag",
                                 "unknown flag " + a +
                                     "; the flags are --read --write --deny --deny-sockets --net-deny --net-allow --gpu --env"));
        } else if (i + 1 >= args.size()) {
            bad.push_back(refuse("bad_flag", a + " wants a value"));
        } else if (starts_with(args[i + 1], "--")) {
            std::string want = "an absolute path";
            if (a == "--net-allow") want = "host:port";
            else if (a == "--env") want = "a name";
            bad = {refuse("bad_value", a + " wants " + want + ", got " + go_quote(args[i + 1]))};
            return s;
        } else {
            ++i;
            dst->push_back(args[i]);
        }
    }
    bad.push_back(refuse("no_command",
                         "no --; the command comes after it: nova-sandbox --write <dir> -- <cmd> <args...>"));
    return s;
}

std::optional<Wall> build(const Spec& s, const std::string& os, std::vector<Refusal>& bad,
                          const std::vector<std::string>& env) {
    Wall w;
    w.net_deny = s.net_deny;
    w.gpu = s.gpu;
    w.no_unix = s.outer.has_value();

    if (s.gpu && os != "darwin") {
        bad.push_back(refuse("bad_gpu",
                             "--gpu is macOS only; on Linux grant the device directory itself, e.g. --write /dev/dri"));
    }
    if (!s.net_allow.empty() && !s.net_deny) {
        bad.push_back(refuse("bad_net", "--net-allow reopens a port under --net-deny and means nothing without it"));
    }
    for (const auto& hp : s.net_allow) {
        std::string host, port;
        if (!split_host_port(hp, host, port)) {
            bad.push_back(refuse("bad_net", "--net-allow wants host:port and got " + hp));
            continue;
        }
        bool digits = !port.empty();
        unsigned long port_val = 0;
        for (unsigned char c : port) {
            if (c < '0' || c > '9') {
                digits = false;
                break;
            }
            port_val = port_val * 10 + (c - '0');
            if (port_val > 65535) break;
        }
        if (!digits || port_val == 0 || port_val > 65535) {
            bad.push_back(refuse("bad_net", "--net-allow wants host:port and got " + hp));
        } else if (!iequals(host, "localhost") && !is_loopback_ip(host)) {
            bad.push_back(refuse("bad_net",
                                 "--net-allow " + hp +
                                     " is not loopback; the kernel filters by port only, so a remote host cannot be named honestly"));
        } else {
            w.net_ports.push_back(static_cast<std::uint16_t>(port_val));
        }
    }

    add_deny_paths(s.denies, "--deny", "bad_deny",
                   "--deny / would deny everything; name the directory to keep out", w.denies, bad);
    add_deny_paths(s.deny_sockets, "--deny-sockets", "bad_deny_sockets",
                   "--deny-sockets / would close every unix socket; name the shared directory, such as /tmp",
                   w.deny_sockets, bad);

    auto resolve_all = [&](const std::string& flag, const std::vector<std::string>& raw_list,
                           std::vector<std::string>& dst, const std::vector<std::string>& outer_list) {
        const std::string reason = "bad_" + flag.substr(2);
        const char* var_name = (flag == "--read") ? kOuterReadVariable : kOuterWriteVariable;
        for (const auto& r : raw_list) {
            auto got = resolve_dir(os, flag, r, bad);
            if (!got) continue;
            if (under_any(*got, w.denies) || under_any(clean_path(r), w.denies)) {
                bad.push_back(refuse(reason,
                                     flag + " " + r + " is inside a --deny directory (" + join_str(w.denies, " ") +
                                         "), which is never reachable"));
                continue;
            }
            if (s.outer && !s.outer->holds(*got, outer_list)) {
                bad.push_back(refuse(reason,
                                     flag + " " + r + " resolves to " + *got +
                                         ", outside the wall the caller named (" + var_name + ")"));
                continue;
            }
            const std::string c = clean_path(r);
            const std::string m = bad_path(os, c);
            if (!m.empty()) {
                bad.push_back(refuse(reason, flag + " " + c + " " + m));
                continue;
            }
            dst.push_back(*got);
            if (c != *got) {
                push_unique(w.link_spellings, c);
            }
        }
    };

    const std::vector<std::string> empty_vec;
    const auto& outer_reads = s.outer ? s.outer->reads : empty_vec;
    const auto& outer_writes = s.outer ? s.outer->writes : empty_vec;
    resolve_all("--read", s.reads, w.reads, outer_reads);
    resolve_all("--write", s.writes, w.writes, outer_writes);

    if (os == "darwin") {
        w.opt_roots = developer_dir("/var/db/xcode_select_link");
    } else {
        const auto reached = w.reach(os);
        for (const auto& d : w.denies) {
            for (const auto& g : reached) {
                std::string prefix = g;
                if (!prefix.empty() && prefix.back() == '/') prefix.pop_back();
                if (d == g || starts_with(d, prefix + "/")) {
                    bad.push_back(refuse("deny_inside",
                                         "--deny " + d + " lies inside " + g +
                                             ", and Linux cannot keep a directory out of a grant; grant the directories beside it instead"));
                    break;
                }
            }
        }
    }

    for (const auto& n : s.pass_env) {
        if (!env_name_ok(n)) {
            bad.push_back(refuse("bad_env",
                                 "--env wants a name of letters, digits and underscores, got " + go_quote(n)));
        } else {
            push_unique(w.pass_env, n);
        }
    }

    if (!s.argv.empty()) {
        std::string spelled, target;
        std::optional<Refusal> rf;
        resolve_command(s.argv[0], env, spelled, target, rf);
        if (rf) {
            bad.push_back(*rf);
        } else if (!under_any(target, w.reach(os))) {
            bad.push_back(refuse("bad_read",
                                 target + " is under no system root, --read or --write; name its directory with --read"));
        } else {
            const std::string m = bad_path(os, spelled);
            if (!m.empty()) {
                bad.push_back(refuse("bad_read", "the command " + spelled + " " + m));
            } else {
                w.command = spelled;
                w.argv = s.argv;
                if (spelled != target) {
                    push_unique(w.link_spellings, spelled);
                }
            }
        }
    }

    if (!bad.empty()) {
        return std::nullopt;
    }
    return w;
}

std::optional<Wall> parse_and_build(const std::vector<std::string>& args, const std::vector<std::string>& env,
                                    std::vector<std::string>& pass_env, std::vector<Refusal>& bad,
                                    const std::string& os) {
    Spec s = parse_args(args, bad);
    s.outer = outer_wall_of(env);
    if (bad.size() == 1 && bad[0].reason == "bad_value") {
        pass_env.clear();
        return std::nullopt;
    }
    pass_env = s.pass_env;
    const std::string target_os = os.empty() ? host_os() : os;
    std::vector<Refusal> more;
    auto w = build(s, target_os, more, env);
    bad.insert(bad.end(), more.begin(), more.end());
    return w;
}

std::string signal_text(int sig) {
    return "nova-sandbox: command killed by signal " + std::to_string(sig) +
           " (exit " + std::to_string(128 + sig) + ")";
}

}  // namespace sandbox
