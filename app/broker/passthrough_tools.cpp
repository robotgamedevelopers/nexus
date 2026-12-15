// nexus application, layer A7: nexus_sprint, nexus_tools and nexus_go_cache_clean at parity with v1 (main).
// See passthrough_tools.h for what is ported from where.
#include "app/broker/passthrough_tools.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif !defined(_WIN32)
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

namespace fs = std::filesystem;
using passthrough::in_nexus;
using passthrough::sprint_hook_fix;
using passthrough::sprint_shaped;

// ---------------------------------------------------------------------------------------------------------------
// Small text helpers (Go's strings package, as the v1 helpers use it).

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

std::string trim_left(std::string_view s, char c) {
    std::size_t i = 0;
    while (i < s.size() && s[i] == c) ++i;
    return std::string(s.substr(i));
}

std::string trim_space(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> fields(std::string_view s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        if (i >= s.size()) break;
        std::size_t j = i;
        while (j < s.size() && !std::isspace(static_cast<unsigned char>(s[j]))) ++j;
        out.emplace_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

std::vector<std::string> split_lines(std::string_view s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t nl = s.find('\n', start);
        if (nl == std::string_view::npos) { out.emplace_back(s.substr(start)); break; }
        out.emplace_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

std::string join(const std::vector<std::string>& v, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

// Go's %q for the plain strings these messages hold.
std::string go_quote(std::string_view s) {
    std::string out = "\"";
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\x%02x", c);
                    out += buf;
                } else {
                    out.push_back(ch);
                }
        }
    }
    return out + "\"";
}

// encoding/json with SetEscapeHTML(false), for a string.
std::string json_quote(std::string_view s) {
    std::string out = "\"";
    for (std::size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\u%04x", c);
            out += buf;
        } else if (c == 0xE2 && i + 2 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0x80 &&
                   (static_cast<unsigned char>(s[i + 2]) == 0xA8 || static_cast<unsigned char>(s[i + 2]) == 0xA9)) {
            out += static_cast<unsigned char>(s[i + 2]) == 0xA8 ? "\\u2028" : "\\u2029";
            i += 2;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out + "\"";
}

std::string json_quote_list(const std::vector<std::string>& v) {
    std::string out = "[";
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i) out += ",";
        out += json_quote(v[i]);
    }
    return out + "]";
}

std::string env_val(const std::vector<std::string>& env, std::string_view key) {
    for (const std::string& e : env) {
        const auto eq = e.find('=');
        if (eq != std::string::npos && std::string_view(e.data(), eq) == key) return e.substr(eq + 1);
    }
    return {};
}

const JsonValue* find_ci(const JsonValue& obj, std::string_view key) {
    if (!obj.is_object()) return nullptr;
    for (const auto& kv : obj.object_val) if (kv.first == key) return &kv.second;
    for (const auto& kv : obj.object_val) {
        if (kv.first.size() != key.size()) continue;
        bool same = true;
        for (std::size_t i = 0; i < key.size() && same; ++i) {
            same = std::tolower(static_cast<unsigned char>(kv.first[i])) == std::tolower(static_cast<unsigned char>(key[i]));
        }
        if (same) return &kv.second;
    }
    return nullptr;
}

std::string str_of(const JsonValue& obj, std::string_view key) {
    const JsonValue* v = find_ci(obj, key);
    return v != nullptr && v->is_string() ? v->string_val : std::string();
}
std::int64_t int_of(const JsonValue& obj, std::string_view key) {
    const JsonValue* v = find_ci(obj, key);
    return v != nullptr && v->is_int() ? v->int_val : 0;
}
bool bool_of(const JsonValue& obj, std::string_view key) {
    const JsonValue* v = find_ci(obj, key);
    return v != nullptr && v->is_bool() && v->bool_val;
}

BrokerInfraResult result_of(bool ok, bool refused, std::string text, std::string cap, std::string target,
                            std::string action, AccessDomain dom) {
    return BrokerInfraResult{ok, refused, std::move(text), std::move(cap), std::move(target), std::move(action), dom, {}};
}

// ---------------------------------------------------------------------------------------------------------------
// Where the v1 helpers are: beside the server, as v1 packages them (src/server/setup.cpp; server.cpp paths_.bin), or
// NEXUS_HELPER_DIR in the server's own environment (never an AI's).

std::string executable_dir() {
#if defined(__APPLE__)
    char buf[4096];
    std::uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
    std::error_code ec;
    const fs::path p = fs::canonical(buf, ec);
    return ec ? std::string() : p.parent_path().string();
#elif !defined(_WIN32)
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    return fs::path(buf).parent_path().string();
#else
    return {};
#endif
}

std::string helper_dir(const std::vector<std::string>& inherited_env) {
    const std::string set = env_val(inherited_env, "NEXUS_HELPER_DIR");
    if (!set.empty() && fs::path(set).is_absolute()) return set;
    return executable_dir();
}

// drivers/claude/src/tool-helper.ts helperEnv: a helper gets only the AI's wall (and TMPDIR inside a write wall).
std::vector<std::string> helper_env(const std::vector<std::string>& inherited_env) {
    std::vector<std::string> out;
    for (const char* k : {"NEXUS_WALL_READ", "NEXUS_WALL_WRITE", "NEXUS_WALL_DENY"}) {
        for (const std::string& e : inherited_env) {
            if (starts_with(e, std::string(k) + "=")) { out.push_back(e); break; }
        }
    }
    if (!env_val(inherited_env, "NEXUS_WALL_WRITE").empty()) {
        const std::string tmp = env_val(inherited_env, "TMPDIR");
        if (!tmp.empty()) out.push_back("TMPDIR=" + tmp);
    }
    return out;
}

int clamp_seconds(std::int64_t s) { return s > INT_MAX ? INT_MAX : static_cast<int>(s); }

std::string timeout_words() {
    return "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there is no upper limit).";
}

// ---------------------------------------------------------------------------------------------------------------
// nexus_tools: nexus-tools mcp-call (drivers/claude/src/toolkit.ts, tool-helper.ts callHelper).

constexpr int kToolkitSeconds = 15;  // tools.json nexus_tools timeoutSeconds

BrokerInfraResult handle_tools(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                               ProcessRunner& runner, const std::vector<std::string>& inherited_env) {
    std::string action;
    args.get_string("action", action);
    PolicyQuery pq{caller, "nexus_tools", action, "nexus-tools", false, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return result_of(false, true, dec.reason, dec.capability, "nexus-tools", action, dec.domain);
    const std::string dir = helper_dir(inherited_env);
    if (dir.empty()) return result_of(false, false, "Toolkit unavailable", dec.capability, "nexus-tools", action, dec.domain);
    const std::string body = dump_json(args);
    if (body.size() > 1024u * 1024u) {
        return result_of(false, true, "Tool request exceeds 1 MiB", dec.capability, "nexus-tools", action, dec.domain);
    }
    CommandSpec spec;
    spec.program = dir + "/nexus-tools";
    spec.argv = {spec.program, "mcp-call"};
    spec.env = helper_env(inherited_env);
    const CommandOutput out = runner.run(spec, kToolkitSeconds, body);
    if (out.timed_out) {
        return result_of(false, false,
                         "Timed out after " + std::to_string(kToolkitSeconds) +
                             " s (the limit), killed: nexus-tools did not answer in time.",
                         dec.capability, "nexus-tools", action, dec.domain);
    }
    if (!out.spawn_error.empty()) {
        return result_of(false, false, "Toolkit unavailable", dec.capability, "nexus-tools", action, dec.domain);
    }
    if (out.exit_code != 0) {
        const std::string rest = trim_space(out.stderr_text);
        return result_of(false, false, rest.empty() ? "Tool helper failed" : rest, dec.capability, "nexus-tools", action,
                         dec.domain);
    }
    return result_of(true, false, out.stdout_text, dec.capability, "nexus-tools", action, dec.domain);
}

// ---------------------------------------------------------------------------------------------------------------
// nexus_go_cache_clean: nexus-nova mcp-call go-cache-clean (drivers/claude/src/nova.ts callNova).

constexpr std::int64_t kNovaDefaultSeconds = 10800;  // tools.json: timeoutFrom nexus_fleet, timeoutArg default
constexpr std::size_t kNovaKeep = 131072;            // nova.ts kNovaKeep: the output's end is kept

BrokerInfraResult handle_go_cache_clean(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                        ProcessRunner& runner, const std::vector<std::string>& inherited_env) {
    std::string action;
    args.get_string("action", action);
    const std::string cap0 = "bridge.nexus_go_cache_clean";
    if (!args.is_object()) return result_of(false, true, "arguments must be a JSON object", cap0, "nexus-nova", action, caller.access_domain());
    // The call's own timeoutSeconds, of any length; the helper never sees it.
    std::int64_t seconds = kNovaDefaultSeconds;
    JsonValue body = JsonValue::make_object();
    for (const auto& kv : args.object_val) {
        if (kv.first == "timeoutSeconds") {
            if (kv.second.is_null()) continue;
            if (!kv.second.is_int() || kv.second.int_val < 1) {
                return result_of(false, true, timeout_words(), cap0, "nexus-nova", action, caller.access_domain());
            }
            seconds = kv.second.int_val;
            continue;
        }
        body.set(kv.first, kv.second);
    }
    PolicyQuery pq{caller, "nexus_go_cache_clean", action, "nova-go-cache-clean", action == "clean", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return result_of(false, true, dec.reason, dec.capability, "nexus-nova", action, dec.domain);
    const std::string text_body = dump_json(body);
    if (text_body.size() > 1024u * 1024u) {
        return result_of(false, true, "Tool request exceeds 1 MiB", dec.capability, "nexus-nova", action, dec.domain);
    }
    const std::string dir = helper_dir(inherited_env);
    if (dir.empty()) return result_of(false, false, "nova tools unavailable", dec.capability, "nexus-nova", action, dec.domain);
    CommandSpec spec;
    spec.program = dir + "/nexus-nova";
    spec.argv = {spec.program, "mcp-call", "go-cache-clean"};
    spec.env = helper_env(inherited_env);
    const CommandOutput out = runner.run(spec, clamp_seconds(seconds), text_body);
    std::string code, kept;
    if (!out.spawn_error.empty()) {
        code = "error";
        kept = "nexus-nova: " + out.spawn_error + "\n";
    } else {
        code = out.timed_out ? "timeout" : std::to_string(out.exit_code);
        kept = out.stdout_text + out.stderr_text;
        if (kept.size() > kNovaKeep) kept = "[earlier output cut]\n" + kept.substr(kept.size() - kNovaKeep);
    }
    const std::string said = out.timed_out
        ? "Timed out after " + std::to_string(seconds) +
              " s (the limit), killed: nexus-nova go-cache-clean was ended when its timeoutSeconds ran out. Run it "
              "again with a higher timeoutSeconds (any length; there is no upper limit).\n"
        : std::string();
    return result_of(code == "0", false, "Exit " + code + "\n" + said + kept, dec.capability, "nexus-nova", action,
                     dec.domain);
}

// ---------------------------------------------------------------------------------------------------------------
// nexus_sprint: tools/sprint main.go call, over v2's launcher.

constexpr int kSprintDeadlineSeconds = 600;  // tools/sprint kDeadline (10 minutes)
const std::vector<std::string> kServiceVerbs = {"run", "worker", "dash"};
const std::vector<std::string> kCold = {"help", "version"};
const std::vector<std::string> kPathFlags = {"--brief-file", "--out", "--file"};
const std::vector<std::string> kTextFlags = {
    "--reason", "--gate", "--note", "--result", "--on", "--epoch", "--stream", "--state", "--head", "--role", "--width",
    "--tiers", "--base", "--mode", "--forge", "--land", "--sentinel", "--needs", "--usage", "--cost",
};
const std::vector<std::string> kPathVerbs = {"policy set", "policy check", "restore"};

template <class T>
bool contains(const std::vector<T>& v, const T& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

bool sprint_word(std::string_view w) {
    if (w.empty() || w.size() > 32 || w[0] < 'a' || w[0] > 'z') return false;
    for (const char c : w) if (!((c >= 'a' && c <= 'z') || c == '-')) return false;
    return true;
}

// ^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$
bool sprint_verb(std::string_view v) {
    std::size_t words = 0, start = 0;
    while (true) {
        const std::size_t sp = v.find(' ', start);
        const std::string_view w = v.substr(start, sp == std::string_view::npos ? std::string_view::npos : sp - start);
        if (!sprint_word(w)) return false;
        ++words;
        if (sp == std::string_view::npos) break;
        start = sp + 1;
    }
    return words >= 1 && words <= 3;
}

// (?i)^-+as(=|$)
bool acting_name(std::string_view a) {
    std::size_t i = 0;
    while (i < a.size() && a[i] == '-') ++i;
    if (i == 0 || i + 2 > a.size()) return false;
    if (std::tolower(static_cast<unsigned char>(a[i])) != 'a' || std::tolower(static_cast<unsigned char>(a[i + 1])) != 's') {
        return false;
    }
    return i + 2 == a.size() || a[i + 2] == '=';
}

bool work_board(std::string_view verb) { return starts_with(verb, "work "); }

bool is_policy_version(std::string_view s) {
    if (s == "default") return true;
    if (s.empty()) return false;
    for (const char c : s) if (c < '0' || c > '9') return false;
    return true;
}

bool local_repo(std::string_view v) {
    return starts_with(v, "/") || starts_with(v, ".") || starts_with(v, "~") || starts_with(v, "file:");
}

std::string go_clean(const fs::path& p) {
    std::string s = p.lexically_normal().string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s.empty() ? std::string(".") : s;
}

// tools/sprint resolved: p with the links in its longest existing part resolved.
std::string resolved(const std::string& p) {
    std::error_code ec;
    const fs::path real = fs::canonical(p, ec);
    if (!ec) return real.string();
    const fs::path path(p);
    const std::string dir = path.parent_path().string();
    if (dir.empty() || dir == p) return p;
    return go_clean(fs::path(resolved(go_clean(dir))) / path.filename());
}

struct SprintCaller {
    std::string name, project;
    bool admin = false;
};

bool own_path(const SprintCaller& c, std::string p, std::string& out, std::string& why) {
    const bool url = starts_with(p, "file:");
    if (url) {
        p = p.substr(5);
        if (starts_with(p, "//")) p = p.substr(2);
    }
    if (c.project.empty()) {
        why = p + " names a host file, and only a file in your own directory may be named; no directory of yours is known to this call";
        return false;
    }
    if (starts_with(p, "~")) {
        why = p + ": give the path from your own directory, " + c.project + ", without ~";
        return false;
    }
    if (!fs::path(p).is_absolute()) p = go_clean(fs::path(c.project) / p);
    std::error_code ec;
    const fs::path root_p = fs::canonical(c.project, ec);
    if (ec) {
        why = "your directory " + c.project + " cannot be read: " + ec.message();
        return false;
    }
    const std::string root = root_p.string();
    const std::string real = resolved(go_clean(p));
    const bool inside = real == root || root == "/" || starts_with(real, root + "/");
    if (!inside) {
        why = p + " is outside your directory, " + c.project + ": nova-sprint reads and writes only files of yours";
        return false;
    }
    out = url ? "file://" + real : real;
    return true;
}

// tools/sprint confine.
bool confine(const SprintCaller& c, const std::string& verb, std::vector<std::string>& args, std::string& why) {
    if (c.admin || work_board(verb)) return true;
    const bool is_path_verb = contains(kPathVerbs, verb);
    bool in_path = false, expect_repo = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string a = args[i];
        const std::size_t eqpos = a.find('=');
        const bool eq = eqpos != std::string::npos;
        const std::string name = eq ? a.substr(0, eqpos) : a;
        const std::string value = eq ? a.substr(eqpos + 1) : std::string();
        const bool is_flag = starts_with(a, "-") && !trim_left(name, '-').empty();
        const std::string canon = is_flag ? "--" + trim_left(name, '-') : std::string();
        bool is_path = false;
        if (is_flag && contains(kTextFlags, canon)) {
            if (!eq && i + 1 < args.size()) ++i;
            in_path = expect_repo = false;
            continue;
        } else if (is_flag && (contains(kPathFlags, canon) || canon == "--repo")) {
            in_path = contains(kPathFlags, canon);
            expect_repo = canon == "--repo" && !eq;
            if (!eq) continue;
            if (canon == "--repo" && !local_repo(value)) continue;
            std::string p;
            if (!own_path(c, value, p, why)) return false;
            args[i] = name + "=" + p;
            continue;
        } else if (is_flag) {
            in_path = expect_repo = false;
            continue;
        } else if (expect_repo) {
            expect_repo = false;
            is_path = local_repo(a);
        } else if (in_path) {
            is_path = true;
        } else if (is_path_verb) {
            is_path = verb != "policy check" || !is_policy_version(a);
        } else {
            is_path = starts_with(a, "/") || starts_with(a, "~") || starts_with(a, "file:");
        }
        if (is_path) {
            std::string p;
            if (!own_path(c, a, p, why)) return false;
            args[i] = p;
        }
    }
    return true;
}

struct SprintRun {
    std::string output;
    int code = 0;
    bool failed = false;  // could not run, or out of time: `output` is the reason
};

class SprintLauncher {
public:
    SprintLauncher(std::string sprint, std::vector<std::string> env, ProcessRunner& runner)
        : sprint_(std::move(sprint)), env_(std::move(env)), runner_(runner),
          deadline_(std::chrono::steady_clock::now() + std::chrono::seconds(kSprintDeadlineSeconds)) {}

    std::vector<std::string> argv(const std::string& ai, const std::string& verb, const std::vector<std::string>& args) const {
        std::vector<std::string> out{sprint_};
        for (auto& w : fields(verb)) out.push_back(w);
        out.insert(out.end(), args.begin(), args.end());
        if (!contains(kCold, verb)) {
            out.emplace_back("--as");
            out.push_back(ai);
        }
        return out;
    }
    const std::vector<std::string>& env() const { return env_; }
    std::vector<std::string> acting_env(const std::string& ai) const {
        std::vector<std::string> e = env_;
        e.push_back("NOVA_SPRINT_AS=" + ai);
        e.emplace_back("NOVA_SPRINT_BUS_OWNER=nexus-server");
        return e;
    }

    // inNexusRun: each output through in_nexus.
    SprintRun run(const std::vector<std::string>& argv, const std::vector<std::string>& env, const std::string& stdin_data) {
        const auto left = std::chrono::duration_cast<std::chrono::seconds>(deadline_ - std::chrono::steady_clock::now()).count();
        SprintRun r;
        if (left <= 0) {
            r.failed = true;
            r.output = "nova-sprint did not finish within 10m0s and was ended";
            return r;
        }
        CommandSpec spec;
        spec.program = sprint_;
        spec.argv = argv;
        spec.env = env;
        const CommandOutput out = runner_.run(spec, static_cast<int>(left), stdin_data);
        if (out.timed_out) {
            r.failed = true;
            r.output = "nova-sprint did not finish within 10m0s and was ended";
            return r;
        }
        if (!out.spawn_error.empty()) {
            r.failed = true;
            r.output = "nova-sprint could not be run: " + out.spawn_error;
            return r;
        }
        r.output = in_nexus(out.stdout_text + out.stderr_text);
        r.code = out.exit_code;
        return r;
    }

private:
    std::string sprint_;
    std::vector<std::string> env_;
    ProcessRunner& runner_;
    std::chrono::steady_clock::time_point deadline_;
};

// hook in first: nova-sprint hook --as (\S+) --role (worker|coordinator)\b, for ai.
std::string hook_in(const std::string& output, const std::string& ai) {
    static const std::string kLead = "hook in first: nova-sprint hook --as ";
    std::size_t at = output.find(kLead);
    if (at == std::string::npos) return {};
    at += kLead.size();
    std::size_t end = at;
    while (end < output.size() && !std::isspace(static_cast<unsigned char>(output[end]))) ++end;
    if (end == at || output.substr(at, end - at) != ai) return {};
    const std::string rest = output.substr(end);
    for (const char* role : {"worker", "coordinator"}) {
        const std::string want = std::string(" --role ") + role;
        if (starts_with(rest, want)) {
            const std::size_t after = want.size();
            if (after == rest.size()) return role;
            const unsigned char c = static_cast<unsigned char>(rest[after]);
            if (!(std::isalnum(c) || c == '_')) return role;
        }
    }
    return {};
}

std::vector<std::string> who_runs(SprintLauncher& l, const std::string& verb) {
    std::vector<std::string> argv{l.argv("", "help", {})};
    // help is cold: no --as. Then the verb's own words.
    for (auto& w : fields(verb)) argv.push_back(w);
    const SprintRun help = l.run(argv, l.env(), {});
    if (help.failed || help.code != 0) return {};
    for (const std::string& line : split_lines(help.output)) {
        if (!starts_with(line, "who: ")) continue;
        std::vector<std::string> who;
        for (const auto& w : fields(line.substr(5))) {
            if (w == "worker" || w == "coordinator") who.push_back(w);
        }
        return who;
    }
    return {};
}

bool identity_of(const std::string& out, std::string& text, int& code);

BrokerInfraResult handle_sprint(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir, ProcessRunner& runner,
                                const std::vector<std::string>& inherited_env) {
    const std::string cap0 = "bridge.nexus_sprint";
    const AccessDomain dom0 = caller.access_domain();
    std::string verb;
    const JsonValue* av = args.find("action");
    if (av != nullptr && av->is_string()) verb = av->string_val;
    auto refuse = [&](const std::string& why) { return result_of(false, true, why, cap0, "nova-sprint", verb, dom0); };
    if (!args.is_object()) return refuse("the request does not read: arguments must be a JSON object");
    // drivers/claude/src/sprint.ts: the service verbs, before the helper.
    if (av != nullptr && av->is_string()) {
        const auto words = fields(verb);
        if (!verb.empty() && !words.empty() && contains(kServiceVerbs, words[0]) &&
            (verb.size() == words[0].size() || verb[words[0].size()] == ' ')) {
            return refuse("run, worker and dash are the server's services");
        }
    }
    // The request, as tools/sprint decodes it: action, args, stdin, full; nothing else.
    std::vector<std::string> sargs;
    bool has_stdin = false, full = false;
    std::string stdin_data;
    for (const auto& kv : args.object_val) {
        if (kv.first == "action") {
            if (!kv.second.is_string()) return refuse("the request does not read: action must be a string");
        } else if (kv.first == "args") {
            if (kv.second.is_null()) continue;
            if (!kv.second.is_array() || kv.second.array_val.size() > 256) {
                return refuse("the request does not read: args must be an array of at most 256 strings");
            }
            for (const auto& a : kv.second.array_val) {
                if (!a.is_string()) return refuse("the request does not read: args must be an array of at most 256 strings");
                sargs.push_back(a.string_val);
            }
        } else if (kv.first == "stdin") {
            if (kv.second.is_null()) continue;
            if (!kv.second.is_string()) return refuse("the request does not read: stdin must be a string");
            has_stdin = true;
            stdin_data = kv.second.string_val;
        } else if (kv.first == "full") {
            if (!kv.second.is_bool()) return refuse("the request does not read: full must be true or false");
            full = kv.second.bool_val;
        } else {
            return refuse("the request does not read: json: unknown field " + go_quote(kv.first));
        }
    }
    // tools/sprint request.check.
    if (!sprint_verb(verb)) {
        return refuse(go_quote(verb) + " is not a nova-sprint verb: one to three lowercase words, as nova-sprint help lists them");
    }
    if (contains(kServiceVerbs, fields(verb)[0])) {
        return refuse(verb + " is the server's own service, never a call (run, worker and dash)");
    }
    for (const auto& a : sargs) {
        if (acting_name(a)) return refuse("--as is the calling AI, set by nexus; leave it out");
        if (a == "--") return refuse("-- is refused: nova-sprint's flags go anywhere in the arguments");
        if (starts_with(trim_left(a, '-'), "internal") && starts_with(a, "-")) {
            return refuse(a + " is nova-sprint's own internal mode, not a verb");
        }
        if (a.find('\0') != std::string::npos) return refuse("an argument holds a NUL byte");
    }
    if (has_stdin && verb != "wake") return refuse("stdin is only for wake (the bus message it reads), not " + verb);

    SprintCaller who{caller.ai_name, {}, caller.is_admin && !caller.is_child};
    if (!dir.ai_work_root_base.empty()) who.project = go_clean(fs::path(dir.ai_work_root_base) / caller.ai_name);
    std::string why;
    if (!confine(who, verb, sargs, why)) return refuse(why);

    const bool writes = !(verb == "help" || verb == "version" || verb == "show" || verb == "queue" || verb == "check" ||
                          verb == "next");
    PolicyQuery pq{caller, "nexus_sprint", verb, "nova-sprint", writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return result_of(false, true, dec.reason, dec.capability, "nova-sprint", verb, dec.domain);
    auto answer = [&](const SprintRun& r) {
        if (r.failed) return result_of(false, false, r.output, dec.capability, "nova-sprint", verb, dec.domain);
        if (r.code != 0) {
            // The helper's exit: its output and the status on standard error, which the driver gives the AI trimmed.
            return result_of(false, false, trim_space(r.output + "\nnova-sprint exited " + std::to_string(r.code) + "\n"),
                             dec.capability, "nova-sprint", verb, dec.domain);
        }
        return result_of(true, false, r.output, dec.capability, "nova-sprint", verb, dec.domain);
    };

    SprintLauncher l(nova_bridge_bin_dir(dir, inherited_env) + "/nova-sprint", nova_bridge_env(inherited_env, caller), runner);
    const std::string& ai = caller.ai_name;
    const std::vector<std::string> env = contains(kCold, verb) ? l.env() : l.acting_env(ai);
    SprintRun first = l.run(l.argv(ai, verb, sargs), env, stdin_data);
    if (first.failed) return answer(first);
    if (first.code == 0 && !full) first.output = sprint_shaped(verb, sargs, first.output);
    // Nexus never acts as the AI without the AI asking (models/SprintHook.tla, OnlyTheAIHooks): the one verb asked,
    // and a "hook in first" refusal goes back with the call that fixes it, for the AI to make or not.
    if (first.code != 1 || verb == "hook" || verb == "unhook") return answer(first);
    const std::string role = hook_in(first.output, ai);
    if (role.empty() || work_board(verb)) return answer(first);
    if (verb == "identity" && sargs.empty()) {
        const SprintRun shown = l.run(l.argv(ai, "show", {}), env, {});
        if (shown.failed || shown.code != 0) return answer(first);
        SprintRun id;
        if (identity_of(shown.output, id.output, id.code)) return answer(id);
        return answer(first);
    }
    if (role == "worker") {
        const auto who_list = who_runs(l, verb);
        if (who_list.size() == 1 && who_list[0] == "coordinator") {
            SprintRun r;
            r.code = 1;
            r.output = "SPRINT REFUSED " + verb + ": " + verb + " is the coordinator's verb (nova-sprint help " + verb +
                       ": who: coordinator) and your sprint row is a worker's, so hooking in as a worker would not let you "
                       "run it. Ask the coordinator, or read the record with nexus_sprint show.\n";
            return answer(r);
        }
    }
    first.output += sprint_hook_fix(verb, role);
    return answer(first);
}

// ---------------------------------------------------------------------------------------------------------------
// tools/sprint shape.go.

constexpr std::size_t kSummaryCap = 16u << 10;
constexpr std::size_t kQueueLines = 40;

std::string kb(std::size_t n) { return std::to_string((n + 1023) / 1024) + " KB"; }

void framed(const std::string& out, std::vector<std::string>& lines, std::string& next) {
    std::string t = out;
    while (!t.empty() && t.back() == '\n') t.pop_back();
    lines = split_lines(t);
    next.clear();
    if (!lines.empty() && starts_with(lines.back(), "next: ")) {
        next = lines.back();
        lines.pop_back();
    }
}

std::string capped(const std::string& verb, const std::string& out) {
    if (out.size() <= kSummaryCap) return out;
    const std::size_t nl = out.substr(0, kSummaryCap).rfind('\n');
    const std::size_t cut = nl == std::string::npos ? 0 : nl + 1;
    return out.substr(0, cut) + "nexus: " + verb + " printed " + kb(out.size()) + "; the first " + kb(cut) +
           " are above. full: true returns all of it.\n";
}

void queue_lines(const std::string& out, std::vector<std::string>& head, std::vector<std::string>& producers,
                 std::string& next) {
    std::vector<std::string> lines;
    framed(out, lines, next);
    for (const auto& l : lines) {
        if (l.find(" stream=") != std::string::npos && l.find(" state=") != std::string::npos) producers.push_back(l);
        else if (producers.empty()) head.push_back(l);
    }
}

std::string count_line(const std::map<std::string, std::size_t>& n) {
    std::vector<std::pair<std::string, std::size_t>> keys(n.begin(), n.end());
    std::stable_sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
    });
    std::vector<std::string> parts;
    for (const auto& k : keys) parts.push_back(k.first + "=" + std::to_string(k.second));
    return parts.empty() ? std::string("none") : join(parts, " ");
}

std::string field_of(const std::string& line, const std::string& name) {
    for (const auto& f : fields(line)) {
        if (starts_with(f, name + "=")) return f.substr(name.size() + 1);
    }
    return "-";
}

std::string queue_summary(const std::string& out) {
    std::vector<std::string> head, producers;
    std::string next;
    queue_lines(out, head, producers, next);
    std::map<std::string, std::size_t> by_state, by_stream;
    for (const auto& p : producers) {
        ++by_state[field_of(p, "state")];
        ++by_stream[field_of(p, "stream")];
    }
    std::string b;
    for (const auto& h : head) b += h + "\n";
    b += "queue: " + std::to_string(producers.size()) + " producers not yet final (nova-sprint printed " + kb(out.size()) +
         "; this is a summary)\n";
    b += "by state: " + count_line(by_state) + "\n";
    b += "by stream: " + count_line(by_stream) + "\n";
    const std::size_t shown = std::min(producers.size(), kQueueLines);
    b += "first " + std::to_string(shown) + " in deal order:\n";
    for (std::size_t i = 0; i < shown; ++i) b += producers[i] + "\n";
    b += "nexus: full: true returns every line; args [\"--stream\",\"<s>\"] narrows it to one stream; show <card> reads one card.\n";
    if (!next.empty()) b += next + "\n";
    return capped("queue", b);
}

// body: the JSON object in show's output, from its first line "{" to its last "}".
bool snapshot_body(const std::string& out, std::vector<std::string>& head, JsonValue& snap, std::string& next) {
    std::vector<std::string> lines;
    framed(out, lines, next);
    std::size_t start = lines.size();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (lines[i] == "{") { start = i; break; }
    }
    if (start == lines.size()) return false;
    std::size_t end = lines.size();
    for (std::size_t i = lines.size(); i-- > 0;) {
        if (lines[i] == "}") { end = i; break; }
    }
    if (end == lines.size() || end < start) return false;
    head.assign(lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(start));
    std::vector<std::string> object(lines.begin() + static_cast<std::ptrdiff_t>(start),
                                    lines.begin() + static_cast<std::ptrdiff_t>(end) + 1);
    std::string why;
    const std::string text = join(object, "\n");
    if (!parse_json(text, snap, why, false, text.size() + 1) || !snap.is_object()) return false;
    return int_of(snap, "Epoch") != 0;
}

std::string snapshot_summary_of(const std::string& out, bool& ok) {
    std::vector<std::string> head;
    JsonValue s;
    std::string next;
    ok = snapshot_body(out, head, s, next);
    if (!ok) return {};
    std::string b;
    for (const auto& h : head) b += h + "\n";
    b += "sprint epoch=" + std::to_string(int_of(s, "Epoch")) + " seq=" + std::to_string(int_of(s, "Seq")) +
         " policy=" + std::to_string(int_of(s, "Policy")) + " stopped=" + (bool_of(s, "Stopped") ? "true" : "false");
    const std::string reason = str_of(s, "StopReason");
    if (!reason.empty()) b += " reason=" + go_quote(reason);
    b += " (a summary of show; nova-sprint printed " + kb(out.size()) + ")\n";
    const JsonValue* ident = find_ci(s, "Identity");
    const std::string iname = ident != nullptr ? str_of(*ident, "Name") : std::string();
    const std::string iemail = ident != nullptr ? str_of(*ident, "Email") : std::string();
    if (!iname.empty() || !iemail.empty()) b += "identity: " + iname + " <" + iemail + ">\n";
    else b += "identity: not set\n";

    struct Stream { std::string name; std::int64_t pos; bool held; };
    std::vector<Stream> streams;
    if (const JsonValue* st = find_ci(s, "Streams"); st != nullptr && st->is_object()) {
        for (const auto& kv : st->object_val) streams.push_back({kv.first, int_of(kv.second, "pos"), bool_of(kv.second, "held")});
    }
    std::sort(streams.begin(), streams.end(), [](const Stream& a, const Stream& c) {
        if (a.pos != c.pos) return a.pos < c.pos;
        return a.name < c.name;
    });
    std::vector<std::string> names;
    for (const auto& st : streams) names.push_back(st.held ? st.name + "(held)" : st.name);
    b += "streams (" + std::to_string(names.size()) + "): " + join(names, " ") + "\n";

    std::vector<std::string> rows;
    if (const JsonValue* rs = find_ci(s, "Rows"); rs != nullptr && rs->is_object()) {
        for (const auto& kv : rs->object_val) {
            const std::string role = str_of(kv.second, "role"), state = str_of(kv.second, "state");
            std::string row = kv.first + ":" + (role.empty() ? "unhooked" : role) + "/" + (state.empty() ? "-" : state);
            if (bool_of(kv.second, "held")) row += "(held)";
            rows.push_back(row);
        }
    }
    std::sort(rows.begin(), rows.end());
    b += "rows (" + std::to_string(rows.size()) + "): " + join(rows, " ") + "\n";

    std::map<std::string, std::size_t> producers, consumers, judgements;
    std::size_t ncards = 0, njudgements = 0;
    if (const JsonValue* cs = find_ci(s, "Cards"); cs != nullptr && cs->is_object()) {
        for (const auto& kv : cs->object_val) {
            ++ncards;
            if (str_of(kv.second, "of").empty()) ++producers[str_of(kv.second, "state")];
            else ++consumers[str_of(kv.second, "state")];
        }
    }
    b += "cards (" + std::to_string(ncards) + "): producers " + count_line(producers) + "; consumers " +
         count_line(consumers) + "\n";
    if (const JsonValue* js = find_ci(s, "Judgements"); js != nullptr && js->is_object()) {
        for (const auto& kv : js->object_val) {
            ++njudgements;
            ++judgements[str_of(kv.second, "state")];
        }
    }
    b += "judgements (" + std::to_string(njudgements) + "): " + count_line(judgements) + "\n";
    b += "nexus: full: true returns the whole snapshot; show <card|stream|row> reads one record; queue lists the producers in deal order.\n";
    if (!next.empty()) b += next + "\n";
    return capped("show", b);
}

bool identity_of(const std::string& out, std::string& text, int& code) {
    std::vector<std::string> head;
    JsonValue s;
    std::string next;
    if (!snapshot_body(out, head, s, next)) return false;
    const JsonValue* ident = find_ci(s, "Identity");
    const std::string iname = ident != nullptr ? str_of(*ident, "Name") : std::string();
    const std::string iemail = ident != nullptr ? str_of(*ident, "Email") : std::string();
    if (iname.empty() && iemail.empty()) {
        text = "SPRINT REFUSED identity: the sprint has no commit identity; the coordinator sets it: nova-sprint identity "
               "--name \"<git user.name>\" --email \"<git user.email>\" --reason \"<why>\"\n";
        code = 1;
        return true;
    }
    text = "IDENTITY " + iname + " <" + iemail + ">\n";
    if (!next.empty()) text += next + "\n";
    code = 0;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// tools/capabilities HintCall.

bool hint_call(const std::string& family, const std::string& rest, std::string& call) {
    if (rest.find_first_of("|;&$`'\"\\") != std::string::npos) return false;
    const auto words = fields(rest);
    std::vector<std::string> kept;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (words[i] == "--as" || words[i] == "--actor" || words[i] == "--pg") { ++i; continue; }
        if (starts_with(words[i], "--as=") || starts_with(words[i], "--actor=") || starts_with(words[i], "--pg=")) continue;
        kept.push_back(words[i]);
    }
    if (kept.empty()) return false;
    auto with_args = [&](const std::string& tool) {
        std::string s = "{\"action\":" + json_quote(kept[0]);
        if (kept.size() > 1) s += ",\"args\":" + json_quote_list(std::vector<std::string>(kept.begin() + 1, kept.end()));
        return tool + " " + s + "}";
    };
    if (family == "sprint") { call = with_args("nexus_sprint"); return true; }
    if (family == "fleet") { call = with_args("nexus_fleet"); return true; }
    if (family == "sandbox") {
        if (kept.size() != 1) return false;
        call = "nexus_sandbox {\"action\":" + json_quote(kept[0]) + "}";
        return true;
    }
    if (family == "config") { call = "nexus_registry {\"args\":" + json_quote_list(kept) + "}"; return true; }
    return false;
}

// One line through the hint pattern (?m)(^|[ (;,])((?:next|run): )nova-(sprint|sandbox|fleet|config) ([^\n]*)$:
// the leftmost match runs to the line's end, so a line holds at most one.
std::string hint_line(const std::string& line) {
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (i > 0) {
            const char p = line[i - 1];
            if (p != ' ' && p != '(' && p != ';' && p != ',') continue;
        }
        std::string lead;
        if (starts_with(std::string_view(line).substr(i), "next: ")) lead = "next: ";
        else if (starts_with(std::string_view(line).substr(i), "run: ")) lead = "run: ";
        else continue;
        const std::string after = line.substr(i + lead.size());
        if (!starts_with(after, "nova-")) continue;
        for (const char* fam : {"sprint", "sandbox", "fleet", "config"}) {
            const std::string f = std::string(fam) + " ";
            if (!starts_with(std::string_view(after).substr(5), f)) continue;
            std::string call;
            if (!hint_call(fam, after.substr(5 + f.size()), call)) return line;
            return line.substr(0, i) + lead + call;
        }
    }
    return line;
}

}  // namespace

namespace passthrough {

std::string nexus_hints(std::string_view text) {
    if (text.find("nova-") == std::string_view::npos) return std::string(text);
    const auto lines = split_lines(text);
    std::vector<std::string> out;
    out.reserve(lines.size());
    for (const auto& l : lines) out.push_back(hint_line(l));
    return join(out, "\n");
}

std::string in_nexus(std::string_view text) {
    static const std::string kUpstream =
        "your pushes are not waking you: run your bus hook under your harness's wake tool (nova-sprint help playbook coordinator)";
    static const std::string kNexus =
        "nexus keeps your bus hook and shows you each NEEDS YOU as a turn, so nothing is missing from your wake: these "
        "judgements wait for your answer. nexus_sprint next lists them; nexus_sprint judge <id> <choice> --reason <why> "
        "answers one";
    std::string out = nexus_hints(text);
    if (out.find(kUpstream) == std::string::npos) return out;
    auto lines = split_lines(out);
    for (auto& l : lines) {
        // ^(UNSEEN [0-9]+ judgements open, oldest [^:\n]+: )<upstream>$
        if (!starts_with(l, "UNSEEN ") || l.size() < kUpstream.size() ||
            l.compare(l.size() - kUpstream.size(), kUpstream.size(), kUpstream) != 0) {
            continue;
        }
        const std::string lead = l.substr(0, l.size() - kUpstream.size());
        std::size_t i = 7, d = i;
        while (i < lead.size() && lead[i] >= '0' && lead[i] <= '9') ++i;
        if (i == d) continue;
        static const std::string kMid = " judgements open, oldest ";
        if (lead.compare(i, kMid.size(), kMid) != 0) continue;
        const std::string age = lead.substr(i + kMid.size());
        if (age.size() < 3 || age.compare(age.size() - 2, 2, ": ") != 0) continue;
        if (age.substr(0, age.size() - 2).find(':') != std::string::npos) continue;
        l = lead + kNexus;
    }
    return join(lines, "\n");
}

std::string sprint_shaped(const std::string& verb, const std::vector<std::string>& args, const std::string& out) {
    if (verb == "show") {
        std::string positional;
        for (const auto& a : args) {
            if (!starts_with(a, "-")) { positional = a; break; }
        }
        if (positional.empty() && !contains(args, std::string("--stitch"))) {
            bool ok = false;
            std::string s = snapshot_summary_of(out, ok);
            if (ok) return s;
        }
    } else if (verb == "queue") {
        std::vector<std::string> head, producers;
        std::string next;
        queue_lines(out, head, producers, next);
        if (out.size() > kSummaryCap || producers.size() > kQueueLines) return queue_summary(out);
    } else {
        return out;
    }
    return capped(verb, out);
}

std::string sprint_hook_fix(const std::string& verb, const std::string& role) {
    return "nexus: nexus did not hook you in: it never hooks you in, takes a seat or picks a role for you; it only keeps "
           "a hook you made when your bus hook starts again. nova-sprint " + verb + " needs your sprint hook, and yours is "
           "not current (you unhooked, or your nexus bus hook started again and has not yet claimed your name, or keeping "
           "your hook was refused). If you mean to act in the sprint, hook in yourself, in the role you mean to hold "
           "(nova-sprint has " + role + " for your row): nexus_sprint {\"action\":\"hook\",\"args\":[\"--role\",\"" + role +
           "\"]}, then " + verb + " again. show, queue, check and next need no hook.\n";
}

}  // namespace passthrough

bool is_passthrough_tool(std::string_view tool_name) {
    return tool_name == "nexus_sprint" || tool_name == "nexus_tools" || tool_name == "nexus_go_cache_clean";
}

BrokerInfraResult handle_passthrough(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env) {
    if (tool_name == "nexus_sprint") return handle_sprint(caller, args, policy, dir, runner, inherited_env);
    if (tool_name == "nexus_tools") return handle_tools(caller, args, policy, runner, inherited_env);
    return handle_go_cache_clean(caller, args, policy, runner, inherited_env);
}

}  // namespace nexus::app::broker
