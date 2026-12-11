#include "sprint.hpp"
#include "hints.hpp"
#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>

namespace nexus::sprint_tool {

const char* const kNarrowing =
    "Name one record: action show with args [<name>]; for the queue, action queue with args [\"--state\", <state>] or [\"--json\"] (nova-sprint help show, help queue).";

const char* const kStarted = "SECRETS EXEC STARTING ";

namespace {

bool default_hostname(std::string& out) {
    char buf[256];
    if (::gethostname(buf, sizeof(buf)) != 0) return false;
    buf[sizeof(buf) - 1] = '\0';
    if (buf[0] == '\0') return false;
    out = buf;
    return true;
}

bool default_user_home(std::string& out) {
    if (const char* h = std::getenv("HOME"); h != nullptr && h[0] != '\0') {
        out = h;
        return true;
    }
    if (const struct passwd* pw = ::getpwuid(::geteuid()); pw != nullptr && pw->pw_dir != nullptr && pw->pw_dir[0] != '\0') {
        out = pw->pw_dir;
        return true;
    }
    return false;
}

HostnameFn g_hostname_fn = default_hostname;
UserHomeFn g_user_home_fn = default_user_home;

bool starts_with(const std::string& s, const char* prefix) {
    const std::size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool starts_with(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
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

std::vector<std::string> split_fields(const std::string& s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) break;
        const std::size_t start = i;
        while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        out.push_back(s.substr(start, i - start));
    }
    return out;
}

bool is_service_verb(const std::string& first_word) {
    return first_word == "run" || first_word == "worker" || first_word == "dash";
}

bool is_cold_verb(const std::string& v) {
    return v == "help" || v == "version";
}

bool is_db_credential(const std::string& name) {
    return name == "NOVA_PG_ADMIN_PASSWORD" || name == "NOVA_SPRINT_PG_PASSWORD";
}

std::string env_key(const std::string& kv) {
    const std::size_t eq = kv.find('=');
    return (eq == std::string::npos) ? kv : kv.substr(0, eq);
}

bool env_value(const std::vector<std::string>& env, const std::string& name, std::string& val_out) {
    const std::string pfx = name + "=";
    for (std::size_t i = env.size(); i > 0; --i) {
        if (starts_with(env[i - 1], pfx)) {
            val_out = env[i - 1].substr(pfx.size());
            return true;
        }
    }
    return false;
}

bool has_var(const std::vector<std::string>& env, const std::string& name) {
    std::string ignored;
    return env_value(env, name, ignored);
}

bool flag_value(const std::vector<std::string>& args, const std::string& flag, std::string& val_out) {
    const std::string pfx = flag + "=";
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == flag && i + 1 < args.size()) {
            val_out = args[i + 1];
            return true;
        }
        if (starts_with(args[i], pfx)) {
            val_out = args[i].substr(pfx.size());
            return true;
        }
    }
    return false;
}

bool is_acting_name_flag(const std::string& a) {
    std::size_t i = 0;
    while (i < a.size() && a[i] == '-') ++i;
    if (i == 0 || i + 2 > a.size()) return false;
    if (std::tolower(static_cast<unsigned char>(a[i])) != 'a' ||
        std::tolower(static_cast<unsigned char>(a[i + 1])) != 's') {
        return false;
    }
    return (i + 2 == a.size()) || a[i + 2] == '=';
}

bool is_internal_flag(const std::string& a) {
    if (!starts_with(a, "-")) return false;
    std::size_t i = 0;
    while (i < a.size() && a[i] == '-') ++i;
    return a.compare(i, 8, "internal") == 0;
}

std::string trim_leading_dashes(const std::string& name) {
    std::size_t i = 0;
    while (i < name.size() && name[i] == '-') ++i;
    return name.substr(i);
}

std::string normalize_flag(const std::string& name) {
    const std::string trimmed = trim_leading_dashes(name);
    if (trimmed.empty()) return name;
    return "--" + trimmed;
}

bool is_path_flag(const std::string& canon) {
    return canon == "--brief-file" || canon == "--out" || canon == "--file";
}

bool is_text_flag(const std::string& canon) {
    return canon == "--reason" || canon == "--gate" || canon == "--note" || canon == "--result" ||
           canon == "--on" || canon == "--epoch" || canon == "--stream" || canon == "--state" ||
           canon == "--head" || canon == "--role" || canon == "--width" || canon == "--tiers" ||
           canon == "--base" || canon == "--mode" || canon == "--forge" || canon == "--land" ||
           canon == "--sentinel" || canon == "--needs" || canon == "--usage" || canon == "--cost";
}

bool is_path_verb(const std::string& verb) {
    return verb == "policy set" || verb == "policy check" || verb == "restore";
}

bool is_policy_version(const std::string& s) {
    if (s == "default") return true;
    if (s.empty()) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool is_local_repo(const std::string& v) {
    return starts_with(v, "/") || starts_with(v, ".") || starts_with(v, "~") || starts_with(v, "file:");
}

bool is_abs_path(const std::string& p) {
    return !p.empty() && p[0] == '/';
}

std::string path_base(const std::string& p) {
    if (p.empty()) return ".";
    std::size_t end = p.size();
    while (end > 1 && p[end - 1] == '/') --end;
    const std::size_t slash = p.rfind('/', end - 1);
    if (slash == std::string::npos) return p.substr(0, end);
    if (end == 1) return "/";
    return p.substr(slash + 1, end - slash - 1);
}

std::string clean_path(const std::string& p) {
    return std::filesystem::path(p).lexically_normal().string();
}

bool real_path(const std::string& p, std::string& out, std::string& err) {
    char buf[PATH_MAX];
    if (::realpath(p.c_str(), buf) == nullptr) {
        err = std::strerror(errno);
        return false;
    }
    out = buf;
    return true;
}

std::string resolved_path(const std::string& p) {
    std::string r, ignored;
    if (real_path(p, r, ignored)) return r;
    const std::filesystem::path fp(p);
    const std::filesystem::path parent = fp.parent_path();
    const std::filesystem::path base = fp.filename();
    if (parent.empty() || parent == fp) return p;
    const std::string parent_str = parent.string();
    if (base.empty()) return resolved_path(clean_path(parent_str));
    return (std::filesystem::path(resolved_path(clean_path(parent_str))) / base).string();
}

bool is_within_root(const std::string& root, const std::string& target) {
    if (target == root) return true;
    if (root == "/") return !target.empty() && target[0] == '/';
    return target.size() > root.size() && target.compare(0, root.size(), root) == 0 && target[root.size()] == '/';
}

bool own_path(const Caller& c, const std::string& raw, std::string& out, std::string& err) {
    std::string p = raw;
    const bool url = starts_with(p, "file:");
    if (url) {
        p.erase(0, 5);
        if (starts_with(p, "//")) p.erase(0, 2);
    }
    if (c.project.empty()) {
        err = p + " names a host file, and only a file in your own directory may be named; no directory of yours is known to this call";
        return false;
    }
    if (starts_with(p, "~")) {
        err = p + ": give the path from your own directory, " + c.project + ", without ~";
        return false;
    }
    if (!is_abs_path(p)) {
        p = (std::filesystem::path(c.project) / p).string();
    }
    std::string root, rerr;
    if (!real_path(c.project, root, rerr)) {
        err = "your directory " + c.project + " cannot be read: " + rerr;
        return false;
    }
    const std::string real = resolved_path(clean_path(p));
    if (!is_within_root(root, real)) {
        err = p + " is outside your directory, " + c.project + ": nova-sprint reads and writes only files of yours";
        return false;
    }
    out = url ? ("file://" + real) : real;
    return true;
}

Runner wrap_in_nexus(const Runner& run) {
    return [run](const RunSpec& spec, Result& res, std::string& err) -> bool {
        if (!run(spec, res, err)) return false;
        res.output = in_nexus(res.output);
        return true;
    };
}

std::vector<std::string> who_runs(const Launcher& l, const std::string& verb, const Runner& run,
                                  SteadyTimePoint deadline) {
    RunSpec spec;
    spec.argv.push_back(l.sprint);
    spec.argv.push_back("help");
    for (const auto& w : split_fields(verb)) spec.argv.push_back(w);
    spec.env = l.env;
    spec.dir = l.dir;
    spec.deadline_sec = kDeadlineSec;
    spec.deadline = deadline;
    Result help;
    std::string err;
    if (!run(spec, help, err) || help.code != 0) return {};
    // Find line starting with "who: "
    std::size_t start = 0;
    while (start <= help.output.size()) {
        const std::size_t nl = help.output.find('\n', start);
        const std::string line = (nl == std::string::npos) ? help.output.substr(start)
                                                           : help.output.substr(start, nl - start);
        if (starts_with(line, "who: ")) {
            std::vector<std::string> who;
            for (const auto& w : split_fields(line.substr(5))) {
                if (w == "worker" || w == "coordinator") who.push_back(w);
            }
            return who;
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return {};
}

bool identity_from_show(const Launcher& l, const std::string& ai, const std::vector<std::string>& env,
                        const Runner& run, const Result& refused, SteadyTimePoint deadline, Result& out) {
    RunSpec spec;
    spec.argv = l.argv(ai, "show", {});
    spec.env = env;
    spec.dir = l.dir;
    spec.deadline_sec = kDeadlineSec;
    spec.deadline = deadline;
    Result shown;
    std::string err;
    if (!run(spec, shown, err) || shown.code != 0) {
        out = refused;
        return true;
    }
    Result id_res;
    if (identity_of(shown.output, id_res)) {
        out = std::move(id_res);
        return true;
    }
    out = refused;
    return true;
}

bool parse_request_json(const std::string& body, Request& out, std::string& err) {
    JsonValue root;
    if (!parse_json(body, root, err)) return false;
    if (!root.is_object()) {
        err = "request must be a json object";
        return false;
    }
    out = Request{};
    for (const auto& kv : root.obj) {
        if (iequals(kv.first, "action")) {
            if (!kv.second.is_null()) {
                if (!kv.second.is_string()) {
                    err = "action must be a string";
                    return false;
                }
                out.verb = kv.second.s;
            }
        } else if (iequals(kv.first, "args")) {
            if (!kv.second.is_null()) {
                if (!kv.second.is_array()) {
                    err = "args must be an array";
                    return false;
                }
                for (const auto& elem : kv.second.arr) {
                    if (!elem.is_string()) {
                        err = "args elements must be strings";
                        return false;
                    }
                    out.args.push_back(elem.s);
                }
            }
        } else if (iequals(kv.first, "stdin")) {
            if (!kv.second.is_null()) {
                if (!kv.second.is_string()) {
                    err = "stdin must be a string";
                    return false;
                }
                out.stdin_data = kv.second.s;
            }
        } else if (iequals(kv.first, "full")) {
            if (!kv.second.is_null()) {
                if (!kv.second.is_bool()) {
                    err = "full must be a boolean";
                    return false;
                }
                out.full = kv.second.b;
            }
        } else {
            err = "unknown field \"" + kv.first + "\"";
            return false;
        }
    }
    return true;
}

void set_cloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

void set_nonblock(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

}  // namespace

void set_host_seams_for_test(HostnameFn host_fn, UserHomeFn home_fn) {
    g_hostname_fn = host_fn ? std::move(host_fn) : HostnameFn(default_hostname);
    g_user_home_fn = home_fn ? std::move(home_fn) : UserHomeFn(default_user_home);
}

void reset_host_seams_for_test() {
    g_hostname_fn = default_hostname;
    g_user_home_fn = default_user_home;
}

bool is_valid_verb(const std::string& v) {
    if (v.empty()) return false;
    int words = 0;
    std::size_t i = 0;
    while (i < v.size()) {
        if (words > 0) {
            if (v[i] != ' ') return false;
            ++i;
            if (i >= v.size()) return false;
        }
        ++words;
        if (words > 3) return false;
        if (v[i] < 'a' || v[i] > 'z') return false;
        ++i;
        int len = 1;
        while (i < v.size() && ((v[i] >= 'a' && v[i] <= 'z') || v[i] == '-')) {
            ++len;
            ++i;
            if (len > 32) return false;
        }
        if (i < v.size() && v[i] != ' ') return false;
    }
    return words >= 1 && words <= 3;
}

bool is_valid_ai_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    auto is_alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    if (!is_alnum(name[0])) return false;
    for (std::size_t i = 1; i < name.size(); ++i) {
        const char c = name[i];
        if (!is_alnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool is_work_board(const std::string& verb) {
    return starts_with(verb, "work ");
}

std::string cap_output(const std::string& out, std::size_t total_bytes) {
    const std::size_t full_size = std::max(out.size(), total_bytes);
    if (full_size <= kMaxOutput) return out;
    std::ostringstream note;
    note << "\n\n[Result truncated: the full result is " << full_size
         << " bytes; only its start is kept, " << (kMaxOutput >> 20) << " MiB with this note. "
         << kNarrowing << "]";
    const std::string notice = note.str();
    std::size_t cut = (kMaxOutput > notice.size()) ? (kMaxOutput - notice.size()) : 0u;
    if (cut > out.size()) cut = out.size();
    while (cut > 0 && cut < out.size() && (static_cast<unsigned char>(out[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    return out.substr(0, cut) + notice;
}

void without_started(const std::string& out, std::string& rest, std::string& line) {
    if (!starts_with(out, kStarted)) {
        rest = out;
        line.clear();
        return;
    }
    const std::size_t nl = out.find('\n');
    if (nl != std::string::npos) {
        line = out.substr(0, nl + 1);
        rest = out.substr(nl + 1);
    } else {
        line = out;
        rest.clear();
    }
}

std::string first_line(const std::string& out) {
    std::size_t start = 0;
    while (start <= out.size()) {
        const std::size_t nl = out.find('\n', start);
        std::string l = (nl == std::string::npos) ? out.substr(start) : out.substr(start, nl - start);
        std::size_t a = 0;
        while (a < l.size() && std::isspace(static_cast<unsigned char>(l[a]))) ++a;
        std::size_t b = l.size();
        while (b > a && std::isspace(static_cast<unsigned char>(l[b - 1]))) --b;
        if (b > a) {
            std::string trimmed = l.substr(a, b - a);
            if (trimmed.size() > 200) trimmed.resize(200);
            return trimmed;
        }
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    return "no output";
}

std::vector<std::string> dedup_env(const std::vector<std::string>& env) {
    std::unordered_map<std::string, std::size_t> last_index;
    last_index.reserve(env.size());
    for (std::size_t i = 0; i < env.size(); ++i) {
        last_index[env_key(env[i])] = i;
    }
    std::vector<std::string> out;
    out.reserve(last_index.size());
    for (std::size_t i = 0; i < env.size(); ++i) {
        if (last_index[env_key(env[i])] == i) {
            out.push_back(env[i]);
        }
    }
    return out;
}

std::vector<std::string> acting_env(const Launcher& l, const std::string& ai) {
    std::vector<std::string> env = l.env;
    env.push_back("NOVA_SPRINT_AS=" + ai);
    env.push_back("NOVA_SPRINT_BUS_OWNER=nexus-server");
    return dedup_env(env);
}

std::vector<std::string> Launcher::argv(const std::string& ai, const std::string& verb,
                                        const std::vector<std::string>& args) const {
    std::vector<std::string> out = prefix;
    out.push_back(sprint);
    for (const auto& w : split_fields(verb)) out.push_back(w);
    for (const auto& a : args) out.push_back(a);
    if (!is_cold_verb(verb)) {
        out.push_back("--as");
        out.push_back(ai);
    }
    return out;
}

bool Launcher::without_db_credentials(const std::vector<std::string>& argv_in,
                                      const std::vector<std::string>& env_in,
                                      std::vector<std::string>& argv_out,
                                      std::vector<std::string>& env_out,
                                      std::string& err) const {
    std::vector<std::string> out;
    out.reserve(env_in.size() + 4);
    for (const auto& kv : dedup_env(env_in)) {
        if (!is_db_credential(env_key(kv))) {
            out.push_back(kv);
        }
    }

    std::vector<std::string> pfx = prefix;
    std::size_t end = pfx.size();
    for (std::size_t i = 0; i < pfx.size(); ++i) {
        if (pfx[i] == "--") {
            end = i;
            break;
        }
    }
    const std::vector<std::string> flags(pfx.begin(), pfx.begin() + static_cast<std::ptrdiff_t>(end));

    std::string home;
    if (!env_value(out, "HOME", home)) {
        if (!g_user_home_fn(home) || home.empty()) {
            err = "up: the sprint service names no HOME and this login has none, so the seat's nova-secrets configuration has no default";
            return false;
        }
    }
    const std::string config = clean_path((std::filesystem::path(home) / ".config" / "nova-secrets").string());

    std::string seat;
    if (!env_value(out, "NOVA_SECRETS_SEAT", seat)) {
        if (!flag_value(flags, "--as", seat)) {
            std::string h;
            if (!g_hostname_fn(h) || h.empty()) {
                err = "up: the sprint service names no nova-secrets seat and the host has no name to default it from";
                return false;
            }
            const std::size_t dot = h.find('.');
            seat = (dot == std::string::npos) ? h : h.substr(0, dot);
        }
    }

    struct SecretSetting {
        const char* env;
        const char* flag;
        std::string def;
    };
    const SecretSetting settings[] = {
        {"NOVA_SECRETS_STORE", "--store", clean_path((std::filesystem::path(config) / "store").string())},
        {"NOVA_SECRETS_KEY", "--key", clean_path((std::filesystem::path(config) / (seat + ".key")).string())},
        {"NOVA_SECRETS_PINS", "--pins", clean_path((std::filesystem::path(config) / "pins").string())},
    };
    for (const auto& s : settings) {
        if (!has_var(out, s.env)) {
            std::string val;
            if (!flag_value(flags, s.flag, val)) {
                val = s.def;
            }
            out.push_back(std::string(s.env) + "=" + val);
        }
    }
    if (!has_var(out, "NOVA_SECRETS_SEAT")) {
        out.push_back("NOVA_SECRETS_SEAT=" + seat);
    }

    std::optional<std::size_t> only;
    for (std::size_t i = 0; i < flags.size(); ++i) {
        if (flags[i] == "--only" || starts_with(flags[i], "--only=")) {
            if (only.has_value()) {
                err = "up: the sprint service's nova-secrets prefix has more than one --only";
                return false;
            }
            only = i;
        }
    }

    const std::size_t tail_start = std::min(prefix.size(), argv_in.size());
    if (only.has_value()) {
        std::size_t at = *only;
        std::string names;
        if (starts_with(flags[*only], "--only=")) {
            names = flags[*only].substr(7);
        } else if (*only + 1 < end) {
            at = *only + 1;
            names = flags[*only + 1];
        }
        std::vector<std::string> kept;
        std::size_t pos = 0;
        while (pos <= names.size()) {
            const std::size_t comma = names.find(',', pos);
            const std::string item = (comma == std::string::npos) ? names.substr(pos)
                                                                  : names.substr(pos, comma - pos);
            if (!item.empty() && !is_db_credential(item)) {
                kept.push_back(item);
            }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        if (kept.empty()) {
            argv_out.assign(argv_in.begin() + static_cast<std::ptrdiff_t>(tail_start), argv_in.end());
            env_out = std::move(out);
            return true;
        }
        std::string joined;
        for (std::size_t i = 0; i < kept.size(); ++i) {
            if (i > 0) joined.push_back(',');
            joined += kept[i];
        }
        if (at == *only) {
            pfx[at] = "--only=" + joined;
        } else {
            pfx[at] = joined;
        }
    }

    argv_out = std::move(pfx);
    argv_out.insert(argv_out.end(), argv_in.begin() + static_cast<std::ptrdiff_t>(tail_start), argv_in.end());
    env_out = std::move(out);
    return true;
}

bool Request::check(std::string& err) const {
    if (!is_valid_verb(verb)) {
        err = json_quote(verb) + " is not a nova-sprint verb: one to three lowercase words, as nova-sprint help lists them";
        return false;
    }
    const auto words = split_fields(verb);
    if (!words.empty() && is_service_verb(words[0])) {
        err = verb + " is the server's own service, never a call (run, worker and dash)";
        return false;
    }
    for (const auto& a : args) {
        if (is_acting_name_flag(a)) {
            err = "--as is the calling AI, set by nexus; leave it out";
            return false;
        }
        if (a == "--") {
            err = "-- is refused: nova-sprint's flags go anywhere in the arguments";
            return false;
        }
        if (is_internal_flag(a)) {
            err = a + " is nova-sprint's own internal mode, not a verb";
            return false;
        }
        if (a.find('\0') != std::string::npos) {
            err = "an argument holds a NUL byte";
            return false;
        }
    }
    if (stdin_data.has_value() && verb != "wake") {
        err = "stdin is only for wake (the bus message it reads), not " + verb;
        return false;
    }
    return true;
}

bool parse_context(const std::vector<std::string>& args, Caller& caller_out,
                   std::string& services_out, std::string& err) {
    caller_out = Caller{};
    std::size_t idx = 0;
    if (!args.empty() && args[0] == "--admin") {
        caller_out.admin = true;
        idx = 1;
    }
    const std::size_t rem = args.size() - idx;
    if (rem < 2 || rem > 3 || !is_abs_path(args[idx + 1]) || (rem == 3 && !is_abs_path(args[idx + 2]))) {
        err = "expected mcp-call, [--admin], the calling AI's name, the server's services.json and the AI's directory";
        return false;
    }
    caller_out.name = args[idx];
    services_out = args[idx + 1];
    if (rem == 3) caller_out.project = args[idx + 2];
    return true;
}

bool confine(const Caller& c, const std::string& verb, const std::vector<std::string>& args,
             std::vector<std::string>& out, std::string& err) {
    if (c.admin || is_work_board(verb)) {
        out = args;
        return true;
    }
    out = args;
    const bool is_pv = is_path_verb(verb);
    bool in_path = false;
    bool expect_repo = false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const std::string a = out[i];
        const std::size_t eq_pos = a.find('=');
        const bool eq = (eq_pos != std::string::npos);
        const std::string name = eq ? a.substr(0, eq_pos) : a;
        const std::string value = eq ? a.substr(eq_pos + 1) : std::string{};
        const bool is_flag = starts_with(a, "-") && !trim_leading_dashes(name).empty();
        const std::string canon = is_flag ? normalize_flag(name) : std::string{};

        if (is_flag && is_text_flag(canon)) {
            if (!eq && i + 1 < out.size()) ++i;
            in_path = false;
            expect_repo = false;
            continue;
        }
        if (is_flag && (is_path_flag(canon) || canon == "--repo")) {
            in_path = is_path_flag(canon);
            expect_repo = (canon == "--repo") && !eq;
            if (!eq) continue;
            if (canon == "--repo" && !is_local_repo(value)) continue;
            std::string p;
            if (!own_path(c, value, p, err)) return false;
            out[i] = name + "=" + p;
            continue;
        }
        if (is_flag) {
            in_path = false;
            expect_repo = false;
            continue;
        }
        bool is_path = false;
        if (expect_repo) {
            expect_repo = false;
            is_path = is_local_repo(a);
        } else if (in_path) {
            is_path = true;
        } else if (is_pv) {
            is_path = (verb != "policy check") || !is_policy_version(a);
        } else {
            is_path = starts_with(a, "/") || starts_with(a, "~") || starts_with(a, "file:");
        }
        if (is_path) {
            std::string p;
            if (!own_path(c, a, p, err)) return false;
            out[i] = p;
        }
    }
    return true;
}

bool sprint_launcher(const std::string& data, Launcher& out, std::string& err) {
    JsonValue root;
    std::string jerr;
    if (!parse_json(data, root, jerr) || !root.is_object()) {
        err = "services.json does not read: " + (jerr.empty() ? "not an object" : jerr);
        return false;
    }
    const JsonValue* services = json_find_ci(root, "services");
    if (services && services->is_array()) {
        for (const auto& sv : services->arr) {
            if (!sv.is_object()) continue;
            if (const JsonValue* en = json_find_ci(sv, "enabled"); en && en->is_bool() && !en->b) {
                continue;
            }
            std::string sname;
            if (const JsonValue* nv = json_find_ci(sv, "name"); nv && nv->is_string()) sname = nv->s;
            const JsonValue* av = json_find_ci(sv, "argv");
            if (!av || !av->is_array()) continue;
            std::vector<std::string> argv;
            for (const auto& elem : av->arr) {
                if (elem.is_string()) argv.push_back(elem.s);
            }
            for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
                if (path_base(argv[i]) != "nova-sprint" || argv[i + 1] != "run") continue;
                if (!is_abs_path(argv[i])) {
                    err = "service " + sname + " runs nova-sprint by a relative path, " + argv[i];
                    return false;
                }
                Launcher l;
                l.prefix.assign(argv.begin(), argv.begin() + static_cast<std::ptrdiff_t>(i));
                l.sprint = argv[i];
                if (const JsonValue* ev = json_find_ci(sv, "env"); ev && ev->is_object()) {
                    for (const auto& kv : ev->obj) {
                        if (kv.first == "NOVA_SPRINT_AS") continue;
                        if (kv.second.is_string()) l.env.push_back(kv.first + "=" + kv.second.s);
                    }
                    l.env = dedup_env(l.env);
                    std::sort(l.env.begin(), l.env.end());
                }
                if (const JsonValue* cwd = json_find_ci(sv, "cwd"); cwd && cwd->is_string()) l.dir = cwd->s;
                out = std::move(l);
                return true;
            }
        }
    }
    err = "no enabled service in the server's services.json runs `nova-sprint run`, so this host has no sprint for the tool to act in";
    return false;
}

std::string hook_in(const std::string& output, const std::string& ai) {
    static const std::string kNeedle = "hook in first: nova-sprint hook --as ";
    std::size_t pos = 0;
    while ((pos = output.find(kNeedle, pos)) != std::string::npos) {
        std::size_t p = pos + kNeedle.size();
        const std::size_t name_start = p;
        while (p < output.size() && !std::isspace(static_cast<unsigned char>(output[p]))) ++p;
        const std::string who = output.substr(name_start, p - name_start);
        static const std::string kRoleFlag = " --role ";
        if (output.compare(p, kRoleFlag.size(), kRoleFlag) == 0) {
            p += kRoleFlag.size();
            std::string role;
            if (output.compare(p, 6, "worker") == 0) {
                role = "worker";
                p += 6;
            } else if (output.compare(p, 11, "coordinator") == 0) {
                role = "coordinator";
                p += 11;
            }
            if (!role.empty()) {
                const bool word_end = (p >= output.size()) ||
                                      (!std::isalnum(static_cast<unsigned char>(output[p])) && output[p] != '_');
                if (word_end) {
                    if (who == ai) return role;
                    return {};
                }
            }
        }
        pos += kNeedle.size();
    }
    return {};
}

std::string hook_fix(const std::string& verb, const std::string& role) {
    return "nexus: nexus did not hook you in: it never hooks you in, takes a seat or picks a role for you; it "
           "only keeps a hook you made when your bus hook starts again. nova-sprint " + verb +
           " needs your sprint hook, and yours is not current (you unhooked, or your nexus bus hook started again "
           "and has not yet claimed your name, or keeping your hook was refused). If you mean to act in the sprint, "
           "hook in yourself, in the role you mean to hold (nova-sprint has " + role +
           " for your row): nexus_sprint {\"action\":\"hook\",\"args\":[\"--role\",\"" + role + "\"]}, then " +
           verb + " again. show, queue, check and next need no hook.\n";
}

bool call_sprint(const Caller& c, const std::string& request_json, const Launcher& l,
                 const Runner& raw_run, Result& out, std::string& err) {
    if (!is_valid_ai_name(c.name)) {
        err = "the calling AI's name is not a nova-bus name";
        return false;
    }
    if (request_json.size() > kMaxRequest) {
        err = "the request exceeds the maximum size";
        return false;
    }
    Request r;
    std::string perr;
    if (!parse_request_json(request_json, r, perr)) {
        err = "the request does not read: " + perr;
        return false;
    }
    if (!r.check(err)) return false;
    std::vector<std::string> args;
    if (!confine(c, r.verb, r.args, args, err)) return false;

    const SteadyTimePoint shared_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kDeadlineSec);
    const Runner run = wrap_in_nexus(raw_run);
    RunSpec spec;
    spec.argv = l.argv(c.name, r.verb, args);
    spec.env = is_cold_verb(r.verb) ? dedup_env(l.env) : acting_env(l, c.name);
    spec.dir = l.dir;
    spec.deadline_sec = kDeadlineSec;
    spec.deadline = shared_deadline;
    if (r.stdin_data.has_value()) spec.stdin_data = *r.stdin_data;

    if (r.verb == "up") {
        std::vector<std::string> up_argv, up_env;
        if (!l.without_db_credentials(spec.argv, spec.env, up_argv, up_env, err)) {
            return false;
        }
        spec.argv = std::move(up_argv);
        spec.env = std::move(up_env);
    }

    Result first;
    if (!run(spec, first, err)) return false;
    if (first.code == 0 && !r.full) {
        const std::string orig = first.output;
        first.output = shaped(r.verb, args, orig);
        if (first.output != orig) {
            first.total_output_bytes = first.output.size();
        }
    }
    if (first.code != 1 || r.verb == "hook" || r.verb == "unhook") {
        out = std::move(first);
        return true;
    }
    const std::string role = hook_in(first.output, c.name);
    if (role.empty() || is_work_board(r.verb)) {
        out = std::move(first);
        return true;
    }
    if (r.verb == "identity" && args.empty()) {
        return identity_from_show(l, c.name, spec.env, run, first, shared_deadline, out);
    }
    if (role == "worker") {
        const auto who = who_runs(l, r.verb, run, shared_deadline);
        if (who.size() == 1 && who[0] == "coordinator") {
            out.output = "SPRINT REFUSED " + r.verb + ": " + r.verb +
                         " is the coordinator's verb (nova-sprint help " + r.verb +
                         ": who: coordinator) and your sprint row is a worker's, so hooking in as a worker would not "
                         "let you run it. Ask the coordinator, or read the record with nexus_sprint show.\n";
            out.code = 1;
            out.total_output_bytes = out.output.size();
            return true;
        }
    }
    out.output = first.output + hook_fix(r.verb, role);
    out.code = first.code;
    out.total_output_bytes = out.output.size();
    return true;
}

bool rehook_sprint(const std::string& ai, const Launcher& l, const Runner& run,
                   Result& out, std::string& err) {
    if (!is_valid_ai_name(ai)) {
        err = json_quote(ai) + " is not a nova-bus name";
        return false;
    }
    const SteadyTimePoint shared_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kRehookDeadlineSec);
    const auto env = acting_env(l, ai);
    RunSpec show_spec;
    show_spec.argv = l.argv(ai, "show", {ai});
    show_spec.env = env;
    show_spec.dir = l.dir;
    show_spec.deadline_sec = kRehookDeadlineSec;
    show_spec.deadline = shared_deadline;
    Result shown;
    if (!run(show_spec, shown, err)) return false;
    if (shown.code != 0) {
        out.output = "REHOOK NONE " + ai + ": its sprint row does not read (" + first_line(shown.output) + ")\n";
        out.code = 0;
        return true;
    }
    const BodyParts bp = body_of(shown.output);
    JsonValue obj;
    std::string jerr;
    std::string row_name, row_role, row_session;
    bool valid_row = false;
    if (bp.found && parse_json(bp.object, obj, jerr) && obj.is_object()) {
        if (const JsonValue* nv = json_find_ci(obj, "name"); nv && nv->is_string()) row_name = nv->s;
        if (const JsonValue* rv = json_find_ci(obj, "role"); rv && rv->is_string()) row_role = rv->s;
        if (const JsonValue* sv = json_find_ci(obj, "session"); sv && sv->is_string()) row_session = sv->s;
        valid_row = (row_name == ai);
    }
    if (!valid_row) {
        out.output = "REHOOK NONE " + ai + ": show printed no row of " + ai + "\n";
        out.code = 0;
        return true;
    }
    if (row_role != "worker" && row_role != "coordinator") {
        out.output = "REHOOK NONE " + ai + ": not hooked in to the sprint\n";
        out.code = 0;
        return true;
    }
    if (row_session.empty()) {
        out.output = "REHOOK NONE " + ai + ": unhooked (role " + row_role + " kept, no session)\n";
        out.code = 0;
        return true;
    }
    RunSpec hook_spec;
    hook_spec.argv = l.argv(ai, "hook", {"--role", row_role});
    hook_spec.env = env;
    hook_spec.dir = l.dir;
    hook_spec.deadline_sec = kRehookDeadlineSec;
    hook_spec.deadline = shared_deadline;
    Result hooked;
    if (!run(hook_spec, hooked, err)) return false;
    if (hooked.code != 0) {
        out.output = "REHOOK REFUSED " + ai + " role=" + row_role + ": " + first_line(hooked.output) + "\n";
        out.code = hooked.code;
        return true;
    }
    out.output = "REHOOKED " + ai + " role=" + row_role + " (its own hook, on the bus hook started again)\n";
    out.code = 0;
    return true;
}

bool read_services(const std::string& path, std::string& data_out, std::string& err) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        err = std::strerror(errno);
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        err = std::strerror(errno);
        ::close(fd);
        return false;
    }
    if (!S_ISREG(st.st_mode) || (st.st_mode & 0022u) != 0 || st.st_uid != ::geteuid()) {
        err = path + " is not a file of this login's that only it can write";
        ::close(fd);
        return false;
    }
    data_out.clear();
    char buf[8192];
    constexpr std::size_t kMaxServices = 4u << 20;
    while (data_out.size() < kMaxServices) {
        const std::size_t want = std::min(sizeof(buf), kMaxServices - data_out.size());
        const ssize_t n = ::read(fd, buf, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            err = std::strerror(errno);
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        data_out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return true;
}

bool exec_run(const RunSpec& spec, Result& out, std::string& err, const LogSink& started_log) {
    if (spec.argv.empty()) {
        err = "nova-sprint could not be run: empty argv";
        return false;
    }
    const SteadyTimePoint deadline =
        spec.deadline.value_or(std::chrono::steady_clock::now() + std::chrono::seconds(spec.deadline_sec));
    if (std::chrono::steady_clock::now() >= deadline) {
        err = "nova-sprint did not finish within " + std::to_string(spec.deadline_sec) + "s and was ended";
        return false;
    }

    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    auto close_pair = [](int p[2]) {
        if (p[0] >= 0) ::close(p[0]);
        if (p[1] >= 0) ::close(p[1]);
        p[0] = p[1] = -1;
    };
    if (::pipe(in_pipe) != 0 || ::pipe(out_pipe) != 0 || ::pipe(err_pipe) != 0) {
        err = std::string("nova-sprint could not be run: ") + std::strerror(errno);
        close_pair(in_pipe);
        close_pair(out_pipe);
        close_pair(err_pipe);
        return false;
    }
    set_cloexec(err_pipe[0]);
    set_cloexec(err_pipe[1]);

    const std::vector<std::string> env_dedup = dedup_env(spec.env);

    std::vector<char*> c_argv;
    c_argv.reserve(spec.argv.size() + 1);
    for (const auto& a : spec.argv) c_argv.push_back(const_cast<char*>(a.c_str()));
    c_argv.push_back(nullptr);

    std::vector<char*> c_env;
    c_env.reserve(env_dedup.size() + 1);
    for (const auto& e : env_dedup) c_env.push_back(const_cast<char*>(e.c_str()));
    c_env.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        err = std::string("nova-sprint could not be run: ") + std::strerror(errno);
        close_pair(in_pipe);
        close_pair(out_pipe);
        close_pair(err_pipe);
        return false;
    }
    if (pid == 0) {
        ::signal(SIGPIPE, SIG_DFL);
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(in_pipe[0], STDIN_FILENO);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(out_pipe[1], STDERR_FILENO);
        if (in_pipe[0] > STDERR_FILENO) ::close(in_pipe[0]);
        if (out_pipe[1] > STDERR_FILENO) ::close(out_pipe[1]);
        if (!spec.dir.empty() && ::chdir(spec.dir.c_str()) != 0) {
            const int e = errno;
            const ssize_t ignored = ::write(err_pipe[1], &e, sizeof(e));
            (void)ignored;
            ::_exit(127);
        }
        ::execve(c_argv[0], c_argv.data(), c_env.data());
        const int e = errno;
        const ssize_t ignored = ::write(err_pipe[1], &e, sizeof(e));
        (void)ignored;
        ::_exit(127);
    }

    ::close(in_pipe[0]);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    int exec_errno = 0;
    for (;;) {
        const ssize_t n = ::read(err_pipe[0], &exec_errno, sizeof(exec_errno));
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(err_pipe[0]);

    if (exec_errno != 0) {
        ::close(in_pipe[1]);
        ::close(out_pipe[0]);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        err = std::string("nova-sprint could not be run: ") + std::strerror(exec_errno);
        return false;
    }

    set_nonblock(in_pipe[1]);
    set_nonblock(out_pipe[0]);

    std::size_t in_off = 0;
    if (spec.stdin_data.empty()) {
        ::close(in_pipe[1]);
        in_pipe[1] = -1;
    }

    std::string raw_out;
    std::size_t total_read = 0;
    bool timed_out = false;
    bool child_exited = false;
    int status = 0;
    std::optional<SteadyTimePoint> drain_deadline;
    const int wait_delay_ms = std::max(0, spec.wait_delay_ms);
    char buf[8192];

    while (!child_exited || in_pipe[1] >= 0 || out_pipe[0] >= 0) {
        const auto now = std::chrono::steady_clock::now();
        if (!child_exited) {
            const pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                child_exited = true;
                if (in_pipe[1] >= 0) {
                    ::close(in_pipe[1]);
                    in_pipe[1] = -1;
                }
                drain_deadline = std::min(deadline, now + std::chrono::milliseconds(wait_delay_ms));
            } else if (w < 0 && errno != EINTR) {
                if (in_pipe[1] >= 0) ::close(in_pipe[1]);
                if (out_pipe[0] >= 0) ::close(out_pipe[0]);
                err = std::string("nova-sprint wait failed: ") + std::strerror(errno);
                return false;
            }
        }

        if (child_exited) {
            if (out_pipe[0] < 0) break;
            if (now >= *drain_deadline) {
                for (;;) {
                    const ssize_t nr = ::read(out_pipe[0], buf, sizeof(buf));
                    if (nr > 0) {
                        const std::size_t nread = static_cast<std::size_t>(nr);
                        total_read += nread;
                        if (raw_out.size() < kMaxOutput + 65536u) {
                            const std::size_t keep = std::min(nread, (kMaxOutput + 65536u) - raw_out.size());
                            raw_out.append(buf, keep);
                        }
                        continue;
                    }
                    if (nr == 0) {
                        ::close(out_pipe[0]);
                        out_pipe[0] = -1;
                    }
                    break;
                }
                break;
            }
        } else {
            if (now >= deadline) {
                timed_out = true;
                break;
            }
        }

        const SteadyTimePoint eff_deadline = child_exited ? *drain_deadline : deadline;
        const auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(eff_deadline - now).count();
        const long long bounded_rem = std::max<long long>(0, rem_ms);

        if (in_pipe[1] >= 0 || out_pipe[0] >= 0) {
            const int timeout_ms = static_cast<int>(std::min<long long>(bounded_rem, child_exited ? 100 : 50));
            struct pollfd fds[2];
            nfds_t nfds = 0;
            int idx_in = -1, idx_out = -1;
            if (in_pipe[1] >= 0) {
                idx_in = static_cast<int>(nfds);
                fds[nfds++] = {in_pipe[1], POLLOUT, 0};
            }
            if (out_pipe[0] >= 0) {
                idx_out = static_cast<int>(nfds);
                fds[nfds++] = {out_pipe[0], POLLIN, 0};
            }
            const int pr = ::poll(fds, nfds, timeout_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (idx_in >= 0 && (fds[idx_in].revents & (POLLOUT | POLLERR | POLLHUP))) {
                const ssize_t nw = ::write(in_pipe[1], spec.stdin_data.data() + in_off,
                                           spec.stdin_data.size() - in_off);
                if (nw > 0) {
                    in_off += static_cast<std::size_t>(nw);
                    if (in_off >= spec.stdin_data.size()) {
                        ::close(in_pipe[1]);
                        in_pipe[1] = -1;
                    }
                } else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    ::close(in_pipe[1]);
                    in_pipe[1] = -1;
                }
            }
            if (idx_out >= 0 && (fds[idx_out].revents & (POLLIN | POLLHUP | POLLERR))) {
                for (;;) {
                    const ssize_t nr = ::read(out_pipe[0], buf, sizeof(buf));
                    if (nr > 0) {
                        const std::size_t nread = static_cast<std::size_t>(nr);
                        total_read += nread;
                        if (raw_out.size() < kMaxOutput + 65536u) {
                            const std::size_t keep = std::min(nread, (kMaxOutput + 65536u) - raw_out.size());
                            raw_out.append(buf, keep);
                        }
                        continue;
                    }
                    if (nr == 0) {
                        ::close(out_pipe[0]);
                        out_pipe[0] = -1;
                        break;
                    }
                    if (errno == EINTR) continue;
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    ::close(out_pipe[0]);
                    out_pipe[0] = -1;
                    break;
                }
            }
        } else {
            // Both pipes are closed, but the child is still alive; wait bounded by deadline.
            const int sleep_ms = static_cast<int>(std::min<long long>(bounded_rem, 25));
            (void)::poll(nullptr, 0, sleep_ms);
        }
    }

    if (in_pipe[1] >= 0) ::close(in_pipe[1]);
    if (out_pipe[0] >= 0) ::close(out_pipe[0]);

    if (timed_out) {
        ::kill(pid, SIGKILL);
        int st = 0;
        while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        err = "nova-sprint did not finish within " + std::to_string(spec.deadline_sec) + "s and was ended";
        return false;
    }

    if (!child_exited) {
        while (::waitpid(pid, &status, 0) < 0) {
            if (errno == EINTR) continue;
            err = std::string("nova-sprint wait failed: ") + std::strerror(errno);
            return false;
        }
    }

    std::string rest, started_line;
    without_started(raw_out, rest, started_line);
    if (!started_line.empty() && started_log) started_log(started_line);

    out.output = std::move(rest);
    out.total_output_bytes = (total_read >= started_line.size()) ? (total_read - started_line.size()) : out.output.size();
    if (WIFEXITED(status)) {
        out.code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        out.code = 255;
    } else {
        out.code = 1;
    }
    return true;
}

}  // namespace nexus::sprint_tool
