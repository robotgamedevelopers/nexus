// nexus application, layer A7: nexus_own, PQ nexus_ssh, SEC-02 nexus_github, scoped nexus_secrets, and HostNovaBridge.
#include "app/broker/ssh_github.h"
#include "app/broker/ledger_view.h"
#include "app/broker/ssh_login.h"
#include "core/platform/platform.h"
#include "app/broker/confined_io.h"
#include "app/broker/project_shell.h"
#include "app/broker/registry_tool.h"
#include "app/broker/ssh_fleet.h"
#include "app/broker/ssh_job.h"

#include <algorithm>
#include <charconv>
#include <climits>
#include <atomic>
#include <optional>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

bool has_nul(std::string_view s) { return s.find('\0') != std::string_view::npos; }

bool has_ctrl_or_nul(std::string_view s) {
    for (const unsigned char c : s) if (c < 0x20u || c == 0x7Fu) return true;
    return false;
}

void wipe_secret(std::string& s) {
    if (!s.empty()) {
        volatile char* p = &s[0];
        for (std::size_t i = 0; i < s.size(); ++i) p[i] = '\0';
        s.clear();
    }
}

bool valid_secret_name(std::string_view s) {
    if (s.empty() || s.size() > 128 || !std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '.' && c != '_' && c != ':' && c != '-') return false;
    }
    return s.find("..") == std::string_view::npos && s.rfind("NEXUS_BROKER_", 0) != 0;
}

bool valid_ssh_name(std::string_view s) {
    if (s.empty() || s.size() > 128 || !std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const unsigned char c : s) if (!std::isalnum(c) && c != '.' && c != '_' && c != '-') return false;
    return true;
}

bool has_path_part(std::string_view path, std::string_view part) {
    std::size_t pos = 0;
    while (pos <= path.size()) {
        const std::size_t slash = path.find('/', pos);
        const std::string_view tok = path.substr(pos, slash == std::string_view::npos ? std::string_view::npos : slash - pos);
        if (tok == part) return true;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return false;
}

bool valid_until(std::string_view s) {
    if (s.empty()) return true;
    if (s.front() == '+') {
        if (s.size() < 3 || s.size() > 8 || (s.back() != 'm' && s.back() != 'h') || s[1] < '1' || s[1] > '9') return false;
        for (std::size_t i = 1; i + 1 < s.size(); ++i) if (s[i] < '0' || s[i] > '9') return false;
        return true;
    }
    if (s.size() == 20 && s[4] == '-' && s[7] == '-' && s[10] == 'T' && s[13] == ':' && s[16] == ':' && s[19] == 'Z') {
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (i == 4 || i == 7 || i == 10 || i == 13 || i == 16 || i == 19) continue;
            if (s[i] < '0' || s[i] > '9') return false;
        }
        return true;
    }
    return false;
}

bool check_unknown_keys(const JsonValue& obj, const std::set<std::string_view>& allowed,
                        const std::set<std::string_view>& spoof_keys, std::string& why) {
    if (!obj.is_object()) { why = "arguments must be a JSON object"; return false; }
    for (const auto& kv : obj.object_val) {
        if (spoof_keys.count(kv.first)) {
            why = "REFUSED: forbidden identity/credential selector key '" + kv.first +
                  "'; caller identity is bound by server session";
            return false;
        }
        if (!allowed.count(kv.first)) { why = "unknown argument key '" + kv.first + "'"; return false; }
    }
    return true;
}

std::string join_strings(const std::vector<std::string>& items, const char* sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out += sep;
        out += items[i];
    }
    return out;
}

std::string ssh_job_key(const std::string& ai, const std::string& host, const std::string& job) {
    return ai + "|" + host + "|" + job;
}

// nexus_ssh and nexus_github answer with at most v1's 131,072 bytes of output (src/server/ssh_call.h:52
// kSshOutputLimit), and a cut answer ends "[output truncated]" as v1's does (nexus_rpc/broker_tools.py:156).
constexpr std::size_t kV1OutputLimit = 131072;
// v1 decodes the kept bytes with errors="replace": each maximal invalid subpart (a cut-off tail too) is one U+FFFD.
void cut_as_v1(std::string& text, bool truncated) {
    if (text.size() > kV1OutputLimit) {
        text.resize(kV1OutputLimit);
        truncated = true;
    }
    text = ssh_job::utf8_replace(text);
    if (truncated) text += "\n[output truncated]";
}

BrokerInfraResult make_ok(std::string action, std::string target, std::string cap, AccessDomain dom,
                          std::vector<std::string> keys, std::string text) {
    return BrokerInfraResult{true, false, std::move(text), std::move(cap), std::move(target), std::move(action), dom,
                             std::move(keys)};
}

BrokerInfraResult make_refusal(std::string action, std::string target, std::string cap, AccessDomain dom,
                               std::vector<std::string> keys, std::string reason) {
    return BrokerInfraResult{false, true, std::move(reason), std::move(cap), std::move(target), std::move(action), dom,
                             std::move(keys)};
}

std::string find_env_val(const std::vector<std::string>& env, std::string_view key) {
    for (const std::string& e : env) {
        const auto eq = e.find('=');
        if (eq != std::string::npos && std::string_view(e.data(), eq) == key) {
            const std::string val = e.substr(eq + 1);
            if (!has_ctrl_or_nul(val)) return val;
        }
    }
    return {};
}

// F9: Strictly scrubbed minimal base environment (ONLY safe PATH, HOME, LANG).
std::vector<std::string> minimal_safe_env(const std::vector<std::string>& inherited) {
    std::string path = find_env_val(inherited, "PATH");
    std::string home = find_env_val(inherited, "HOME");
    std::string lang = find_env_val(inherited, "LANG");
    if (path.empty()) path = "/usr/local/bin:/usr/bin:/bin";
    if (home.empty()) home = "/nonexistent";
    if (lang.empty()) lang = "C.UTF-8";
    return {"PATH=" + path, "HOME=" + home, "LANG=" + lang};
}

#if !defined(_WIN32)
bool is_shared_tmp_root_or_direct_child(std::string_view p) {
    while (p.size() > 1 && p.back() == '/') p.remove_suffix(1);
    for (std::string_view root : {"/tmp", "/var/tmp", "/private/tmp"}) {
        if (p == root) return true;
        if (p.size() > root.size() + 1 && p.substr(0, root.size()) == root && p[root.size()] == '/') {
            const std::string_view rest = p.substr(root.size() + 1);
            if (rest.find('/') == std::string_view::npos) return true;
        }
    }
    return false;
}
#endif

// H9: Never default broker security paths (GH_CONFIG_DIR, known_hosts, agent socket) to shared /tmp.
// Require an explicit, absolute, non-traversing path; reject shared /tmp direct children and any
// existing symlink, foreign-owned, or group/world-writable path.
bool validate_broker_private_path(const std::string& path, const char* label, std::string& err) {
    if (path.empty()) {
        err = std::string("broker ") + label + " must be configured (never defaults to shared tmp)";
        return false;
    }
    if (has_ctrl_or_nul(path) || has_path_part(path, "..")) {
        err = std::string("broker ") + label + " contains invalid path characters or traversal";
        return false;
    }
#if !defined(_WIN32)
    if (path.front() != '/') {
        err = std::string("broker ") + label + " must be an absolute path";
        return false;
    }
    if (is_shared_tmp_root_or_direct_child(path)) {
        err = std::string("broker ") + label + " must not point to shared tmp";
        return false;
    }
    struct stat st{};
    if (::lstat(path.c_str(), &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            err = std::string("broker ") + label + " must not be a symlink";
            return false;
        }
        if (st.st_uid != ::geteuid()) {
            err = std::string("broker ") + label + " must be owned by the broker user";
            return false;
        }
        if ((st.st_mode & 0022) != 0) {
            err = std::string("broker ") + label + " must not be group- or world-writable";
            return false;
        }
    }
#endif
    return true;
}

std::vector<std::string> clean_ssh_env(const std::vector<std::string>& inherited, const std::string& agent_sock,
                                       const std::vector<std::string>& key_names) {
    std::string path = find_env_val(inherited, "PATH");
    std::string lang = find_env_val(inherited, "LANG");
    if (path.empty()) path = "/usr/local/bin:/usr/bin:/bin";
    if (lang.empty()) lang = "C.UTF-8";
    return {
        "PATH=" + path,
        "HOME=/nonexistent",
        "LANG=" + lang,
        "SSH_AUTH_SOCK=" + agent_sock,
        "NEXUS_SSH_VAULT_KEYS=" + join_strings(key_names, ","),
    };
}

std::vector<std::string> clean_gh_env(const std::vector<std::string>& inherited, const std::string& cfg) {
    std::vector<std::string> env = minimal_safe_env(inherited);
    env.push_back("GH_CONFIG_DIR=" + cfg);
    env.push_back("XDG_DATA_HOME=" + cfg);
    env.push_back("XDG_STATE_HOME=" + cfg);
    env.emplace_back("GIT_DISCOVERY_ACROSS_FILESYSTEM=0");
    env.push_back("GIT_CEILING_DIRECTORIES=" + cfg);
    env.emplace_back("GH_PROMPT_DISABLED=1");
    env.emplace_back("GH_BROWSER=false");
    env.emplace_back("BROWSER=/usr/bin/false");
    env.emplace_back("GH_EDITOR=false");
    env.emplace_back("NO_COLOR=1");
    env.emplace_back("GH_NO_UPDATE_NOTIFIER=1");
    return env;
}

std::vector<std::string> clean_nova_bridge_env(const std::vector<std::string>& inherited, const CallerContext& caller) {
    std::vector<std::string> env = minimal_safe_env(inherited);
    env.push_back("NOVA_AI=" + caller.ai_name);
    env.push_back("NOVA_OWNER=" + caller.owner);
    for (const char* k : {"NOVA_BUS_REDIS", "NOVA_BUS_USER", "NOVA_SPRINT_ADDR", "NOVA_CONFIG_DB", "TMPDIR"}) {
        const std::string v = find_env_val(inherited, k);
        if (!v.empty()) env.push_back(std::string(k) + "=" + v);
    }
    return env;
}

std::string resolve_nova_bin_dir(const BrokerDirectory& dir, const std::vector<std::string>& inherited,
                                 const std::string& program = {}) {
    if (dir.nova_program_dir && !program.empty()) {
        if (std::string found = dir.nova_program_dir(program); !found.empty()) return found;
    }
    if (!dir.nova_bin_dir.empty()) return dir.nova_bin_dir;
    std::string home = find_env_val(inherited, "HOME");
    if (home.empty()) {
#if defined(_WIN32)
        char* val = nullptr; std::size_t len = 0;
        if (_dupenv_s(&val, &len, "USERPROFILE") == 0 && val != nullptr) { home = val; std::free(val); }
#else
        if (const char* h = std::getenv("HOME")) home = h;
#endif
    }
    return (!home.empty() && !has_ctrl_or_nul(home)) ? (home + "/.local/bin") : std::string("/usr/local/bin");
}

void split_ws_words(std::string_view s, std::vector<std::string>& out) {
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        if (i >= s.size()) break;
        std::size_t j = i;
        while (j < s.size() && s[j] != ' ' && s[j] != '\t') ++j;
        out.emplace_back(s.substr(i, j - i));
        i = j;
    }
}

bool validate_gh_config_dir(const std::string& dir, std::string& why) {
    why.clear();
    if (dir.empty()) {
        why = "SEC-02 REFUSED: github_config_dir must be configured (never falls back to /tmp)";
        return false;
    }
    std::error_code ec;
#if !defined(_WIN32)
    struct stat st{};
    if (::lstat(dir.c_str(), &st) != 0) {
        why = "SEC-02 REFUSED: github_config_dir does not exist or cannot be inspected";
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        why = "SEC-02 REFUSED: github_config_dir must be a real directory (not a symlink)";
        return false;
    }
    if (st.st_uid != ::geteuid()) {
        why = "SEC-02 REFUSED: github_config_dir must be owned by the current user";
        return false;
    }
    if ((st.st_mode & 0077) != 0) {
        why = "SEC-02 REFUSED: github_config_dir must have mode 0700 (no group/other permissions)";
        return false;
    }
#else
    const auto st = std::filesystem::symlink_status(dir, ec);
    if (ec || !std::filesystem::is_directory(st) || std::filesystem::is_symlink(st)) {
        why = "SEC-02 REFUSED: github_config_dir must be a real directory (not a symlink)";
        return false;
    }
#endif
    const std::filesystem::path base(dir);
    const std::filesystem::path aliases_path = base / "aliases.yml";
    const auto ast = std::filesystem::symlink_status(aliases_path, ec);
    if (!ec && std::filesystem::exists(ast)) {
        if (std::filesystem::is_symlink(ast) || !std::filesystem::is_regular_file(ast)) {
            why = "SEC-02 REFUSED: github_config_dir/aliases.yml is not a safe regular file";
            return false;
        }
        std::ifstream in(aliases_path);
        if (!in.is_open()) {
            why = "SEC-02 REFUSED: failed to read github_config_dir/aliases.yml";
            return false;
        }
        std::string line;
        while (std::getline(in, line)) {
            std::size_t a = 0;
            while (a < line.size() && std::isspace(static_cast<unsigned char>(line[a]))) ++a;
            std::size_t b = line.size();
            while (b > a && std::isspace(static_cast<unsigned char>(line[b - 1]))) --b;
            const std::string_view sv(line.data() + a, b - a);
            if (sv.empty() || sv[0] == '#' || sv == "---" || sv == "..." || sv == "{}") continue;
            why = "SEC-02 REFUSED: github_config_dir/aliases.yml must not contain gh aliases";
            return false;
        }
    }
    for (const std::filesystem::path& ext_dir : {base / "extensions", base / "gh" / "extensions"}) {
        const auto est = std::filesystem::symlink_status(ext_dir, ec);
        if (ec || !std::filesystem::exists(est)) continue;
        if (std::filesystem::is_symlink(est) || !std::filesystem::is_directory(est)) {
            why = "SEC-02 REFUSED: github_config_dir extensions path must not exist as a symlink or non-directory";
            return false;
        }
        std::filesystem::directory_iterator it(ext_dir, ec);
        if (ec || it != std::filesystem::directory_iterator()) {
            why = "SEC-02 REFUSED: github_config_dir must not contain gh extensions";
            return false;
        }
    }
    return true;
}

bool has_any_spoof_word(const std::vector<std::string>& words) {
    for (const std::string& w : words) {
        if (is_spoof_cli_flag(w)) return true;
    }
    return false;
}

// v1 tools/nova/args.go readOnlyFleet: plays; show [<play|file>]; check [--runners https://...];
// rented [--json]; help [<topic>]. Every other verb, play, or argument requires admin or fleet.run.
bool read_only_fleet(std::string_view verb, const std::vector<std::string>& args) {
    auto plain = [](std::string_view v) { return !v.empty() && v.front() != '-'; };
    const std::size_t n = args.size();
    if (verb == "plays") return n == 0;
    if (verb == "show" || verb == "help") return n == 0 || (n == 1 && plain(args[0]));
    if (verb == "check") {
        return n == 0 || (n == 2 && args[0] == "--runners" && args[1].rfind("https://", 0) == 0);
    }
    if (verb == "rented") return n == 0 || (n == 1 && args[0] == "--json");
    return false;
}

// A host pattern or tag list for ansible-playbook's -l, -t and --skip-tags (v1 81548e214 playSelector):
// words, commas, globs and pattern operators; never "@" (a file ansible reads) or a shell/Jinja template.
bool is_valid_play_selector(std::string_view s) noexcept {
    if (s.empty() || s.size() > 256u) return false;
    const unsigned char first = static_cast<unsigned char>(s.front());
    if (!std::isalnum(first)) return false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (std::isalnum(c) || c == '.' || c == '_' || c == ',' || c == ':' ||
            c == '*' || c == '!' || c == '&' || c == '-') {
            continue;
        }
        return false;
    }
    return true;
}

std::string quote_fleet_arg(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// Why a play's arguments are beyond what the fleet.run capability runs, or "" when within it (v1 81548e214
// grantedPlayShape). fleet.run runs the fleet's own plays on the fleet's own hosts; it never runs up or commit-guard,
// never names an inventory script, -e var, connection, module path or vault file, and after -- allows only host/tag
// selectors and listing/verbosity flags.
std::string granted_play_shape(std::string_view verb, const std::vector<std::string>& args) {
    if (verb == "up" || verb == "commit-guard") return std::string(verb);
    if (verb == "plays" || verb == "show" || verb == "check" || verb == "rented" || verb == "help") {
        return std::string(verb);
    }
    std::size_t i = 0;
    while (i < args.size() && args[i] != "--") {
        if (args[i] != "--check" && args[i] != "--diff") {
            return "the argument " + quote_fleet_arg(args[i]);
        }
        ++i;
    }
    if (i >= args.size()) return {};
    for (++i; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "--check" || a == "--diff" || a == "--list-hosts" || a == "--list-tasks" ||
            a == "-v" || a == "-vv" || a == "-vvv" || a == "-vvvv") {
            continue;
        }
        if (a == "-l" || a == "--limit" || a == "-t" || a == "--tags" || a == "--skip-tags") {
            if (i + 1 >= args.size() || !is_valid_play_selector(args[i + 1])) {
                return "the argument " + quote_fleet_arg(a) + " without a plain host pattern or tag list";
            }
            ++i;
            continue;
        }
        const std::size_t eq = a.find('=');
        if (eq != std::string::npos) {
            const std::string_view name = std::string_view(a).substr(0, eq);
            const std::string_view value = std::string_view(a).substr(eq + 1);
            if ((name == "--limit" || name == "--tags" || name == "--skip-tags") && is_valid_play_selector(value)) {
                continue;
            }
        }
        return "the ansible-playbook argument " + quote_fleet_arg(a);
    }
    return {};
}

// A secret's name is a variable of the play's environment: one that ansible, ssh, git, python or the loader reads would
// choose what the run does.
bool play_reads_name(std::string_view name) noexcept {
    for (std::string_view p : {"ANSIBLE_", "SSH_", "GIT_", "PYTHON", "LD_", "DYLD_", "NOVA_"}) {
        if (name.rfind(p, 0) == 0) return true;
    }
    return name == "PATH" || name == "HOME" || name == "SHELL" || name == "TMPDIR";
}

}  // namespace

// v1.0.80 tools/nova/record.go readsRecord: rented, up and every play read the fleet's record and get the registry's
// password; the verbs that read only what nova-fleet carries do not.
bool fleet_reads_record(std::string_view verb) noexcept {
    for (std::string_view v : {"plays", "show", "help", "commit-guard", "check"}) {
        if (verb == v) return false;
    }
    return true;
}

bool is_spoof_cli_flag(std::string_view arg) noexcept {
    std::size_t dash_count = 0;
    while (dash_count < arg.size() && arg[dash_count] == '-') {
        ++dash_count;
    }
    if (dash_count == 0 || dash_count >= arg.size()) return false;
    std::string_view rest = arg.substr(dash_count);
    const std::size_t eq = rest.find('=');
    if (eq != std::string_view::npos) rest = rest.substr(0, eq);
    if (rest.empty() || rest.size() > 8) return false;
    char low[8]{};
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(rest[i]);
        low[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    }
    const std::string_view stem(low, rest.size());
    return stem == "as" || stem == "actor" || stem == "ai" || stem == "from" || stem == "caller";
}

CommandOutput HostProcessRunner::run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) {
    CommandOutput out;
    if (spec.program.empty()) { out.spawn_error = "empty program path"; return out; }
    core::platform::Handle in_a, in_b, out_a, out_b, err_a, err_b;
    if (const auto s = core::platform::local_pair(in_a, in_b); !s.ok()) { out.spawn_error = s.what; return out; }
    if (const auto s = core::platform::local_pair(out_a, out_b); !s.ok()) { out.spawn_error = s.what; return out; }
    if (const auto s = core::platform::local_pair(err_a, err_b); !s.ok()) { out.spawn_error = s.what; return out; }

    core::platform::SpawnOptions opts;
    opts.argv = spec.argv;
    if (opts.argv.empty()) opts.argv.push_back(spec.program);
    else opts.argv[0] = spec.program;
    opts.inherit_environment = false;
    opts.environment = spec.env;
    opts.directory = spec.cwd;
    opts.handles = {{0, in_b.get()}, {1, out_b.get()}, {2, err_b.get()}};

    core::platform::Process proc;
    const core::platform::Status sp = core::platform::Process::spawn(opts, proc);
    // The child has its own copy now: this one, which can hold handed secrets, is wiped.
    for (std::string& e : opts.environment) wipe_secret(e);
    in_b.reset(); out_b.reset(); err_b.reset();
    if (!sp.ok()) { out.spawn_error = sp.what; return out; }

    if (!stdin_data.empty()) (void)core::platform::write_all(in_a, stdin_data.data(), stdin_data.size());
    in_a.reset();

    constexpr std::size_t kMaxCapture = kHostRunnerMaxCapture;
    auto read_chunk = [&out](const core::platform::Handle& h, std::string& dst, std::size_t cap, bool& open_f) {
        if (!open_f) return;
        char buf[4096]; std::size_t got = 0;
        const auto rs = core::platform::read_some(h, buf, std::min<std::size_t>(sizeof buf, cap), got);
        if (!rs.ok() || got == 0) { open_f = false; return; }
        const std::size_t keep = dst.size() < kMaxCapture ? std::min<std::size_t>(got, kMaxCapture - dst.size()) : 0;
        dst.append(buf, keep);
        if (keep < got) out.truncated = true;
    };
    const bool has_deadline = (timeout_seconds > 0);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(has_deadline ? timeout_seconds : 0);
    core::platform::ExitStatus es{};
    bool ended = false, out_open = true, err_open = true;
    while (!ended) {
#if defined(_WIN32)
        bool prog = false;
        for (int idx = 0; idx < 2; ++idx) {
            const auto& h = (idx == 0) ? out_a : err_a;
            bool& op = (idx == 0) ? out_open : err_open;
            if (!op) continue;
            DWORD avail = 0;
            if (!PeekNamedPipe(reinterpret_cast<HANDLE>(h.get()), nullptr, 0, nullptr, &avail, nullptr)) op = false;
            else if (avail > 0) { read_chunk(h, idx == 0 ? out.stdout_text : out.stderr_text, avail, op); prog = true; }
        }
#else
        struct pollfd pfds[2] = {{out_open ? static_cast<int>(out_a.get()) : -1, POLLIN, 0},
                                 {err_open ? static_cast<int>(err_a.get()) : -1, POLLIN, 0}};
        if (out_open || err_open) (void)::poll(pfds, 2, 10);
        if (out_open && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) read_chunk(out_a, out.stdout_text, 4096, out_open);
        if (err_open && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) read_chunk(err_a, out.stderr_text, 4096, err_open);
#endif
        if (const auto ps = proc.poll(ended, es); !ps.ok() || ended) break;
        if (has_deadline && std::chrono::steady_clock::now() >= deadline) {
            out.timed_out = true; (void)proc.kill_group(); (void)proc.wait(es); break;
        }
#if defined(_WIN32)
        if (!prog) ::Sleep(5);
#endif
    }
    while (out_open) read_chunk(out_a, out.stdout_text, 4096, out_open);
    while (err_open) read_chunk(err_a, out.stderr_text, 4096, err_open);
    out.exit_code = out.timed_out ? -1 : (es.signaled ? (128 + es.code) : es.code);
    return out;
}

namespace {

const std::set<std::string>& cached_host_ssh_key_algorithms() {
    static std::once_flag once;
    static std::set<std::string> supported;
    std::call_once(once, []() {
        CommandSpec q;
        q.program = "/usr/bin/ssh";
        q.argv = {"/usr/bin/ssh", "-Q", "key"};
        q.env = {"PATH=/usr/local/bin:/usr/bin:/bin", "HOME=/nonexistent", "LANG=C.UTF-8"};
        HostProcessRunner probe;
        const CommandOutput out = probe.run(q, 5, {});
        if (out.spawn_error.empty() && out.exit_code == 0) {
            std::size_t pos = 0;
            while (pos < out.stdout_text.size()) {
                std::size_t nl = out.stdout_text.find('\n', pos);
                std::size_t end = (nl == std::string::npos) ? out.stdout_text.size() : nl;
                while (end > pos && (out.stdout_text[end - 1] == '\r' || out.stdout_text[end - 1] == ' ')) --end;
                if (end > pos) supported.emplace(out.stdout_text.substr(pos, end - pos));
                if (nl == std::string::npos) break;
                pos = nl + 1;
            }
        }
    });
    return supported;
}

}  // namespace

// The caller's conversation as a number; 0 for none.
static std::uint64_t session_number(const CallerContext& caller) {
    std::uint64_t id = 0;
    const char* const end = caller.session_id.data() + caller.session_id.size();
    const auto read = std::from_chars(caller.session_id.data(), end, id);
    return read.ec == std::errc{} && read.ptr == end ? id : 0;
}

bool OwnedWorkLedger::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                              const std::string& how_to_stop, std::string& out_id, std::string& why,
                              std::uint64_t session, const std::pair<std::string, std::string>* ssh_job) {
    out_id.clear();
    why.clear();
    if (ai_name.empty()) { why = "empty caller ai"; return false; }
    const auto one_line = [](const std::string& s, std::size_t bytes) {  // v1 src/sync/ledger.cpp oneLine
        return s.size() <= bytes && !has_ctrl_or_nul(s) && s.find_first_not_of(' ') != std::string::npos;
    };
    if (!one_line(what, 200)) { why = "Say what you own in what: one line of at most 200 bytes."; return false; }  // v1 hub.cpp:6379
    if (!valid_until(until)) {
        why = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
        return false;
    }
    if (!how_to_stop.empty() && !one_line(how_to_stop, 400)) {  // v1 src/sync/hub.cpp:6383
        why = "Give how_to_stop as one line of at most 400 bytes.";
        return false;
    }
    constexpr std::size_t kMaxOwnedPerAi = 32;  // v1.0.80's (src/sync/ledger.h kMaxOwnedPerAI), and its words
    // nexus's own notes of nexus_ssh jobs still running are counted apart, so that jobs nobody waited for never keep an AI
    // from declaring its work: past the same number the oldest of them goes.
    const auto job_note = [](const std::string& w, const std::string& stop) {
        return w.rfind("nexus_ssh job ", 0) == 0 && stop.rfind("nexus_ssh action wait", 0) == 0;
    };
    const bool job = job_note(what, how_to_stop);
    std::size_t held = 0;
    std::string oldest_job;
    for (const OwnedWorkItem& item : list(ai_name)) {
        if (job_note(item.what, item.how_to_stop) != job) continue;
        ++held;
        if (job && oldest_job.empty()) oldest_job = item.id;
    }
    const bool jobs_full = job && held >= kMaxOwnedPerAi;
    if (jobs_full) held = kMaxOwnedPerAi - 1;  // the oldest goes once the new one is kept (below)
    if (held >= kMaxOwnedPerAi) {
        why = "You hold " + std::to_string(held) + " declarations, the most there may be; release one first (nexus_own "
              "list shows them).";
        return false;
    }
    if (host_ != nullptr) {
        if (!(ssh_job != nullptr
                  ? host_->declare_ssh_job(ai_name, what, how_to_stop, ssh_job->first, ssh_job->second, out_id, why, session)
                  : host_->declare(ai_name, what, until, how_to_stop, out_id, why, session))) return false;
    } else {
        std::lock_guard<std::mutex> lock(mu_);
        out_id = "own-" + std::to_string(++next_id_);
        items_.push_back(OwnedWorkItem{out_id, ai_name, what, until, how_to_stop});
    }
    std::string unsaid;
    if (jobs_full) (void)release(ai_name, oldest_job, unsaid);
    return true;
}

bool OwnedWorkLedger::release(const std::string& ai_name, const std::string& id, std::string& why) {
    why.clear();
    if (id.rfind("own-", 0) != 0) { why = "Name what to release by the id nexus_own list shows: own-<n>, or ended-work-<n>."; return false; }
    if (host_ != nullptr) return host_->release(ai_name, id, why);
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->id == id) {
            if (it->ai_name != ai_name) { why = "REFUSED: work item " + id + " is owned by another AI"; return false; }
            items_.erase(it);
            return true;
        }
    }
    why = "unknown work item " + id;
    return false;
}

std::vector<OwnedWorkItem> OwnedWorkLedger::list(const std::string& ai_name) const {
    if (host_ != nullptr) return host_->list(ai_name);
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<OwnedWorkItem> out;
    for (const auto& item : items_) if (item.ai_name == ai_name) out.push_back(item);
    return out;
}

void OwnedWorkLedger::link_ssh_job(const std::string& ai_name, const std::string& host, const std::string& job_id,
                                   const std::string& own_id) {
    std::lock_guard<std::mutex> lock(mu_);
    ssh_jobs_[ssh_job_key(ai_name, host, job_id)] = own_id;
}

bool OwnedWorkLedger::take_ssh_job_own_id(const std::string& ai_name, const std::string& host, const std::string& job_id,
                                          std::string& out_own_id) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = ssh_jobs_.find(ssh_job_key(ai_name, host, job_id));
    if (it == ssh_jobs_.end()) return false;
    out_own_id = it->second;
    ssh_jobs_.erase(it);
    return true;
}

std::vector<std::string> owned_lines(const std::vector<OwnedWorkItem>& items) {
    std::vector<std::string> out;
    for (const OwnedWorkItem& i : items) out.push_back(owned_line(i.id, i.what, i.declared, i.until, i.past_until, i.how_to_stop));
    return out;
}

BrokerInfraResult handle_own(const CallerContext& caller, const JsonValue& args, OwnedWorkLedger& ledger) {
    static const std::set<std::string_view> allowed = {"action", "id", "what", "until", "how_to_stop"};
    static const std::set<std::string_view> spoof = {"ai", "owner", "as"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return make_refusal("", "", "own", caller.access_domain(), {}, why);
    std::string action;
    if (!args.get_string("action", action)) return make_refusal("", "", "own", caller.access_domain(), {}, "nexus_own: action is required");
    if (action == "declare") {
        std::string what, until, how, id;
        args.get_string("what", what);
        args.get_string("until", until);
        args.get_string("how_to_stop", how);
        if (!ledger.declare(caller.ai_name, what, until, how, id, why, session_number(caller))) {
            return make_refusal(action, "", "own.declare", caller.access_domain(), {}, why);
        }
        std::string at;  // the time it ends, as the ledger keeps it
        for (const OwnedWorkItem& item : ledger.list(caller.ai_name)) {
            if (item.id == id) at = item.until;
        }
        // v1 src/sync/hub.cpp:6410-6412.
        return make_ok(action, id, "own.declare", caller.access_domain(), {},
                       "Declared " + id + ": " + what + ". It stays on your ledger, across restarts, until you release it "
                       "(nexus_own release " + id + ")" +
                           (at.empty() ? std::string() : "; at " + at + " your next turn asks you about it") + ".");
    }
    if (action == "release") {
        std::string id;
        args.get_string("id", id);
        std::string what;
        for (const OwnedWorkItem& item : ledger.list(caller.ai_name)) {
            if (item.id == id) what = item.what;
        }
        if (!ledger.release(caller.ai_name, id, why)) return make_refusal(action, id, "own.release", caller.access_domain(), {}, why);
        return make_ok(action, id, "own.release", caller.access_domain(), {}, "Released " + id + ": " + what + ".");
    }
    if (action == "list") {
        const auto items = ledger.list(caller.ai_name);
        std::string txt = "In flight for " + caller.ai_name + (items.empty() ? ": (none)" : ":\n");
        for (const auto& it : items) {
            txt += "- " + it.id + ": " + it.what;
            if (!it.until.empty()) txt += " (until " + it.until + (it.past_until ? ", past)" : ")");
            if (!it.how_to_stop.empty()) txt += " [stop: " + it.how_to_stop + "]";
            txt += "\n";
        }
        return make_ok(action, "", "own.list", caller.access_domain(), {}, std::move(txt));
    }
    return make_refusal(action, "", "own", caller.access_domain(), {}, "nexus_own: unknown action '" + action + "'");
}

#if !defined(_WIN32)
struct ScpStage {
    std::string dir;
    std::string file;
    SshCopyLocalTarget target;
    ~ScpStage() {
        if (!file.empty()) ::unlink(file.c_str());
        if (!dir.empty()) ::rmdir(dir.c_str());
    }
};

bool create_scp_stage(ScpStage& stage, std::string& err) {
    std::string tmpl = "/tmp/nexus-scp-stage-XXXXXX";
    char* created = ::mkdtemp(tmpl.data());
    if (created == nullptr) {
        err = "SSH REFUSED: failed to create private scp staging directory";
        return false;
    }
    stage.dir = created;
    if (::chmod(stage.dir.c_str(), 0700) != 0) {
        err = "SSH REFUSED: failed to lock down private scp staging directory";
        return false;
    }
    stage.file = stage.dir + "/payload";
    return true;
}

#else
std::wstring win_u8_to_w(const std::string& u8) {
    if (u8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), static_cast<int>(u8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), static_cast<int>(u8.size()), w.data(), n);
    return w;
}

std::string win_w_to_u8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string u8(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), u8.data(), n, nullptr, nullptr);
    return u8;
}

struct ScpStage {
    std::string dir;
    std::string file;
    SshCopyLocalTarget target;
    ~ScpStage() {
        if (!file.empty()) DeleteFileW(win_u8_to_w(file).c_str());
        if (!dir.empty()) RemoveDirectoryW(win_u8_to_w(dir).c_str());
    }
};

bool create_scp_stage(ScpStage& stage, std::string& err) {
    static std::atomic<std::uint64_t> seq{1};
    wchar_t tmp[MAX_PATH + 1];
    const DWORD tlen = GetTempPathW(MAX_PATH, tmp);
    if (tlen == 0 || tlen >= MAX_PATH) {
        err = "SSH REFUSED: failed to locate temp directory for scp staging";
        return false;
    }
    const std::string base = win_w_to_u8(std::wstring(tmp, tlen));
    const DWORD pid = GetCurrentProcessId();
    for (int attempt = 0; attempt < 32; ++attempt) {
        const std::uint64_t id = seq.fetch_add(1, std::memory_order_relaxed);
        const std::string cand = base + "nexus-scp-stage-" + std::to_string(pid) + "-" + std::to_string(id);
        if (CreateDirectoryW(win_u8_to_w(cand).c_str(), nullptr)) {
            stage.dir = cand;
            stage.file = cand + "\\payload";
            return true;
        }
    }
    err = "SSH REFUSED: failed to create private scp staging directory";
    return false;
}

#endif

namespace {

// The seconds a call asked for: `fallback` when it names none, else a whole number from `lowest` up, of any size
// (v1.0.80 served.seconds). False with the words the AI can act on for anything else.
bool call_seconds(const JsonValue& args, std::int64_t fallback, std::int64_t lowest, std::int64_t& out,
                  std::string& why) {
    out = fallback;
    const JsonValue* tv = args.find("timeoutSeconds");
    if (tv == nullptr || tv->is_null()) return true;
    if (!tv->is_int() || tv->int_val < lowest) {
        why = "timeoutSeconds is a whole number of seconds, " + std::to_string(lowest) +
              " or more (any length you want; there is no upper limit).";
        return false;
    }
    out = tv->int_val;
    return true;
}

// A deadline a clock can hold, in ms: `seconds` (plus `slack`), or FOREVER's when it is longer (v1 served.deadline).
std::uint64_t deadline_ms(std::int64_t seconds, std::int64_t slack) {
    const std::int64_t s = std::min<std::int64_t>(std::max<std::int64_t>(seconds, 0), kBrokerForeverSeconds);
    return static_cast<std::uint64_t>(s + slack) * 1000ULL;
}

BrokerRunPlan refused_plan(BrokerInfraResult r) {
    BrokerRunPlan p;
    p.ready = false;
    p.refusal = std::move(r);
    return p;
}

// A run's own job id (v1 new_job: secrets.token_hex(8)); empty when the system gives no random bytes.
std::string new_ssh_job_id() {
    std::array<std::uint8_t, 8> bytes{};
    if (!core::platform::random_bytes(bytes.data(), bytes.size()).ok()) return {};
    return ssh_job::job_id_from_bytes(bytes);
}

// What the synchronous ProcessRunner takes: whole seconds, at most INT_MAX.
int sync_seconds(std::uint64_t timeout_ms) {
    const std::uint64_t s = (timeout_ms + 999ULL) / 1000ULL;
    return s > 2147483647ULL ? 2147483647 : static_cast<int>(s);
}

std::string joined_output(const CommandOutput& out) {
    std::string body = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!body.empty() && body.back() != '\n') body.push_back('\n');
        body += out.stderr_text;
    }
    return body;
}

}  // namespace

std::string broker_timed_out_words(const std::string& what, std::int64_t seconds) {
    return "Timed out after " + std::to_string(seconds) + " s (the limit), killed: " + what +
           " was stopped when its timeoutSeconds ran out. Run it again with a higher timeoutSeconds (any length; "
           "there is no upper limit).";
}

std::string resolve_github_program(const BrokerDirectory& dir) {
    if (!dir.github_program.empty()) return dir.github_program;
#if !defined(_WIN32)
    for (const char* cand : {"/opt/homebrew/bin/gh", "/usr/local/bin/gh", "/usr/bin/gh"}) {
        struct stat st{};
        if (::stat(cand, &st) == 0 && S_ISREG(st.st_mode)) return cand;
    }
#endif
    return "/usr/bin/gh";
}

std::string copy_remote_folder(const std::string& remote) {
    // v1 remote_folder: the folder a copy_to's remote path puts the file in, a leading ~/ dropped; none for "", ".",
    // "/" and "~".
    std::string folder;
    if (!remote.empty() && remote.back() == '/') {
        folder = remote;
        while (!folder.empty() && folder.back() == '/') folder.pop_back();
    } else {
        const std::size_t slash = remote.rfind('/');
        if (slash != std::string::npos) {
            folder = remote.substr(0, slash);
            // posixpath.dirname keeps a run of leading slashes whole and strips trailing ones from the head.
            const bool all_slash = folder.find_first_not_of('/') == std::string::npos;
            if (!all_slash) while (!folder.empty() && folder.back() == '/') folder.pop_back();
            if (folder.empty()) folder = "/";
        }
    }
    if (folder.rfind("~/", 0) == 0) folder = folder.substr(2);
    if (folder.empty() || folder == "." || folder == "/" || folder == "~") return {};
    return folder;
}

CommandSpec copy_to_making_folder(CommandSpec scp, const std::vector<std::string>& mkdir_argv) {
    auto quoted = [](const std::vector<std::string>& argv) {
        std::string out;
        for (const std::string& a : argv) {
            if (!out.empty()) out.push_back(' ');
            out += ssh_job::shell_quote(a);
        }
        return out;
    };
    const std::string copy = quoted(scp.argv);
    const std::string script =
        "out=$(" + copy + " 2>&1); rc=$?\n"
        "if [ \"$rc\" -ne 0 ]; then case $out in *'No such file or directory'*)\n"
        "  made=$(" + quoted(mkdir_argv) + " 2>&1 </dev/null) || { printf '%s\\n%s' " + kCopyFolderFailed +
        " \"$made\"; exit 1; }\n"
        "  out=$(" + copy + " 2>&1); rc=$? ;;\nesac; fi\n"
        "[ -z \"$out\" ] || printf '%s\\n' \"$out\"; exit \"$rc\"\n";
    CommandSpec out;
    out.program = "/bin/sh";
    out.argv = {out.program, "-c", script, "nexus-ssh-copy"};
    out.env = std::move(scp.env);
    out.cwd = std::move(scp.cwd);
    return out;
}

CommandSpec with_broker_key(CommandSpec inner) {
    CommandSpec out;
    out.program = "/bin/sh";
    out.argv = {out.program, "-c", kBrokerKeyScript, "nexus-ssh-key", kBrokerKeyFileToken};
    out.argv.insert(out.argv.end(), inner.argv.begin(), inner.argv.end());
    out.env = std::move(inner.env);
    out.cwd = std::move(inner.cwd);
    return out;
}

bool valid_ai_login_name(std::string_view ai) {
    // v1 policy/ai_login.py AI_LOGIN_NAME: [a-z][a-z0-9-]{0,62}. The broker puts it in a key's file name.
    if (ai.empty() || ai.size() > 63 || ai.front() < 'a' || ai.front() > 'z') return false;
    for (const char c : ai) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

BrokerRunPlan plan_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                       const BrokerDirectory& dir, const std::vector<std::string>& inherited_env,
                       const std::set<std::string>& supported_key_types, bool copy_in_scratch) {
    static const std::set<std::string_view> allowed = {"action", "host", "command", "job", "timeoutSeconds", "path", "remote"};
    static const std::set<std::string_view> spoof = {"ai", "user", "login", "key", "identity", "identity_file",
                                                     "ssh_auth_sock", "as", "from"};
    // action login: the caller's own forced-command deploy logins, a separate path (app/broker/ssh_login.h).
    if (const JsonValue* av = args.is_object() ? args.find("action") : nullptr; av && av->is_string() &&
                                                                                av->string_val == "login") {
        return plan_ssh_login(caller, args, policy, dir);
    }
    if (args.is_object() && args.find("login") != nullptr) {
        return refused_plan(make_refusal(
            "", "", "ssh", caller.access_domain(), {},
            "login is for action login only: run, wait, copy_to and copy_from reach fleet machines."));
    }
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return refused_plan(make_refusal("", "", "ssh", caller.access_domain(), {}, why));
    std::string action, host, command, job, path, remote;
    if (!args.get_string("action", action) || !args.get_string("host", host)) {
        return refused_plan(make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: action and host are required"));
    }
    args.get_string("command", command);
    args.get_string("job", job);
    args.get_string("path", path);
    args.get_string("remote", remote);
    const bool is_scp = (action == "copy_to" || action == "copy_from");
    // v1.0.80: run and wait wait timeoutSeconds (0 only looks) and give ssh JOB_SLACK more; a copy is stopped when
    // its timeoutSeconds (1 or more) runs out. No ceiling either way.
    std::int64_t seconds = 0;
    if (!call_seconds(args, is_scp ? kSshCopyDefaultSeconds : kSshJobDefaultSeconds, is_scp ? 1 : 0, seconds, why)) {
        return refused_plan(make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: " + why));
    }
    if (has_nul(host) || has_nul(command) || has_nul(job) || has_nul(path) || has_nul(remote)) {
        return refused_plan(make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: NUL byte rejected"));
    }
    if (!valid_ssh_name(host)) return refused_plan(make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: invalid fleet host name"));
    auto stage = std::make_shared<ScpStage>();
    if (action == "run") {
        // v1 job_call: a run's job id is the broker's own (16 hex digits), whatever the arguments say.
        bool blank = true;
        for (const char c : command) blank = blank && std::isspace(static_cast<unsigned char>(c));
        if (blank) return refused_plan(make_refusal(action, host, "ssh.run", caller.access_domain(), {}, "Give the command to run."));
        job = dir.ssh_job_id ? dir.ssh_job_id() : new_ssh_job_id();
        if (!ssh_job::valid_job_id(job)) return refused_plan(make_refusal(action, host, "ssh.run", caller.access_domain(), {}, "The run has no job id."));
    } else if (action == "wait") {
        if (!ssh_job::valid_job_id(job)) return refused_plan(make_refusal(action, host, "ssh.wait", caller.access_domain(), {}, "Give the job id a run returned (16 hex digits)."));
    } else if (is_scp) {
        if (path.empty() || remote.empty() || remote.front() == '-' || remote.find('\n') != std::string::npos || has_path_part(path, ".git") || has_path_part(path, "..")) {
            return refused_plan(make_refusal(action, host, "ssh." + action, caller.access_domain(), {}, "nexus_ssh: valid local path and remote path required (outside .git)"));
        }
        if (!validate_ssh_copy_local_path(path, action == "copy_to", ssh_copy_roots_for(dir, caller), stage->target, why,
                                          ssh_copy_fence_for(dir, caller), action == "copy_from" ? remote : "")) {
            return refused_plan(make_refusal(action, host, "ssh." + action, caller.access_domain(), {}, why));
        }
        path = stage->target.resolved;
    } else {
        return refused_plan(make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: action must be run, wait, copy_to, or copy_from"));
    }

    PolicyQuery pq{caller, "nexus_ssh", action, host, action == "copy_to" || action == "run", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, dec.reason));

    const SshHostEntry* found = find_ssh_host(dir.ssh_hosts, host);
    if (found == nullptr) return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, not_a_fleet_machine_words(host)));
    const SshHostEntry& entry = *found;
    // v1 _pq_options_for: a non-admin AI has no shell login on some machines (the server policy's lists).
    if (!(caller.is_admin && !caller.is_child) && dir.ssh_login_refusal) {
        const std::string name = entry.host.empty() ? host : entry.host;
        const auto os = dir.ssh_host_os.find(name);
        const std::string no_login = dir.ssh_login_refusal(name, os == dir.ssh_host_os.end() ? std::string() : os->second);
        if (!no_login.empty()) return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, no_login));
    }
    const std::string login = entry.user_override.empty() ? caller.ai_name : entry.user_override;
    std::string path_err;
    if (!validate_broker_private_path(dir.known_hosts_path, "known_hosts_path", path_err)) {
        return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "SSH REFUSED: " + path_err));
    }
    if (!validate_broker_private_path(dir.broker_agent_socket, "broker_agent_socket", path_err)) {
        return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "SSH REFUSED: " + path_err));
    }
    const std::string& known_hosts = dir.known_hosts_path;
    const std::string& agent_sock = dir.broker_agent_socket;
    // Part 5: the broker's run gives ssh the caller's v1 login key as an inherited key file (kBrokerKeyFileToken).
    const bool with_key = copy_in_scratch && !dir.ai_login_key_dir.empty();
    if (with_key && !valid_ai_login_name(caller.ai_name)) {
        return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "The AI name is not a login name."));
    }

    BrokerRunPlan plan;
    plan.tool = "nexus_ssh";
    CommandSpec& spec = plan.spec;
    spec.program = is_scp ? "/usr/bin/scp" : "/usr/bin/ssh";
    spec.argv.push_back(spec.program);
    if (is_scp) spec.argv.emplace_back("-q");
    const std::string host_keys = select_ssh_key_algorithms(kPqSshHostKeys, supported_key_types);
    const std::vector<std::pair<const char*, std::string>> opts = {
        {"IdentitiesOnly=", "yes"}, {"IdentityFile=", with_key ? std::string(kBrokerKeyFileToken) : std::string("none")},
        {"IdentityAgent=", with_key ? std::string("none") : agent_sock}, {"BatchMode=", "yes"},
        {"ConnectTimeout=", "15"},  // v1's SSH_OPTIONS: a machine that is down says so in seconds
        {"StrictHostKeyChecking=", "yes"}, {"UserKnownHostsFile=", known_hosts}, {"GlobalKnownHostsFile=", "/dev/null"},
        {"UpdateHostKeys=", "no"}, {"ClearAllForwardings=", "yes"}, {"ForwardAgent=", "no"},
        {"ForwardX11=", "no"}, {"PermitLocalCommand=", "no"}, {"ControlMaster=", "no"},
        {"ControlPath=", "none"}, {"KexAlgorithms=", kPqSshKex}, {"Ciphers=", kPqSshCiphers},
        {"HostKeyAlgorithms=", host_keys}, {"PubkeyAcceptedAlgorithms=", host_keys}, {"User=", login},
    };
    spec.argv.emplace_back("-F");
    spec.argv.emplace_back("/dev/null");
    for (const auto& kv : opts) {
        spec.argv.emplace_back("-o");
        spec.argv.push_back(std::string(kv.first) + kv.second);
    }
    if (!entry.host_key_alias.empty()) {
        spec.argv.emplace_back("-o");
        spec.argv.push_back("HostKeyAlias=" + entry.host_key_alias);
    }
    spec.argv.emplace_back("--");
    // v1: the record's address (its HostName), else the host as the AI named it.
    const std::string dest = entry.address.empty() ? host : entry.address;
    std::string scp_local_arg = path;
    if (is_scp && copy_in_scratch) {
        // The run's scratch directory is its working directory: scp names the file relative to it.
        scp_local_arg = action == "copy_to"
                            ? std::string(kScratchCopyDir) + "/" +
                                  std::filesystem::path(stage->target.rel).filename().string()
                            : std::string(kScratchCopyFile);
        plan.stage = stage;
        plan.copy_in_scratch = true;
    } else if (is_scp) {
        std::string stage_err;
        if (!create_scp_stage(*stage, stage_err)) {
            return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, stage_err));
        }
        if (action == "copy_to" &&
            !confined_stage_copy_to(stage->target.root, stage->target.rel, stage->file, stage_err)) {
            return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, stage_err));
        }
        scp_local_arg = stage->file;
        plan.stage = stage;
    }
    // v1 job_command: the job script, run by the login shell ssh starts on the machine.
    if (action == "run") { spec.argv.push_back(dest); spec.argv.push_back(ssh_job::job_command("run", job, seconds, command)); }
    else if (action == "wait") { spec.argv.push_back(dest); spec.argv.push_back(ssh_job::job_command("wait", job, seconds)); }
    else if (action == "copy_to") { spec.argv.push_back(scp_local_arg); spec.argv.push_back(dest + ":" + remote); }
    else { spec.argv.push_back(dest + ":" + remote); spec.argv.push_back(scp_local_arg); }

    if (!verify_pq_ssh_argv(spec.argv, why)) return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, why));
    spec.env = clean_ssh_env(inherited_env, agent_sock, dec.key_names);
    if (action == "copy_to" && copy_in_scratch) {
        // v1: a copy_to whose remote folder is not there makes it (mkdir -p over the same ssh) and copies once more.
        const std::string folder = copy_remote_folder(remote);
        if (!folder.empty()) {
            std::vector<std::string> mkdir_argv;
            mkdir_argv.emplace_back("/usr/bin/ssh");
            for (std::size_t i = 1; i + 2 < spec.argv.size(); ++i) {
                if (i == 1 && spec.argv[i] == "-q") continue;
                mkdir_argv.push_back(spec.argv[i]);
            }
            mkdir_argv.push_back(dest);
            mkdir_argv.push_back("mkdir -p -- " + ssh_job::shell_quote(folder));
            if (!verify_pq_ssh_argv(mkdir_argv, why)) return refused_plan(make_refusal(action, host, dec.capability, dec.domain, dec.key_names, why));
            spec = copy_to_making_folder(std::move(spec), mkdir_argv);
            plan.ssh_remote = remote;
        }
    }
    if (with_key) {
        spec = with_broker_key(std::move(spec));
        plan.login_key_root = dir.ai_login_key_dir;
        plan.login_key_name = caller.ai_name + "-pq";
        if (caller.is_admin) plan.login_key_else_root = dir.admin_login_key_dir;
    }

    plan.ready = true;
    plan.timeout_seconds = seconds;
    plan.timeout_ms = deadline_ms(seconds, is_scp ? 0 : kSshJobSlackSeconds);
    plan.action = action;
    plan.target = host;
    plan.capability = dec.capability;
    plan.what = "nexus_ssh " + action;
    plan.ssh_command = command;
    plan.ssh_job = job;
    plan.domain = dec.domain;
    plan.key_names = dec.key_names;
    // The broker's wall: its known_hosts directory read-only, ssh's port out.
    plan.grant_read_dirs = {std::filesystem::path(known_hosts).parent_path().string()};
    plan.grant_net_tcp = {"22"};
    return plan;
}

bool fleet_registry_read_spec(const CallerContext& caller, const BrokerDirectory& dir,
                              const std::vector<std::string>& inherited_env, CommandSpec& spec, int& timeout_seconds,
                              std::string& why, const char* kind) {
    JsonValue args = JsonValue::make_object();
    JsonValue list = JsonValue::make_array();
    for (const char* a : {kind, "list", "--json"}) list.array_val.push_back(JsonValue::make_string(a));
    args.set("args", std::move(list));
    // A read: every AI may make it, so no grant is ever looked up.
    const GrantCheck no_grants = [](const std::string&, const std::string&) { return false; };
    const NovaConfigPlan plan = plan_registry_call(caller, args, no_grants, std::string(), inherited_env);
    if (!plan.ok) {
        why = plan.refusal;
        return false;
    }
    spec = CommandSpec{};
    spec.program = resolve_nova_bin_dir(dir, inherited_env, "nova-config") + "/nova-config";
    spec.argv.push_back(spec.program);
    spec.argv.insert(spec.argv.end(), plan.args.begin(), plan.args.end());
    spec.env = clean_nova_bridge_env(inherited_env, caller);
    spec.env.insert(spec.env.end(), plan.env.begin(), plan.env.end());
    timeout_seconds = plan.timeout_seconds;
    return true;
}

bool stage_copy_into(const BrokerRunPlan& plan, const std::string& scratch_dir, std::string& why,
                     const std::atomic<bool>* cancel) {
    if (!plan.copy_in_scratch || !plan.stage || plan.action != "copy_to") {
        why = "SSH REFUSED: not a copy_to staged in the run's scratch directory";
        return false;
    }
    const std::string folder = scratch_dir + "/" + kScratchCopyDir;
    std::error_code ec;
    if (!std::filesystem::create_directory(folder, ec)) {
        why = "SSH REFUSED: the copy's staging folder could not be made";
        return false;
    }
    return confined_stage_copy_to(plan.stage->target.root, plan.stage->target.rel,
                                  folder + "/" + std::filesystem::path(plan.stage->target.rel).filename().string(), why,
                                  cancel, /*keep_mode=*/true);
}

bool commit_copy_from(const BrokerRunPlan& plan, const std::string& scratch_dir, std::string& why,
                      const std::atomic<bool>* cancel) {
    if (!plan.copy_in_scratch || !plan.stage || plan.action != "copy_from") {
        why = "SSH REFUSED: not a copy_from staged in the run's scratch directory";
        return false;
    }
    return confined_commit_copy_from(scratch_dir + "/" + kScratchCopyFile, plan.stage->target.root,
                                     plan.stage->target.rel, why, cancel);
}

// v1 _record_ssh_ledger: a run the machine may still be running is on the caller's ledger until a wait finds it ended.
std::function<void()> ssh_job_keeper(OwnedWorkLedger& ledger, const CallerContext& caller, const BrokerRunPlan& plan) {
    return [&ledger, ai = caller.ai_name, session = session_number(caller), host = plan.target, job = plan.ssh_job,
            what = ssh_job::job_what(plan.target, plan.ssh_job, plan.ssh_command)] {
        const std::string prefix = "nexus_ssh job " + job + " on " + host;
        for (const OwnedWorkItem& item : ledger.list(ai)) {
            if (item.what == prefix || item.what.rfind(prefix + ":", 0) == 0) return;
        }
        std::string own_id, own_err;
        const std::pair<std::string, std::string> at{host, job};
        if (ledger.declare(ai, what, "", "nexus_ssh action wait, host " + host + ", job " + job, own_id, own_err, session, &at)) {
            ledger.link_ssh_job(ai, host, job, own_id);
        } else {
            std::fprintf(stderr, "nexus-server: %s of %s runs on and is not on its ledger: %s\n", prefix.c_str(), ai.c_str(), own_err.c_str());
        }
    };
}

BrokerInfraResult finish_ssh(const CallerContext& caller, const BrokerRunPlan& plan, const CommandOutput& out,
                             OwnedWorkLedger& ledger) {
    const std::string& action = plan.action;
    const std::string& host = plan.target;
    if (action == "login") return finish_ssh_login(plan, out);
    const auto declare_job = [&] { out.keep_job ? out.keep_job() : ssh_job_keeper(ledger, caller, plan)(); };
    if (out.call_ended) {
        // v1 _call: what waited here is over, and the job on the machine is not. One the person's message ended is not put on
        // the ledger, as in v1: the answer names it. It is when the harness gave the call up as well, since no one reads that.
        std::string text = kProjectShellInterrupted;
        const bool runs = action == "wait" || out.stdout_text.find("nexus-job-started " + plan.ssh_job) != std::string::npos;
        if ((action == "run" && out.interrupted) || action == "wait") {
            text += "\n" + ssh_job::left_running_words(host, plan.ssh_job, runs);
            if (action == "run" && (!out.by_message || out.unread)) declare_job();
        }
        return BrokerInfraResult{true, false, std::move(text), plan.capability, host, action, plan.domain, plan.key_names};
    }
    if (!out.spawn_error.empty()) {
        std::string text = "SSH ERROR: " + out.spawn_error;
        if (out.interrupted && (action == "run" || action == "wait")) {
            text += "\n(remote nexus_ssh job " + plan.ssh_job + " on " + host + " continues running in the background)";
            if (action == "run") declare_job();
        }
        return BrokerInfraResult{false, false, std::move(text), plan.capability, host, action, plan.domain, plan.key_names};
    }
    if (action == "copy_from" && !out.timed_out && out.exit_code == 0 && plan.stage && !plan.copy_in_scratch) {
        std::string commit_err;
        if (!confined_commit_copy_from(plan.stage->file, plan.stage->target.root, plan.stage->target.rel, commit_err)) {
            return make_refusal(action, host, plan.capability, plan.domain, plan.key_names, commit_err);
        }
    }
    if (action == "copy_to" && !out.timed_out && out.exit_code != 0 && !plan.ssh_remote.empty() &&
        out.stdout_text.rfind(std::string(kCopyFolderFailed) + "\n", 0) == 0) {
        std::string said = out.stdout_text.substr(std::string(kCopyFolderFailed).size() + 1);
        while (!said.empty() && std::isspace(static_cast<unsigned char>(said.back()))) said.pop_back();
        while (!said.empty() && std::isspace(static_cast<unsigned char>(said.front()))) said.erase(0, 1);
        return make_refusal(action, host, plan.capability, plan.domain, plan.key_names,
                            "The folder for " + plan.ssh_remote + " does not exist on " + host +
                                " and could not be made: " + (said.empty() ? std::string("mkdir -p failed") : said));
    }
    if (out.timed_out && (action == "copy_to" || action == "copy_from")) {
        return make_refusal(action, host, plan.capability, plan.domain, plan.key_names,
                            broker_timed_out_words(plan.what, plan.timeout_seconds));
    }
    std::string body = joined_output(out);
    if (action == "run" || action == "wait") {
        const ssh_job::JobReply r = ssh_job::job_reply(
            host, plan.ssh_job, plan.timeout_seconds,
            out.timed_out ? std::optional<int>() : std::optional<int>(out.exit_code), body, out.truncated);
        if (action == "run" && (r.said == "running" || (out.unread && !r.completed && r.said != "refused"))) {
            declare_job();
        } else if (action == "wait" && r.completed) {
            std::string own_id, rel_err;
            if (!ledger.take_ssh_job_own_id(caller.ai_name, host, plan.ssh_job, own_id)) {
                const std::string prefix = "nexus_ssh job " + plan.ssh_job + " on " + host;
                for (const OwnedWorkItem& item : ledger.list(caller.ai_name)) {
                    if (item.what == prefix || item.what.rfind(prefix + ":", 0) == 0) {
                        own_id = item.id;
                        break;
                    }
                }
            }
            if (!own_id.empty()) (void)ledger.release(caller.ai_name, own_id, rel_err);
        }
        return BrokerInfraResult{!r.is_error, false, r.text, plan.capability, host, action, plan.domain, plan.key_names};
    }

    cut_as_v1(body, out.truncated);
    std::string text = body + (body.empty() || body.back() == '\n' ? "" : "\n") +
                       "Exit " + std::to_string(out.exit_code);
    if (out.timed_out) {
        text += " (timed out after " + std::to_string(plan.timeout_seconds + kSshJobSlackSeconds) +
                " s, the limit: timeoutSeconds " + std::to_string(plan.timeout_seconds) + " and " +
                std::to_string(kSshJobSlackSeconds) + " s for ssh; any length, there is no upper limit)";
    }
    return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false, std::move(text), plan.capability, host, action,
                             plan.domain, plan.key_names};
}

BrokerInfraResult handle_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                             const BrokerDirectory& dir, ProcessRunner& runner, OwnedWorkLedger& ledger,
                             const std::vector<std::string>& inherited_env) {
    if (const JsonValue* av = args.is_object() ? args.find("action") : nullptr;
        av != nullptr && av->is_string() && av->string_val == "login") {
        return handle_ssh_login(caller, args, policy, dir, runner);
    }
    BrokerRunPlan plan = plan_ssh(caller, args, policy, dir, inherited_env,
                                  dir.supported_ssh_key_algorithms.empty() ? cached_host_ssh_key_algorithms()
                                                                           : dir.supported_ssh_key_algorithms);
    if (!plan.ready) return std::move(plan.refusal);
    const CommandOutput out = runner.run(plan.spec, sync_seconds(plan.timeout_ms), {});
    return finish_ssh(caller, plan, out, ledger);
}

// `gh api search/...`: the one owner most callers may not reach is left out in the query itself, before its words, which
// stands once: in the endpoint (`search/...?...q=`), or in a field.
static bool is_api_search(const std::vector<std::string>& args) {
    return std::any_of(args.begin() + 1, args.end(), [](const std::string& a) {
        const std::size_t at = a.find_first_not_of('/');
        return at != std::string::npos && a.compare(at, 7, "search/") == 0;
    });
}
static bool leave_out_of_api_search(std::string& arg) {
    static const std::string out_of_it = "-user:mas-bandwidth";
    std::string_view path = arg;
    while (!path.empty() && path.front() == '/') path.remove_prefix(1);
    if (path.rfind("search/", 0) == 0) {
        for (std::size_t at = arg.find('?'); at != std::string::npos; at = arg.find('&', at + 1)) {
            if (arg.compare(at + 1, 2, "q=") != 0) continue;
            arg.insert(at + 3, out_of_it + "+");
            return true;
        }
        return false;
    }
    for (const std::string_view field : {"q=", "-fq=", "-f=q=", "--raw-field=q="}) {
        if (arg.rfind(field, 0) == 0) {
            arg.insert(field.size(), out_of_it + " ");
            return true;
        }
    }
    return false;
}

bool read_github_secret_name(const std::string& path, const std::string& ai, std::string& name, std::string& why) {
    std::string text;
    bool present = false;
    if (!read_own_config_file(path, "nexus-config/credentials.json", 64u << 10, text, present, why)) return false;
    if (!present) return true;
    const auto refuse = [&why](const std::string& what) {
        why = "CREDENTIALS REFUSED: nexus-config/credentials.json " + what;
        return false;
    };
    JsonValue doc;
    std::string perr;
    if (!parse_json(text, doc, perr) || !doc.is_object()) return refuse("is not a JSON object");
    const auto under = [](const JsonValue* at, const std::string& key) {
        return at != nullptr && at->is_object() ? at->find(key) : nullptr;
    };
    const JsonValue* login = under(under(under(&doc, "ais"), ai), "github");
    if (login == nullptr) login = under(under(&doc, "default"), "github");
    if (login == nullptr) return true;
    if (!login->is_string()) return refuse("names a \"github\" login that is not text");
    const JsonValue* secret = under(under(under(&doc, "logins"), login->string_val), "secret");
    if (secret == nullptr || !secret->is_string() || secret->string_val.empty()) {
        return refuse("gives \"" + login->string_val + "\" as a GitHub login, and \"logins\" has no \"secret\" for it");
    }
    name = secret->string_val;
    return true;
}

BrokerRunPlan plan_github(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                          const BrokerDirectory& dir, const std::vector<std::string>& inherited_env) {
    static const std::set<std::string_view> allowed = {"args", "timeoutSeconds"};
    static const std::set<std::string_view> spoof = {"ai", "token", "gh_token", "github_token", "as", "credential"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return refused_plan(make_refusal("", "", "github", caller.access_domain(), {}, why));
    const JsonValue* arr = args.find("args");
    if (arr == nullptr || !arr->is_array() || arr->array_val.empty()) {
        return refused_plan(make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: non-empty args array required"));
    }
    std::vector<std::string> gh_args;
    for (const auto& item : arr->array_val) {
        if (!item.is_string() || (gh_args.empty() && item.string_val.empty()) || has_nul(item.string_val)) {
            return refused_plan(make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: every arg must be a string, the first a gh command"));
        }
        gh_args.push_back(item.string_val);
    }
    std::int64_t seconds = 0;
    if (!call_seconds(args, kGithubDefaultSeconds, 1, seconds, why)) {
        return refused_plan(make_refusal(gh_args[0], "", "github", caller.access_domain(), {}, "nexus_github: " + why));
    }

    std::string repo;
    bool writes = false;
    std::vector<std::string> also;
    if (const std::string floor_err = github_security_floor(gh_args, repo, writes, &also); !floor_err.empty()) {
        return refused_plan(make_refusal(gh_args[0], repo, "github." + gh_args[0], caller.access_domain(), {}, floor_err));
    }

    // The one owner most callers may not reach (policy.cpp).
    const auto may = [&](const std::string& target, bool writing) {
        return policy.evaluate(PolicyQuery{caller, "nexus_github", gh_args[0], target, writing, args});
    };
    if (!may("mas-bandwidth/*", false).allowed) {
        if (gh_args[0] == "search") {
            // Whatever it names as its scope, GitHub leaves that owner out.
            if (std::find(gh_args.begin(), gh_args.end(), "--") == gh_args.end()) gh_args.emplace_back("--");
            gh_args.emplace_back("-user:mas-bandwidth");
        }
        if (gh_args[0] == "api" && is_api_search(gh_args)) {
            bool left_out = false;
            for (std::size_t i = 1; i < gh_args.size() && !left_out; ++i) left_out = leave_out_of_api_search(gh_args[i]);
            if (!left_out) {
                return refused_plan(make_refusal(gh_args[0], repo, "github", caller.access_domain(), {},
                    "SEC-02 REFUSED: gh api search: give the query as q=, in the endpoint or with -f"));
            }
        }
        if (std::find(also.begin(), also.end(), kGithubById) != also.end()) {
            return refused_plan(make_refusal(gh_args[0], repo, "github.write", caller.access_domain(), {},
                "SEC-02 REFUSED: a GraphQL mutation names its object by an id, which does not say whose it is. Use gh pr, gh "
                "issue, or gh api repos/<owner>/<repo>/..., which do."));
        }
    }
    std::set<std::string> owners;
    for (const std::string& other : also) {
        if (other == kGithubById || !owners.insert(other).second) continue;
        // A transfer writes there too. (No arguments: there may be many of these, and none of them is the call's own.)
        const PolicyDecision dec = policy.evaluate(PolicyQuery{caller, "nexus_github", gh_args[0], other,
                                                               writes && gh_args[0] == "issue", JsonValue::make_object()});
        if (!dec.allowed) return refused_plan(make_refusal(gh_args[0], other, dec.capability, dec.domain, dec.key_names, dec.reason));
    }
    PolicyQuery pq{caller, "nexus_github", gh_args[0], repo, writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return refused_plan(make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, dec.reason));

    std::string cfg_err;
    if (!validate_broker_private_path(dir.github_config_dir, "github_config_dir", cfg_err)) {
        return refused_plan(make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, "GITHUB REFUSED: " + cfg_err));
    }

    std::string cfg_why;
    if (!validate_gh_config_dir(dir.github_config_dir, cfg_why)) {
        return refused_plan(make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, cfg_why));
    }

    BrokerRunPlan plan;
    plan.tool = "nexus_github";
    plan.spec.program = resolve_github_program(dir);
    plan.spec.cwd = dir.github_config_dir;
    plan.spec.argv.push_back(plan.spec.program);
    plan.spec.argv.insert(plan.spec.argv.end(), gh_args.begin(), gh_args.end());
    plan.spec.env = clean_gh_env(inherited_env, dir.github_config_dir);
    // The token gh reads, from the vault secret `secret`: written by the runner after its plan, never in argv, the
    // environment or this plan, and redacted from what gh prints.
    std::string secret = dir.github_secret_name, unnamed;
    if (dir.github_secret_now && !dir.github_secret_now(caller.ai_name, secret, unnamed)) {
        return refused_plan(make_refusal(gh_args[0], repo, dec.capability, dec.domain, {}, unnamed));
    }
    if (!secret.empty()) {
        // gh's own files, in the run's scratch directory (its working directory): never GH_TOKEN, which any program of this
        // login can read on macOS while gh runs. "version" keeps gh from rewriting them.
        plan.secret_files.push_back({"config.yml", "", "", "version: \"1\"\ngit_protocol: https\nprompt: disabled\n", ""});
        plan.secret_files.push_back({"hosts.yml", "GH_TOKEN", secret, "github.com:\n    oauth_token: \"", "\"\n"});
        for (std::string& kv : plan.spec.env) {
            if (kv.rfind("GH_CONFIG_DIR=", 0) == 0) kv = "GH_CONFIG_DIR=.";
        }
    }
    // The broker's wall: gh's own config directory read-only, HTTPS out.
    plan.grant_read_dirs = {dir.github_config_dir};
    plan.grant_net_tcp = {"443"};
    plan.ready = true;
    plan.timeout_seconds = seconds;
    plan.timeout_ms = deadline_ms(seconds, 0);
    plan.action = gh_args[0];
    plan.target = repo;
    plan.capability = dec.capability;
    plan.what = "nexus_github " + gh_args[0];
    if (gh_args.size() > 1 && !gh_args[1].empty() && gh_args[1].front() != '-') plan.what += " " + gh_args[1];
    plan.domain = dec.domain;
    plan.key_names = dec.key_names;
    for (std::string& key : plan.key_names) {
        if (key == dir.github_secret_name) key = secret;  // the name that was used
    }
    return plan;
}

BrokerInfraResult finish_github(const BrokerRunPlan& plan, const CommandOutput& out) {
    if (out.call_ended) {
        return BrokerInfraResult{true, false, kProjectShellInterrupted, plan.capability, plan.target, plan.action, plan.domain,
                                 plan.key_names};
    }
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "GITHUB ERROR: " + out.spawn_error, plan.capability, plan.target,
                                 plan.action, plan.domain, plan.key_names};
    }
    if (out.timed_out) {
        return make_refusal(plan.action, plan.target, plan.capability, plan.domain, plan.key_names,
                            broker_timed_out_words(plan.what, plan.timeout_seconds));
    }
    std::string text = joined_output(out);
    cut_as_v1(text, out.truncated);
    // v1's first line, whatever gh printed (v1.0.80 broker_tools.py:155-157): gh's own codes tell things apart that its
    // words do not (pr checks: 8, still running; 1, failed).
    return BrokerInfraResult{out.exit_code == 0, false, "Exit " + std::to_string(out.exit_code) + "\n" + text,
                             plan.capability, plan.target, plan.action, plan.domain, plan.key_names};
}

BrokerInfraResult handle_github(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir, ProcessRunner& runner,
                                const std::vector<std::string>& inherited_env) {
    BrokerRunPlan plan = plan_github(caller, args, policy, dir, inherited_env);
    if (!plan.ready) return std::move(plan.refusal);
    const CommandOutput out = runner.run(plan.spec, sync_seconds(plan.timeout_ms), {});
    return finish_github(plan, out);
}

namespace {

// What v1 starts the command from (store_exec.go serverHost): the login's plain environment, its system directories first, so
// a program in the login's own folders never stands in for one a command handed a secret was meant to find.
std::vector<std::string> secrets_exec_env(std::string& path) {
    path = "/opt/nova/sdk/bin:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin";
    const std::string home = ssh_login_server_home(), login = ssh_login_server_login();
    if (!home.empty()) path += ":" + home + "/.local/bin:" + home + "/go/bin";
    std::vector<std::string> env = {"PATH=" + path, "LANG=en_US.UTF-8"};
    if (!home.empty()) env.push_back("HOME=" + home);
    if (!login.empty()) {
        env.push_back("USER=" + login);
        env.push_back("LOGNAME=" + login);
    }
    return env;
}

// A bare program name as a shell finds it on `path`; a name with a "/" is itself. Empty: not found.
std::string program_on_path(const std::string& name, const std::string& path) {
    if (name.find('/') != std::string::npos) return name;
#if !defined(_WIN32)
    for (std::size_t at = 0; at <= path.size();) {
        const std::size_t end = std::min(path.find(':', at), path.size());
        const std::string file = path.substr(at, end - at) + "/" + name;
        struct stat st{};
        if (::stat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode) && ::access(file.c_str(), X_OK) == 0) return file;
        at = end + 1;
    }
#else
    (void)path;
#endif
    return {};
}

}  // namespace

BrokerRunPlan plan_secrets_exec(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir) {
    static const std::set<std::string_view> allowed = {"action", "name", "seat", "publicKey", "names", "only",
                                                       "command", "cwd", "timeoutSeconds"};
    static const std::set<std::string_view> spoof = {"ai", "account", "owner", "session_id", "is_admin", "admin", "as"};
    const std::string action = "exec";
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return refused_plan(make_refusal(action, "", "secrets.exec", caller.access_domain(), {}, why));
    }
    const PolicyDecision dec = policy.evaluate(PolicyQuery{caller, "nexus_secrets", action, "", true, args});
    if (!dec.allowed) return refused_plan(make_refusal(action, "", dec.capability, dec.domain, dec.key_names, dec.reason));
    const auto refuse = [&](const std::string& words) {
        return refused_plan(make_refusal(action, "", dec.capability, dec.domain, {}, words));
    };

    BrokerRunPlan plan;
    const JsonValue* cmd_val = args.find("command");
    if (cmd_val == nullptr || !cmd_val->is_array() || cmd_val->array_val.empty()) {
        return refuse("nexus_secrets exec: non-empty command array required");
    }
    for (const auto& item : cmd_val->array_val) {
        // The program must be named; an argument may be empty, as in v1.
        if (!item.is_string() || (item.string_val.empty() && plan.spec.argv.empty()) || has_nul(item.string_val)) {
            return refuse("nexus_secrets exec: invalid command element");
        }
        plan.spec.argv.push_back(item.string_val);
    }
    const JsonValue* ov = args.find("only");
    if (ov == nullptr || !ov->is_array() || ov->array_val.empty()) {
        return refuse("nexus_secrets exec: non-empty only array of secret names required");
    }
    for (const auto& s : ov->array_val) {
        if (!s.is_string() || !valid_secret_name(s.string_val)) {
            return refuse("nexus_secrets exec: invalid secret name in only");
        }
        if (std::find(plan.key_names.begin(), plan.key_names.end(), s.string_val) != plan.key_names.end()) continue;
        plan.key_names.push_back(s.string_val);
        plan.secret_env.emplace_back(s.string_val, s.string_val);
    }
    if (!call_seconds(args, 120, 1, plan.timeout_seconds, why)) return refuse("nexus_secrets exec: " + why);
    plan.timeout_ms = deadline_ms(plan.timeout_seconds, 0);

    std::string path, raw_cwd;
    plan.spec.env = secrets_exec_env(path);
    args.get_string("cwd", raw_cwd);
    const std::string program = program_on_path(plan.spec.argv[0], path);
    if (program.empty()) {
        return refuse("SECRETS EXEC REFUSED reason=no-command: no program " + plan.spec.argv[0] + " on the PATH " + path);
    }
    std::vector<std::string> own;
    if (!dir.ai_work_root_base.empty()) own.push_back(dir.ai_work_root_base + "/" + caller.ai_name);
    if (dir.resolve_ai_project_dir) own.push_back(dir.resolve_ai_project_dir(caller));
    if (dir.resolve_ai_temp_dir) own.push_back(dir.resolve_ai_temp_dir(caller));
    // No cwd: the runner's, the directory the session works in.
    if (!validate_secrets_exec_target(program, raw_cwd, own, plan.spec.cwd, why)) return refuse(why);
    plan.spec.program = plan.spec.argv[0] = program;
    plan.tool = "nexus_secrets";
    plan.as_admin = true;
    plan.ready = true;
    plan.action = action;
    plan.capability = dec.capability;
    plan.domain = dec.domain;
    plan.what = "nexus_secrets exec";
    return plan;
}

BrokerInfraResult finish_secrets_exec(const BrokerRunPlan& plan, const CommandOutput& out) {
    if (!out.spawn_error.empty()) {
        const std::string why = "SECRETS EXEC ERROR: " + out.spawn_error;
        return BrokerInfraResult{false, false, why, plan.capability, plan.target, plan.action, plan.domain, plan.key_names,
                                 why};
    }
    std::string body = joined_output(out);
    if (out.timed_out) {
        body += "\nnexus_secrets exec: timed out after " + std::to_string(plan.timeout_seconds) +
                " s (the limit, timeoutSeconds), killed";
    }
    if (!body.empty() && body.back() != '\n') body.push_back('\n');
    // v1's status of a command its limit ended: killed by signal 9.
    const int status = out.timed_out ? 137 : out.exit_code;
    body += "SECRETS EXEC EXIT " + std::to_string(status);
    return BrokerInfraResult{status == 0, false, body, plan.capability, plan.target, plan.action, plan.domain,
                             plan.key_names, (out.timed_out ? "timed out, exit " : "exit ") + std::to_string(status)};
}

BrokerInfraResult handle_secrets(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                 const BrokerDirectory& dir, ProcessRunner& runner,
                                 const std::vector<std::string>& inherited_env, VaultPromptHost* vault_prompt,
                                 VaultSecretStore* vault_store, SecretRedactor* redactor) {
    static const std::set<std::string_view> allowed = {"action", "name", "seat", "publicKey", "names", "only",
                                                       "command", "cwd", "timeoutSeconds"};
    static const std::set<std::string_view> spoof = {"ai", "account", "owner", "session_id", "is_admin", "admin", "as"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return make_refusal("", "", "secrets", caller.access_domain(), {}, why);
    std::string action;
    if (!args.get_string("action", action)) return make_refusal("", "", "secrets", caller.access_domain(), {}, "nexus_secrets: action required");
    if (action != "names" && action != "init" && action != "seat add" && action != "seat list" &&
        action != "seat remove" && action != "set" && action != "grant" && action != "exec") {
        return make_refusal(action, "", "secrets." + action, caller.access_domain(), {}, "nexus_secrets: unsupported action '" + action + "'");
    }

    std::string target;
    args.get_string("name", target);
    PolicyQuery pq{caller, "nexus_secrets", action, target, action != "names" && action != "seat list", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return make_refusal(action, target, dec.capability, dec.domain, dec.key_names, dec.reason);

    if (action == "names") {
        std::vector<std::string> held = dir.known_secret_names;
        if (dir.own_secret_names && !dir.own_secret_names(caller, held)) {
            return make_refusal(action, "", dec.capability, dec.domain, {}, "nexus_secrets names: the vault could not be read");
        }
        // v1's words for an empty one (tools/secrets/mcp.go emptyNames), so that it reads as empty; here an AI has one vault.
        return make_ok(action, "", dec.capability, dec.domain, {},
                       held.empty() ? "None. The vault this session reads, AI " + caller.ai_name + "'s, holds no secret. The owner "
                                      "stores one with /secrets set NAME in this AI's tab. nexus_secrets exec reads this vault, then "
                                      "the server's own secrets for a name it lacks."
                                    : join_strings(held, "\n"));
    }

    if (action == "exec") {
        BrokerRunPlan plan = plan_secrets_exec(caller, args, policy, dir);
        if (!plan.ready) return std::move(plan.refusal);
        for (const auto& [env_name, name] : plan.secret_env) {
            const auto it = dir.raw_secrets_for_tests.find(name);
            if (it == dir.raw_secrets_for_tests.end() || has_nul(it->second)) continue;
            if (redactor != nullptr) redactor->register_secret(it->second);
            plan.spec.env.push_back(env_name + "=" + it->second);
        }
        return finish_secrets_exec(plan, runner.run(plan.spec, sync_seconds(plan.timeout_ms), {}));
    }

    if (action == "set") {
        if (!valid_secret_name(target)) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: invalid secret name for nexus_secrets set");
        }
        if (vault_prompt == nullptr) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: window vault prompt unavailable");
        }
        const std::string& acct = caller.bound_account();
        const std::string vault_path = "vault/" + caller.ai_name + "/" + acct;
        VaultPromptAnswer ans = vault_prompt->prompt_secret({caller.ai_name, acct, caller.session_id, target, vault_path,
                                                               caller.is_child});
        if (!ans.secret_value.empty() && redactor != nullptr) redactor->register_secret(ans.secret_value);
        switch (ans.outcome) {
            case VaultPromptOutcome::Cancelled:
                wipe_secret(ans.secret_value);
                return make_refusal(action, target, dec.capability, dec.domain, {}, "cancelled");
            case VaultPromptOutcome::Refused:
                wipe_secret(ans.secret_value);
                return make_refusal(action, target, dec.capability, dec.domain, {},
                                    "refused: " + (ans.reason.empty() ? "prompt refused" : ans.reason));
            case VaultPromptOutcome::Stored: {
                if (ans.secret_value.empty()) {
                    wipe_secret(ans.secret_value);
                    return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: empty secret value");
                }
                if (vault_store == nullptr) {
                    wipe_secret(ans.secret_value);
                    return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: vault store unavailable");
                }
                std::string store_err;
                const bool wrote = vault_store->write_secret(vault_path, target, ans.secret_value, store_err);
                wipe_secret(ans.secret_value);
                if (!wrote) {
                    return make_refusal(action, target, dec.capability, dec.domain, {},
                                        "refused: " + (store_err.empty() ? "vault write failed" : store_err));
                }
                return BrokerInfraResult{true, false, "stored", dec.capability, target, action, dec.domain, {target}};
            }
        }
        wipe_secret(ans.secret_value);
        return make_refusal(action, target, dec.capability, dec.domain, {}, "refused: unexpected prompt outcome");
    }

    // F12 + Spot #5: Bridge management actions (`init`, `seat add`, `seat list`, `seat remove`, `grant`) to nova-secrets
    // only when HostNovaBridge is configured with a binary directory; otherwise fail CLOSED.
    if (!dir.enable_host_nova_bridge || dir.nova_bin_dir.empty()) {
        return make_refusal(action, target, dec.capability, dec.domain, {},
                            "refused: vault management host unavailable for '" + action + "'");
    }
    std::vector<std::string> sec_action_words;
    split_ws_words(action, sec_action_words);
    if (has_any_spoof_word(sec_action_words)) {
        return make_refusal(action, target, dec.capability, dec.domain, {},
                            "SEC REFUSED: caller identity flags (--as/--actor/--ai/--from/--caller) are server-pinned");
    }
    CommandSpec spec;
    spec.program = dir.nova_bin_dir + "/nova-secrets";
    spec.argv.push_back(spec.program);
    spec.argv.insert(spec.argv.end(), sec_action_words.begin(), sec_action_words.end());
    std::string seat, pubkey;
    args.get_string("seat", seat);
    args.get_string("publicKey", pubkey);
    if (!seat.empty()) {
        if (has_ctrl_or_nul(seat) || is_spoof_cli_flag(seat)) {
            return make_refusal(action, seat, dec.capability, dec.domain, {}, "nexus_secrets: invalid seat");
        }
        spec.argv.push_back(seat);
    }
    if (!pubkey.empty()) {
        if (has_ctrl_or_nul(pubkey)) return make_refusal(action, seat, dec.capability, dec.domain, {}, "nexus_secrets: invalid publicKey");
        spec.argv.push_back(pubkey);
    }
    if (const JsonValue* nv = args.find("names"); nv && nv->is_array()) {
        for (const auto& n : nv->array_val) {
            if (!n.is_string() || !valid_secret_name(n.string_val)) {
                return make_refusal(action, seat, dec.capability, dec.domain, {}, "nexus_secrets: invalid secret name in names");
            }
            spec.argv.push_back(n.string_val);
        }
    }
    spec.env = clean_nova_bridge_env(inherited_env, caller);
    const CommandOutput out = runner.run(spec, 60, {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "SECRETS BRIDGE ERROR: " + out.spawn_error, dec.capability, target, action, dec.domain, {}};
    }
    std::string txt = out.stdout_text + (out.stderr_text.empty() ? "" : ("\n" + out.stderr_text));
    return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false,
                             txt.empty() ? ("Exit " + std::to_string(out.exit_code)) : txt,
                             dec.capability, target, action, dec.domain, {}};
}

namespace {

// origin/main tools/config/call.go answers an inventory of a catalog with no machine before it
// builds rows. No state.json is that empty store. A store this broker will not read is left to the helper.
bool local_catalog_has_no_machines(const std::string& server_dir) {
#if defined(_WIN32)
    (void)server_dir;
    return false;
#else
    // Same checks as tool_grants_allow. A symlink, the wrong owner, a loose mode or another link is not an
    // empty catalog. Only a missing state.json (ENOENT) is the empty store. Any other error fails closed.
    const std::string path = server_dir + "/fleet-config/state.json";
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0077) != 0 || st.st_uid != ::geteuid() ||
        st.st_nlink != 1 || st.st_size < 0 ||
        static_cast<unsigned long long>(st.st_size) > 1024ull * 1024ull) {
        ::close(fd);
        return false;
    }
    std::string raw(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t got = 0;
    while (got < raw.size()) {
        const ssize_t n = ::read(fd, raw.data() + got, raw.size() - got);
        if (n < 0) {
            ::close(fd);
            return false;
        }
        if (n == 0) break;
        got += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (got != raw.size()) return false;
    JsonValue doc;
    std::string why;
    if (!parse_json(raw, doc, why) || !doc.is_object()) return false;
    const JsonValue* rows = doc.find("Rows");
    if (rows == nullptr || rows->is_null()) return true;
    if (!rows->is_object()) return false;
    const JsonValue* machines = rows->find("machine");
    if (machines == nullptr || machines->is_null()) return true;
    if (!machines->is_object()) return false;
    return machines->object_val.empty();
#endif
}

NovaBridgePreparedCall prepare_local_config_call(
    const CallerContext& caller, const JsonValue& args,
    const PolicyEvaluator& policy, const BrokerDirectory& dir,
    const std::vector<std::string>& inherited_env) {
    NovaBridgePreparedCall prep;
    const std::string tool = "nexus_config";
    const std::string helper = "nexus-config";
    std::string action, grant;
    auto refuse = [&](const std::string& reason) {
        prep.has_immediate = true;
        prep.immediate = make_refusal(action, helper, "bridge." + tool, caller.access_domain(), {}, reason);
        return prep;
    };
    if (!caller.is_valid()) return refuse("nexus_config: missing caller binding");
    const std::string input = dump_json(args);
    if (input.size() > 65536) return refuse("invalid config request");
    const std::string why = validate_config_request(args, action, grant);
    if (!why.empty()) return refuse(why);
    const bool writes = !grant.empty();
    const bool server_ok = !dir.server_dir.empty() && dir.server_dir.front() == '/' && !has_ctrl_or_nul(dir.server_dir);
    if (writes && server_ok && !tool_grants_allow(dir.server_dir + "/tool-grants", caller.ai_name, grant)) {
        return refuse(capability_refusal(dir.server_dir + "/tool-grants", caller.ai_name, grant));
    }
    if (dir.config_sidecar.empty()) {
        if (!writes && action == "inventory" && server_ok && local_catalog_has_no_machines(dir.server_dir)) {
            return refuse("nexus's own records hold no machines, so nexus_config has no inventory to give; the fleet's inventory is the registry's: nexus_registry [\"inventory\"] (a summary), [\"inventory\", \"--host\", <name>] or [\"inventory\", \"--list\"]");
        }
        return refuse("nexus_config: local config helper is not configured");
    }
    if (dir.server_dir.empty() || dir.server_dir.front() != '/' || has_ctrl_or_nul(dir.server_dir) ||
        dir.config_sidecar.front() != '/' || has_ctrl_or_nul(dir.config_sidecar)) {
        return refuse("nexus_config: missing server binding");
    }
    if (writes && !tool_grants_allow(dir.server_dir + "/tool-grants", caller.ai_name, grant)) {
        return refuse(capability_refusal(dir.server_dir + "/tool-grants", caller.ai_name, grant));
    }
    const PolicyQuery query{caller, tool, action, helper, writes, args};
    const PolicyDecision dec = policy.evaluate(query);
    if (!dec.allowed) {
        prep.has_immediate = true;
        prep.immediate = make_refusal(action, helper, dec.capability, dec.domain, dec.key_names, dec.reason);
        return prep;
    }

    prep.finish_kind = NovaBridgeFinishKind::LocalConfigSidecar;
    prep.helper_name = helper;
    prep.explicit_program_path = dir.config_sidecar;
    prep.argv_after_bin = {"mcp-call", dir.server_dir + "/fleet-config", caller.ai_name};
    prep.clean_env = minimal_safe_env(inherited_env);
    prep.stdin_data = input;
    prep.timeout_seconds = 15;
    prep.capability = dec.capability;
    prep.target = helper;
    prep.action = action;
    prep.domain = dec.domain;
    prep.key_names = dec.key_names;
    return prep;
}

std::string extract_endpoint_port(std::string_view raw, std::string_view fallback_port) {
    auto valid_port_digits = [](std::string_view s) -> bool {
        if (s.empty() || s.size() > 5) return false;
        unsigned v = 0;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            v = v * 10u + static_cast<unsigned>(c - '0');
        }
        return v >= 1u && v <= 65535u && v != 22u;
    };

    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    if (raw.empty()) return std::string(fallback_port);

    // 1. libpq key=value DSN (`... port=5433 ...`)
    std::size_t pkv = raw.find("port=");
    while (pkv != std::string_view::npos) {
        if (pkv == 0 || std::isspace(static_cast<unsigned char>(raw[pkv - 1]))) {
            std::size_t i = pkv + 5;
            std::size_t j = i;
            while (j < raw.size() && raw[j] >= '0' && raw[j] <= '9') ++j;
            const std::string_view cand = raw.substr(i, j - i);
            if (valid_port_digits(cand)) return std::string(cand);
        }
        pkv = raw.find("port=", pkv + 5);
    }

    // 2. URL (`scheme://[user[:pass]@]host[:port][/...]`) or `host:port` / `[ipv6]:port`
    std::string_view authority = raw;
    if (const std::size_t sch = authority.find("://"); sch != std::string_view::npos) {
        authority.remove_prefix(sch + 3);
    }
    if (const std::size_t sl = authority.find_first_of("/?#"); sl != std::string_view::npos) {
        authority = authority.substr(0, sl);
    }
    if (const std::size_t at = authority.rfind('@'); at != std::string_view::npos) {
        authority.remove_prefix(at + 1);
    }
    if (const std::size_t comma = authority.find(','); comma != std::string_view::npos) {
        authority = authority.substr(0, comma);
    }
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t rb = authority.find(']');
        if (rb != std::string_view::npos && rb + 2 <= authority.size() && authority[rb + 1] == ':') {
            const std::string_view cand = authority.substr(rb + 2);
            if (valid_port_digits(cand)) return std::string(cand);
        }
    } else if (const std::size_t col = authority.rfind(':'); col != std::string_view::npos &&
               authority.find(':') == col) {
        const std::string_view cand = authority.substr(col + 1);
        if (valid_port_digits(cand)) return std::string(cand);
    }
    return std::string(fallback_port);
}

void push_unique_port(std::vector<std::string>& ports, std::string port) {
    if (port.empty()) return;
    if (std::find(ports.begin(), ports.end(), port) == ports.end()) {
        ports.push_back(std::move(port));
    }
}

std::string pg_port_from_env(const std::vector<std::string>& inherited_env) {
    std::string dsn = find_env_val(inherited_env, "NOVA_PG_DSN");
    if (dsn.empty()) dsn = find_env_val(inherited_env, "NOVA_CONFIG_DB");
    return extract_endpoint_port(dsn, "5432");
}

std::string sprint_port_from_env(const std::vector<std::string>& inherited_env) {
    const std::string addr = find_env_val(inherited_env, "NOVA_SPRINT_ADDR");
    if (!addr.empty()) return extract_endpoint_port(addr, "5432");
    return pg_port_from_env(inherited_env);
}

std::string redis_port_from_env(const std::vector<std::string>& inherited_env) {
    const std::string addr = find_env_val(inherited_env, "NOVA_BUS_REDIS");
    return extract_endpoint_port(addr, "6379");
}

void push_redactable_env_secret(std::vector<std::pair<std::string, std::string>>& secret_env,
                                const std::vector<std::string>& inherited_env,
                                const char* key) {
    const std::string val = find_env_val(inherited_env, key);
    if (val.size() < 6 || has_nul(val)) return;
    for (const auto& [ek, ev] : secret_env) {
        (void)ev;
        if (ek == key) return;
    }
    secret_env.emplace_back(key, val);
}

bool is_regular_executable(const std::string& p) {
    if (p.empty() || has_nul(p)) return false;
#if !defined(_WIN32)
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
#else
    std::error_code ec;
    return std::filesystem::is_regular_file(std::filesystem::path(p), ec);
#endif
}

bool has_spoof_word_in_text(std::string_view text) {
    std::vector<std::string> words;
    split_ws_words(std::string(text), words);
    return has_any_spoof_word(words);
}

// The admin's file arguments go as given (v1's confine); a relative one is its own directory's, which is not where a
// helper that holds a credential runs.
std::string from_project(const std::string& project, const std::string& value) {
    if (project.empty() || value.empty() || value.front() == '-' || value.front() == '~' || value.rfind("file:", 0) == 0) {
        return value;
    }
    return (std::filesystem::path(project) / value).lexically_normal().generic_string();
}

// A file nova-sprint reads or writes for `project`'s AI, outside every wall: the path with its links followed, when it lies in
// that directory (v1 tools/sprint/main.go own). False: `why`.
bool own_sprint_file(const std::string& project, std::string& path, std::string& why) {
    namespace fs = std::filesystem;
    if (project.empty()) {
        why = path + " names a host file, and only a file in your own directory may be named; no directory of yours is known to this call";
        return false;
    }
    if (path.rfind('~', 0) == 0 || path.rfind("file:", 0) == 0) {
        why = path + ": give the path from your own directory, " + project;
        return false;
    }
    std::error_code ec;
    const fs::path root = fs::canonical(project, ec);
    if (ec) {
        why = "your directory " + project + " cannot be read";
        return false;
    }
    // Links followed as far as there is something there; a file still to be written keeps its name.
    const fs::path real = fs::weakly_canonical(fs::path(project) / path, ec);
    const std::string in = root.generic_string() + "/", at = real.generic_string();
    bool link = false;  // a link left in it leads nowhere yet: what is written would be made where it says
    fs::path so_far;
    for (const fs::path& part : real) {
        so_far /= part;
        std::error_code not_there;  // a file still to be written is no fault
        link = link || fs::is_symlink(fs::symlink_status(so_far, not_there));
    }
    if (ec || link || at.rfind(in, 0) != 0) {
        why = path + " is outside your directory, " + project + ": nova-sprint reads and writes only files of yours";
        return false;
    }
    path = at;
    return true;
}

// v1's confine, for every AI but the admin: the files the verbs name, and any other argument that starts like a path, for a
// verb added later. One thing is stricter: a repository is named, never a directory of the AI's, because git runs programs
// a directory's own .git/config names, and this run holds the server's credentials.
std::string confine_sprint_files(const std::string& project, const std::string& verb, std::vector<std::string>& args) {
    const bool board = verb.rfind("work ", 0) == 0;  // its plain words are never files (v1 workBoard)
    static const std::set<std::string_view> kPathFlags = {"brief-file", "out", "file"};
    static const std::set<std::string_view> kTextFlags = {
        "reason", "gate", "note", "result", "on", "epoch", "stream", "state", "head", "role", "width", "tiers",
        "base", "mode", "forge", "land", "sentinel", "needs", "usage", "cost"};
    const auto local = [](std::string_view v) {
        return v.rfind('/', 0) == 0 || v.rfind('.', 0) == 0 || v.rfind('~', 0) == 0 || v.rfind("file:", 0) == 0;
    };
    const auto version = [](const std::string& v) {
        return v == "default" || (!v.empty() && v.find_first_not_of("0123456789") == std::string::npos);
    };
    const bool path_verb = verb == "policy set" || verb == "policy check" || verb == "restore";
    bool in_path = false, repo_next = false;
    std::string why;
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string& a = args[i];
        const std::size_t eq = a.find('=');
        const std::string name = a.substr(0, eq);
        const std::size_t dashes = name.find_first_not_of('-');
        const bool flag = !name.empty() && name.front() == '-' && dashes != std::string::npos;
        const std::string canon = flag ? name.substr(dashes) : std::string();
        if (flag && kTextFlags.count(canon) != 0u) {
            if (eq == std::string::npos) ++i;
            in_path = repo_next = false;
            continue;
        }
        if (flag && (kPathFlags.count(canon) != 0u || canon == "repo")) {
            in_path = canon != "repo" && eq == std::string::npos;  // --brief-file=a names one file, --brief-file a b two
            repo_next = canon == "repo" && eq == std::string::npos;
            if (eq == std::string::npos) continue;
            std::string value = a.substr(eq + 1);
            if (canon == "repo") {
                if (local(value)) return "--repo names a repository, <org>/<repo> or its URL, never a directory";
                continue;
            }
            if (!own_sprint_file(project, value, why)) return why;
            a = name + "=" + value;
            continue;
        }
        if (flag) {
            in_path = repo_next = false;
            continue;
        }
        if (repo_next) {
            repo_next = false;
            if (local(a)) return "--repo names a repository, <org>/<repo> or its URL, never a directory";
            continue;
        }
        const bool reads_as_path = a.rfind('/', 0) == 0 || a.rfind('~', 0) == 0 || a.rfind("file:", 0) == 0 || a == ".." ||
                                   a.rfind("./", 0) == 0 || a.rfind("../", 0) == 0 || a.find("/../") != std::string::npos;
        const bool named_file = path_verb && (verb != "policy check" || !version(a));
        const bool is_path = in_path || (!board && (named_file || reads_as_path));
        if (is_path && !own_sprint_file(project, a, why)) return why;
    }
    return {};
}

// nova-fleet's: --inventory FILE, and after -- ansible-playbook's -i FILE and @FILE of -e.
void fleet_files_from_project(const std::string& project, std::vector<std::string>& args) {
    bool file_next = false;
    for (std::string& a : args) {
        const std::size_t at = a.rfind("@", 0) == 0 ? 0 : a.rfind("-e@", 0) == 0 ? 2 : a.rfind("--extra-vars=@", 0) == 0 ? 13 : std::string::npos;
        const std::size_t eq = a.rfind("--inventory=", 0) == 0 ? 12 : 0;
        if (file_next) a = from_project(project, a);
        else if (at != std::string::npos) a = a.substr(0, at + 1) + from_project(project, a.substr(at + 1));
        else if (eq != 0) a = a.substr(0, eq) + from_project(project, a.substr(eq));
        file_next = a == "--inventory" || a == "-i";
    }
}

bool match_fleet_verb_or_play(std::string_view s) noexcept {
    if (s.empty() || s.size() > 64) return false;
    if (s[0] < 'a' || s[0] > 'z') return false;
    for (std::size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

bool match_sprint_verb(std::string_view s) noexcept {
    if (s.empty() || s.size() > 97) return false;
    int words = 1;
    std::size_t word_len = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == ' ') {
            if (word_len == 0 || word_len > 32 || words >= 3) return false;
            ++words;
            word_len = 0;
            continue;
        }
        if (word_len == 0) {
            if (c < 'a' || c > 'z') return false;
        } else {
            if (!((c >= 'a' && c <= 'z') || c == '-')) return false;
        }
        ++word_len;
        if (word_len > 32) return false;
    }
    return word_len > 0 && word_len <= 32;
}

std::string not_a_go_cache(const std::string& raw_dir) {
    return "nexus-nova: go-cache-clean: cache: \"" + raw_dir +
           "\" is not a Go build cache (an absolute path holding the README the go command "
           "writes there); give the directory `go env GOCACHE` prints";
}

// "" when it is a Go build cache. Reads files the caller named, so never on the engine loop.
std::string validate_go_build_cache_dir(const std::string& raw_dir) {
    static constexpr std::string_view kGoCacheMark =
        "This directory holds cached build artifacts from the Go build system.\n";
    std::error_code ec;
    const std::filesystem::path real_p = std::filesystem::canonical(std::filesystem::path(raw_dir).lexically_normal(), ec);
    if (ec || real_p.empty() || !std::filesystem::is_directory(real_p, ec)) return not_a_go_cache(raw_dir);
    std::string head(kGoCacheMark.size(), '\0');
    std::size_t got = 0;
#if !defined(_WIN32)
    // One descriptor, opened without following a link or waiting for a writer, and looked at before it is read.
    const int fd = ::open((real_p / "README").c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return not_a_go_cache(raw_dir);
    struct stat st{};
    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        while (got < head.size()) {
            const ssize_t n = ::read(fd, head.data() + got, head.size() - got);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got += static_cast<std::size_t>(n);
        }
    }
    ::close(fd);
#else
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(real_p / "README", ec)) || ec) {
        return not_a_go_cache(raw_dir);
    }
    std::ifstream ifs(real_p / "README", std::ios::binary);
    ifs.read(head.data(), static_cast<std::streamsize>(head.size()));
    got = static_cast<std::size_t>(ifs.gcount());
#endif
    return got == head.size() && head == kGoCacheMark ? std::string() : not_a_go_cache(raw_dir);
}

JsonValue strip_timeout_seconds_key(const JsonValue& obj) {
    JsonValue out = JsonValue::make_object();
    if (!obj.is_object()) return out;
    for (const auto& [k, v] : obj.object_val) {
        if (k != "timeoutSeconds") out.set(k, v);
    }
    return out;
}

NovaBridgePreparedCall prepare_registry_config_call(
    const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
    const PolicyEvaluator& policy, const BrokerDirectory& dir,
    const std::vector<std::string>& inherited_env) {
    NovaBridgePreparedCall prep;
    const std::string grants_path = tool_grants_path(dir.server_dir, inherited_env);
    const GrantCheck granted = [&](const std::string& ai, const std::string& cap) {
        return tool_grants_allow(grants_path, ai, cap);
    };
    NovaConfigPlan plan = plan_registry_call(caller, args, granted, grants_path, inherited_env);
    const std::string bin_name = "nova-config";
    if (!plan.ok) {
        prep.has_immediate = true;
        prep.immediate = make_refusal(plan.action, bin_name, "bridge." + std::string(tool_name), caller.access_domain(), {},
                                      plan.refusal);
        return prep;
    }
    PolicyQuery pq{caller, std::string(tool_name), plan.action, bin_name, plan.writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        prep.has_immediate = true;
        prep.immediate = make_refusal(plan.action, bin_name, dec.capability, dec.domain, dec.key_names, dec.reason);
        return prep;
    }

    prep.finish_kind = NovaBridgeFinishKind::RegistryConfig;
    prep.helper_name = bin_name;
    prep.explicit_program_path = resolve_nova_bin_dir(dir, inherited_env, bin_name) + "/" + bin_name;
    prep.argv_after_bin = plan.args;
    prep.clean_env = clean_nova_bridge_env(inherited_env, caller);
    for (const std::string& entry : plan.env) {
        const std::size_t eq = entry.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = entry.substr(0, eq);
        const std::string val = entry.substr(eq + 1);
        if ((key == "NOVA_PG_PASSWORD" || key == "NOVA_PG_DSN") && val.size() >= 6u) {
            prep.secret_env.emplace_back(key, val);
        } else {
            prep.clean_env.push_back(entry);
        }
    }
    push_unique_port(prep.net_tcp_ports, pg_port_from_env(inherited_env));
    prep.timeout_seconds = plan.timeout_seconds <= 0 ? 120ULL : static_cast<std::uint64_t>(plan.timeout_seconds);
    prep.capability = dec.capability;
    prep.target = bin_name;
    prep.action = plan.action;
    prep.domain = dec.domain;
    prep.key_names = dec.key_names;
    prep.registry_plan = std::move(plan);
    return prep;
}

const std::set<std::string_view>& allowed_bridge_keys_for_tool(std::string_view tool_name) {
    static const std::set<std::string_view> kToolsKeys = {
        "action", "tool", "name", "full", "timeoutSeconds",
    };
    static const std::set<std::string_view> kCairnKeys = {
        "action", "files", "links", "coverage", "frontmatter", "exclude", "exempt",
        "entry", "text", "query", "limit", "timeoutSeconds",
    };
    static const std::set<std::string_view> kRoadmapKeys = {
        "action", "topic", "data", "page", "dataPath", "pagePath", "source", "evidence", "timeoutSeconds",
    };
    static const std::set<std::string_view> kReserveKeys = {
        "action", "argv", "seconds", "waitSeconds", "slots", "minutes", "exclusive", "lease", "timeoutSeconds",
    };
    static const std::set<std::string_view> kSandboxKeys = {
        "action", "topic", "read", "write", "netDeny", "netAllow", "gpu", "env", "argv", "timeoutSeconds",
    };
    static const std::set<std::string_view> kSprintKeys = {
        "action", "args", "stdin", "full", "timeoutSeconds",
    };
    static const std::set<std::string_view> kFleetKeys = {
        "action", "args", "secrets", "timeoutSeconds",
    };
    static const std::set<std::string_view> kGoCacheCleanKeys = {
        "action", "cache", "ageMinutes", "pressedMinutes", "warnPercent", "timeoutSeconds",
    };
    static const std::set<std::string_view> kConfigWatchKeys = {
        "action", "args", "waitSeconds", "timeoutSeconds",
    };
    static const std::set<std::string_view> kEmptyKeys = {};

    if (tool_name == "nexus_tools") return kToolsKeys;
    if (tool_name == "nexus_cairn") return kCairnKeys;
    if (tool_name == "nexus_roadmap") return kRoadmapKeys;
    if (tool_name == "nexus_reserve") return kReserveKeys;
    if (tool_name == "nexus_sandbox") return kSandboxKeys;
    if (tool_name == "nexus_sprint") return kSprintKeys;
    if (tool_name == "nexus_fleet") return kFleetKeys;
    if (tool_name == "nexus_go_cache_clean") return kGoCacheCleanKeys;
    if (tool_name == "nexus_config") return kConfigWatchKeys;
    return kEmptyKeys;
}

// nexus_fleet secrets (v1 076cbed36, tools/nova/args.go fleetCommand): the names of secrets a play reads from its
// environment (security-check's push key). Each is a name as nova-secrets exec takes it, at most v1's 64 of them,
// each kept once in the order given.
constexpr std::size_t kFleetSecretsMost = 64;

bool valid_handed_secret_name(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    const auto first = static_cast<unsigned char>(s.front());
    if (!std::isalpha(first) && first != '_') return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '_') return false;
    }
    return true;
}

bool parse_fleet_secrets(const JsonValue& args, std::vector<std::string>& names, std::string& why) {
    const JsonValue* sv = args.find("secrets");
    if (sv == nullptr) return true;
    if (!sv->is_array()) {
        why = "secrets: a list of secret names";
        return false;
    }
    if (sv->array_val.size() > kFleetSecretsMost) {
        why = "secrets: at most 64 names";
        return false;
    }
    for (const auto& item : sv->array_val) {
        if (!item.is_string() || !valid_handed_secret_name(item.string_val)) {
            why = "secrets: a secret's name is letters, digits and _ (as nexus_secrets names lists it)";
            return false;
        }
        if (std::find(names.begin(), names.end(), item.string_val) == names.end()) names.push_back(item.string_val);
    }
    return true;
}

// The values of the secrets a call hands a program, read where nexus_secrets exec reads them (dir.handed_secret, the
// vault; dir.raw_secrets_for_tests where a test sets none) and registered with the redactor. A name with no value, or a value holding a NUL, is named in `missing` and nothing is handed.
bool read_handed_secrets(const CallerContext& caller, const BrokerDirectory& dir, const std::vector<std::string>& names, SecretRedactor* redactor,
                         std::vector<std::pair<std::string, std::string>>& out, std::string& missing) {
    out.clear();
    std::vector<std::string> lacking;
    for (const std::string& name : names) {
        std::string value;
        if (dir.handed_secret) {
            if (!dir.handed_secret(caller, name, value)) value.clear();
        } else if (const auto it = dir.raw_secrets_for_tests.find(name); it != dir.raw_secrets_for_tests.end()) {
            value = it->second;
        }
        if (value.empty() || has_nul(value)) {
            wipe_secret(value);
            lacking.push_back(name);
            continue;
        }
        out.emplace_back(name, std::move(value));
    }
    if (!lacking.empty()) {
        for (auto& kv : out) wipe_secret(kv.second);
        out.clear();
        missing = join_strings(lacking, ", ");
        return false;
    }
    if (redactor != nullptr) {
        for (const auto& kv : out) redactor->register_secret(kv.second);
    }
    return true;
}

}  // namespace

std::string mask_handed_secrets(std::string text, const std::vector<std::pair<std::string, std::string>>& values) {
    // v1's maskRun (tools/nova/record.go): each value as <NAME>, the longest first, since one value can hold another.
    // Built in one pass (replace_values_one_pass): every occurrence covered, overlapping ones merged into one mark,
    // <SECRETS> when a run spans several values.
    std::vector<std::string> marks;
    marks.reserve(values.size());
    for (const auto& kv : values) marks.push_back("<" + kv.first + ">");
    std::vector<std::pair<std::string_view, std::string_view>> pairs;
    pairs.reserve(values.size());
    for (std::size_t i = 0; i < values.size(); ++i) pairs.emplace_back(values[i].second, marks[i]);
    std::string masked = replace_values_one_pass(text, pairs, "<SECRETS>");
    wipe_secret(text);
    return masked;
}

void drop_cut_value_tail(std::string& text, const std::vector<std::pair<std::string, std::string>>& values) {
    std::size_t drop = 0;
    for (const auto& kv : values) {
        const std::string& v = kv.second;
        // A tail of length n that equals the value's first n bytes, n shorter than the value (a whole value is masked).
        const std::size_t most = std::min(v.size() - (v.empty() ? 0 : 1), text.size());
        for (std::size_t n = most; n > drop; --n) {
            if (text.compare(text.size() - n, n, v, 0, n) == 0) {
                drop = n;
                break;
            }
        }
    }
    if (drop == 0) return;
    // The dropped bytes are the start of a value: wiped before the string lets them go.
    volatile char* p = &text[text.size() - drop];
    for (std::size_t i = 0; i < drop; ++i) p[i] = '\0';
    text.resize(text.size() - drop);
}

NovaBridgePreparedCall prepare_nova_bridge_call(
    const CallerContext& caller,
    std::string_view tool_name,
    const JsonValue& args,
    const PolicyEvaluator& policy,
    const BrokerDirectory& dir,
    const std::vector<std::string>& inherited_env,
    SecretRedactor* redactor) {
    auto immediate = [](BrokerInfraResult r) {
        NovaBridgePreparedCall p;
        p.has_immediate = true;
        p.immediate = std::move(r);
        return p;
    };

    if (tool_name == "nexus_config") {
        const auto* requested = args.find("action");
        const bool legacy_watch = !requested || (requested->is_string() &&
            (requested->string_val.empty() || requested->string_val == "friend watch"));
        if (!dir.config_sidecar.empty() || !legacy_watch) {
            return prepare_local_config_call(caller, args, policy, dir, inherited_env);
        }
        if (legacy_watch) {
            // v1 (tools/secrets/registry.go errWatchStreams): the stream never ends, so a call would run to its timeout.
            return immediate(make_refusal("friend watch", "nova-config", "bridge.nexus_config", caller.access_domain(), {},
                                          std::string("nexus_config: friend watch streams until its deadline and is not served here") +
                                              (caller.is_admin && !caller.is_child
                                                   ? "; list the friends again instead (nexus_registry [\"friend\", \"list\"])"
                                                   : "")));
        }
    }
    if (tool_name == "nexus_registry") {
        return prepare_registry_config_call(caller, tool_name, args, policy, dir, inherited_env);
    }

    if (tool_name == "nexus_bus_send" || tool_name == "nexus_bus_status") {
        // The bus is nexus's own (PeerBusHost). A nova-bus child would hold the fleet's bus password.
        return immediate(make_refusal(tool_name == "nexus_bus_send" ? "send" : "", "", "bridge." + std::string(tool_name),
                                      caller.access_domain(), {}, std::string(tool_name) + ": this server has no bus"));
    }
    if (!is_nova_bridge_tool_name(tool_name)) {
        return immediate(make_refusal("", "", "bridge.unknown", caller.access_domain(), {},
                                      "POLICY REFUSED: unknown bridged tool '" + std::string(tool_name) + "'"));
    }

    // Who may call at all is said before what is wrong with the call: a sub-agent and the session's cairns, a play that
    // names secrets and who may hand them over.
    {
        std::string asked;
        (void)args.get_string("action", asked);
        const JsonValue* named = tool_name == "nexus_fleet" ? args.find("secrets") : nullptr;
        const bool names_secrets = named != nullptr && !(named->is_array() && named->array_val.empty());
        if (names_secrets || (tool_name == "nexus_cairn" && caller.is_child)) {
            const PolicyDecision may = policy.evaluate(PolicyQuery{caller, std::string(tool_name), asked, "", true, args});
            if (!may.allowed) {
                return immediate(make_refusal(asked, "", may.capability, may.domain, may.key_names, may.reason));
            }
        }
    }

    static const std::set<std::string_view> spoof = {
        "as", "actor", "from", "ai", "ai_name", "caller", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
        "is_child",
    };
    std::string why;
    if (!check_unknown_keys(args, allowed_bridge_keys_for_tool(tool_name), spoof, why)) {
        return immediate(make_refusal("", "", "bridge." + std::string(tool_name), caller.access_domain(), {}, why));
    }
    std::vector<std::string> secret_names;
    if (tool_name == "nexus_fleet" && !parse_fleet_secrets(args, secret_names, why)) {
        return immediate(make_refusal("", "nova-fleet", "bridge.nexus_fleet", caller.access_domain(), {}, why));
    }

    std::string action;
    if (const JsonValue* act_v = args.find("action"); act_v != nullptr) {
        if (!act_v->is_string() || has_ctrl_or_nul(act_v->string_val)) {
            return immediate(make_refusal("", "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                          std::string(tool_name) + ": action must be a valid string"));
        }
        action = act_v->string_val;
    }
    if (action.empty() && tool_name != "nexus_config") {
        return immediate(make_refusal("", "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                      std::string(tool_name) + ": missing required string field 'action'"));
    }

    if (is_spoof_cli_flag(action) || has_spoof_word_in_text(action)) {
        return immediate(make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                      "SEC REFUSED: caller identity flags (--as/--actor/--ai/--from/--caller) are server-pinned"));
    }

    std::vector<std::string> action_words;
    split_ws_words(action, action_words);

    // A helper's own limit: three hours when the call names none, else any length from one second up (v1.0.80
    // drivers/rpc/nexus_rpc/nova_tool.py:84, served.seconds). 0 is a look only for nexus_ssh run and wait.
    std::int64_t asked_s = 0;
    if (std::string why; !call_seconds(args, 10800, 1, asked_s, why)) {
        return immediate(make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {}, why));
    }
    const auto timeout_s = static_cast<std::uint64_t>(asked_s);

    auto parse_checked_string_array = [&](const char* key_name,
                                          std::vector<std::string>& out_vec,
                                          bool check_spoof_flags,
                                          std::size_t max_items,
                                          std::string& err_msg) -> bool {
        out_vec.clear();
        const JsonValue* av = args.find(key_name);
        if (av == nullptr) return true;
        if (!av->is_array()) {
            err_msg = std::string(tool_name) + ": " + key_name + " must be an array of strings";
            return false;
        }
        if (max_items > 0 && av->array_val.size() > max_items) {
            err_msg = std::string(tool_name) + ": " + key_name + " exceeds maximum item count";
            return false;
        }
        for (const auto& item : av->array_val) {
            if (!item.is_string() || has_nul(item.string_val) || item.string_val.size() > 65536u) {
                err_msg = std::string(tool_name) + ": " + key_name + " elements must be strings <= 64 KiB without NUL";
                return false;
            }
            if (check_spoof_flags && is_spoof_cli_flag(item.string_val)) {
                err_msg = "SEC REFUSED: caller identity flags (--as/--actor/--ai/--from/--caller) are server-pinned";
                return false;
            }
            out_vec.push_back(item.string_val);
        }
        return true;
    };

    // The app's own helper, looked for by its name: where the runner will take it from, which may be the login's own directory.
    const auto packaged = [&](const char* name) {
        return is_regular_executable(resolve_nova_bin_dir(dir, inherited_env, name) + "/" + name);
    };
    const std::string grants_path = tool_grants_path(dir.server_dir, inherited_env);
    const bool is_effective_admin = caller.is_admin && !caller.is_child;
    std::string ai_project_dir;
    if (dir.resolve_ai_project_dir) {
        ai_project_dir = dir.resolve_ai_project_dir(caller);
    }
    if (ai_project_dir.empty() && !dir.ai_work_root_base.empty() && !caller.ai_name.empty()) {
        ai_project_dir = dir.ai_work_root_base + "/" + caller.ai_name;
    }

    std::string session_notes_dir;
    NovaBridgeFinishKind finish_kind = NovaBridgeFinishKind::GenericHelper;
    std::string bin_name;
    std::vector<std::string> cli_argv;
    std::vector<std::string> extra_clean_env;
    std::vector<std::pair<std::string, std::string>> secret_env;
    std::vector<std::string> net_tcp_ports;
    std::string working_dir;
    std::vector<std::string> first_argv;
    std::string stdin_payload;
    std::function<std::string()> check_before_start;
    std::string policy_action = action;
    bool writes = false;

    if (tool_name == "nexus_tools") {
        static const std::set<std::string_view> kActions = {
            "catalog", "help", "plays", "show", "schema", "plan", "check", "probe",
        };
        static const std::set<std::string_view> kFamilies = {
            "bus", "cairn", "config", "fleet", "go-cache-clean", "reserve", "roadmap", "sandbox", "secrets", "sprint",
        };
        if (!kActions.count(action)) {
            return immediate(make_refusal(action, "nova-tools", "bridge.nexus_tools", caller.access_domain(), {},
                                          "nexus_tools: unknown action '" + action + "'"));
        }
        if (const JsonValue* fv = args.find("full"); fv != nullptr && !fv->is_bool()) {
            return immediate(make_refusal(action, "nova-tools", "bridge.nexus_tools", caller.access_domain(), {},
                                          "nexus_tools: full must be a boolean"));
        }
        std::string family, name_arg;
        if (const JsonValue* tv = args.find("tool"); tv != nullptr) {
            if (!tv->is_string() || !kFamilies.count(tv->string_val)) {
                return immediate(make_refusal(action, "nova-tools", "bridge.nexus_tools", caller.access_domain(), {},
                                              "nexus_tools: invalid tool family"));
            }
            family = tv->string_val;
        }
        if (const JsonValue* nv = args.find("name"); nv != nullptr) {
            if (!nv->is_string() || has_ctrl_or_nul(nv->string_val) ||
                is_spoof_cli_flag(nv->string_val) || has_spoof_word_in_text(nv->string_val)) {
                return immediate(make_refusal(action, "nova-tools", "bridge.nexus_tools", caller.access_domain(), {},
                                              "nexus_tools: invalid name"));
            }
            name_arg = nv->string_val;
        }
        if (packaged("nexus-tools")) {
            bin_name = "nexus-tools";
            finish_kind = NovaBridgeFinishKind::McpSidecarStderrOnFail;
            cli_argv = {"mcp-call"};
            stdin_payload = dump_json(strip_timeout_seconds_key(args));
        } else {
            PolicyQuery pq{caller, "nexus_tools", action, "nova-tools", false, args};
            const PolicyDecision dec = policy.evaluate(pq);
            if (!dec.allowed) {
                return immediate(make_refusal(action, "nova-tools", dec.capability, dec.domain, {}, dec.reason));
            }
            return immediate(make_ok(
                action, "nova-tools", dec.capability, dec.domain, {},
                "HostNovaBridge active: nova-bus, nova-cairn, nova-config, nova-fleet, nova-go-cache-clean, "
                "nova-reserve, nova-roadmap, nova-sandbox, nova-secrets, nova-sprint (caller " +
                caller.ai_name + (family.empty() ? "" : ", family=" + family) +
                (name_arg.empty() ? "" : ", name=" + name_arg) + ")"));
        }
    } else if (tool_name == "nexus_sprint") {
        // v1.0.80 tools/sprint/main.go: action (1-3 lowercase words), args (<=256), stdin (wake only), full (bool).
        // Places `--as <caller.ai_name>` AFTER args (except cold help/version), and connects to PG + Redis.
        bin_name = "nova-sprint";
        if (!match_sprint_verb(action)) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                          "\"" + action + "\" is not a nova-sprint verb: one to three lowercase words, as nova-sprint help lists them"));
        }
        const std::string& verb0 = action_words[0];
        if (verb0 == "run" || verb0 == "worker" || verb0 == "dash") {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                          "run, worker and dash are the server's services"));
        }
        if (const JsonValue* fv = args.find("full"); fv != nullptr && !fv->is_bool()) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                          "nexus_sprint: full must be a boolean"));
        }
        std::vector<std::string> extra_args;
        std::string arr_err;
        if (!parse_checked_string_array("args", extra_args, false, 256, arr_err)) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {}, arr_err));
        }
        for (const std::string& a : extra_args) {
            // v1's actingName (tools/sprint/main.go): an argument that is itself --as, in any spelling; not a word in one.
            const std::size_t dashes = a.find_first_not_of('-');
            if (dashes != 0 && dashes != std::string::npos && (a.size() == dashes + 2 || a[dashes + 2] == '=') &&
                (a[dashes] == 'a' || a[dashes] == 'A') && (a[dashes + 1] == 's' || a[dashes + 1] == 'S')) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                              "SEC REFUSED: --as is server-pinned: nexus adds your own name"));
            }
        }
        for (const std::string& a : extra_args) {
            if (a == "--") {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                              "-- is refused: nova-sprint's flags go anywhere in the arguments"));
            }
            std::size_t d = 0;
            while (d < a.size() && a[d] == '-') ++d;
            if (d > 0 && std::string_view(a).substr(d).rfind("internal", 0) == 0) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                              a + " is nova-sprint's own internal mode, not a verb"));
            }
        }
        if (const JsonValue* sv = args.find("stdin"); sv != nullptr) {
            if (!sv->is_string() || has_nul(sv->string_val) || sv->string_val.size() > 1048576u) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                              "nexus_sprint: stdin must be a string <= 1 MiB without NUL"));
            }
            if (action != "wake") {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                              "stdin is only for wake (the bus message it reads), not " + action));
            }
            stdin_payload = sv->string_val;
        }
        if (!is_effective_admin) {
            if (std::string why = confine_sprint_files(ai_project_dir, action, extra_args); !why.empty()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {}, "SEC REFUSED: " + why));
            }
        }
        if (is_effective_admin && !ai_project_dir.empty()) {
            bool takes_paths = false;  // every plain argument after a path flag is one too (--brief-file a b)
            for (std::string& a : extra_args) {
                const std::size_t d = a.find_first_not_of('-');
                if (d == 0 || d == std::string::npos) {
                    if (takes_paths && d == 0) a = from_project(ai_project_dir, a);
                    continue;
                }
                const std::size_t eq = a.find('=');
                const std::string flag = a.substr(d, eq == std::string::npos ? eq : eq - d);
                const bool path_flag = flag == "brief-file" || flag == "out" || flag == "file";
                takes_paths = path_flag && eq == std::string::npos;
                if (path_flag && eq != std::string::npos) a = a.substr(0, eq + 1) + from_project(ai_project_dir, a.substr(eq + 1));
            }
            const bool version = !extra_args.empty() && (extra_args[0] == "default" ||
                                                         extra_args[0].find_first_not_of("0123456789") == std::string::npos);
            if ((action == "policy set" || action == "restore" || (action == "policy check" && !version)) &&
                !extra_args.empty() && extra_args[0].rfind('-', 0) != 0) {
                extra_args[0] = from_project(ai_project_dir, extra_args[0]);
            }
        }
        const bool cold = action == "help" || action == "version";  // these open nothing
        cli_argv = action_words;
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        if (!cold) {
            cli_argv.emplace_back("--as");
            cli_argv.push_back(caller.ai_name);
        }
        if (!ai_project_dir.empty()) working_dir = ai_project_dir;
        extra_clean_env.push_back("NOVA_SPRINT_AS=" + caller.ai_name);
        extra_clean_env.emplace_back("NOVA_SPRINT_BUS_OWNER=nexus-server");
        policy_action = action;
        writes = (verb0 != "help" && verb0 != "version" && verb0 != "show" && verb0 != "queue" && verb0 != "read" && verb0 != "check" && verb0 != "next");
        push_unique_port(net_tcp_ports, sprint_port_from_env(inherited_env));
        push_unique_port(net_tcp_ports, pg_port_from_env(inherited_env));
        push_unique_port(net_tcp_ports, redis_port_from_env(inherited_env));
        // nova-sprint takes the store's address from NOVA_PG_DSN, puts its own user in it, and its own password.
        if (!cold) {
            push_redactable_env_secret(secret_env, inherited_env, "NOVA_PG_DSN");
            push_redactable_env_secret(secret_env, inherited_env, "NOVA_SPRINT_PG_PASSWORD");
            push_redactable_env_secret(secret_env, inherited_env, "NOVA_BUS_PASSWORD");
        }
    } else if (tool_name == "nexus_cairn") {
        // v1.0.80 tools/cairn/call.go: typed fields, zero network, --as omitted.
        static const std::set<std::string_view> kCairnActions = {
            "append", "receipt", "index", "search", "open", "stats", "check",
            "verify", "document-search", "self-talk", "version", "import",
        };
        if (!kCairnActions.count(action)) {
            return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {},
                                          "unknown note action \"" + action + "\""));
        }
        std::string entry, text, query, links;
        auto read_opt_str = [&](const char* k, std::string& dst, std::size_t max_len, bool check_spoof) -> bool {
            const JsonValue* v = args.find(k);
            if (v == nullptr) return true;
            if (!v->is_string() || has_nul(v->string_val) || v->string_val.size() > max_len) return false;
            if (check_spoof && is_spoof_cli_flag(v->string_val)) return false;
            dst = v->string_val;
            return true;
        };
        if (!read_opt_str("entry", entry, 256u, true) ||
            !read_opt_str("links", links, 32u, true) ||
            !read_opt_str("query", query, 16384u, true) ||
            !read_opt_str("text", text, 1048576u, false)) {
            return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {},
                                          "SEC REFUSED: invalid or spoofed nexus_cairn string argument"));
        }
        if (!links.empty() && links != "gate" && links != "info") {
            return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {},
                                          "nexus_cairn: links must be 'gate' or 'info'"));
        }
        int limit_val = -1;
        if (const JsonValue* lv = args.find("limit"); lv != nullptr) {
            if (!lv->is_int() || lv->int_val < 1 || lv->int_val > 100) {
                return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {},
                                              "nexus_cairn: limit must be an integer in 1..100"));
            }
            limit_val = static_cast<int>(lv->int_val);
        }
        std::vector<std::string> coverage, frontmatter, exclude, exempt;
        std::string arr_err;
        if (!parse_checked_string_array("coverage", coverage, true, 0, arr_err) ||
            !parse_checked_string_array("frontmatter", frontmatter, true, 0, arr_err) ||
            !parse_checked_string_array("exclude", exclude, true, 0, arr_err) ||
            !parse_checked_string_array("exempt", exempt, true, 0, arr_err)) {
            return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {}, arr_err));
        }
        if (const JsonValue* fv = args.find("files"); fv != nullptr) {
            if (!fv->is_object()) {
                return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {},
                                              "nexus_cairn: files must be an object mapping relative paths to Markdown text"));
            }
            for (const auto& [fk, fval] : fv->object_val) {
                if (fk.empty() || has_ctrl_or_nul(fk) || fk.front() == '/' || has_path_part(fk, "..") ||
                    is_spoof_cli_flag(fk) || !fval.is_string() || has_nul(fval.string_val)) {
                    return immediate(make_refusal(action, "nova-cairn", "bridge.nexus_cairn", caller.access_domain(), {},
                                                  "nexus_cairn: invalid files entry"));
                }
            }
        }

        std::string store_dir;
        // The AI's own store, beside its memory; never in its project when it has a memory of its own.
        const std::string own_store = dir.resolve_ai_cairns_dir ? dir.resolve_ai_cairns_dir(caller) : std::string();
        if (!own_store.empty()) {
            store_dir = own_store;
        } else if (!ai_project_dir.empty()) {
            store_dir = ai_project_dir + "/cairns";
        } else if (!dir.server_dir.empty()) {
            store_dir = dir.server_dir + "/cairns";
        } else {
            std::string h = find_env_val(inherited_env, "HOME");
            if (h.empty()) h = "/tmp";
            store_dir = h + "/.nexus/cairns";
        }
        std::string sess_id = caller.session_id.empty() ? std::string("notes") : "nexus-" + caller.session_id;
        for (char& ch : sess_id) {
            if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) {
                ch = '_';
            }
        }

        if (packaged("nexus-cairn")) {
            bin_name = "nexus-cairn";
            finish_kind = NovaBridgeFinishKind::McpSidecarStderrOnFail;
            cli_argv = {"mcp-call", store_dir, sess_id};
            // The store nexus kept for this session itself (v1 src/server/drivers.cpp:2898-2906, cairnPrevious): read beside
            // the AI's own, and copied into it by import.
            const std::string& id = caller.session_id;
            if (!dir.server_dir.empty() && !id.empty() && id.find_first_not_of("0123456789") == std::string::npos) {
                const std::string kept = dir.server_dir + "/cairn/" + id;
                std::error_code kept_ec;
                const auto there = std::filesystem::symlink_status(kept, kept_ec).type();
                // One that could not be looked at is named all the same, and its run is given no way to it: the helper says so
                // to a call that needs it, and to no other.
                if (there != std::filesystem::file_type::not_found) cli_argv.push_back(kept);
                if (there == std::filesystem::file_type::directory) session_notes_dir = kept;
            }
            stdin_payload = dump_json(strip_timeout_seconds_key(args));
        } else {
            bin_name = "nova-cairn";
            if (const JsonValue* fv = args.find("files"); fv != nullptr && fv->is_object() && !fv->object_val.empty()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_cairn", caller.access_domain(), {},
                                              "nexus_cairn: this server has no packaged nexus-cairn, so files is not served: "
                                              "it looks at the documents in the store alone"));
            }
            if ((action == "append" || action == "receipt") && entry.empty()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_cairn", caller.access_domain(), {},
                                              "nexus_cairn: " + action + " requires entry"));
            }
            if (action == "append" && (text.empty() || text.size() > 65536u)) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_cairn", caller.access_domain(), {},
                                              "note text must be between 1 and 65536 bytes"));
            }
            if (action == "search" && query.empty()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_cairn", caller.access_domain(), {},
                                              "provide search terms"));
            }
            if (action == "open") {
                cli_argv = {"open", "--store", store_dir, "--session", sess_id};
            } else if (action == "append") {
                first_argv = {"open", "--store", store_dir, "--session", sess_id};
                cli_argv = {"append", "--store", store_dir, "--session", sess_id, "--entry", entry, "--file", "-"};
                stdin_payload = text;
            } else if (action == "receipt") {
                cli_argv = {"receipt", "--store", store_dir, "--session", sess_id, "--entry", entry, "--text"};
            } else if (action == "index") {
                cli_argv = {"index", "--store", store_dir, "--session", sess_id};
                if (limit_val > 0) {
                    cli_argv.emplace_back("--max");
                    cli_argv.push_back(std::to_string(limit_val));
                }
            } else if (action == "search" || action == "document-search") {
                cli_argv = {"memory", "search", "--root", store_dir};
                for (const std::string& ex : exclude) { cli_argv.emplace_back("--exclude"); cli_argv.push_back(ex); }
                if (limit_val > 0) { cli_argv.emplace_back("--k"); cli_argv.push_back(std::to_string(limit_val)); }
                std::vector<std::string> qwords;
                split_ws_words(query, qwords);
                for (const std::string& w : qwords) {
                    if (w.front() == '-') {
                        return immediate(make_refusal(action, bin_name, "bridge.nexus_cairn", caller.access_domain(), {},
                                                      "nexus_cairn: a search word cannot begin with '-'"));
                    }
                }
                cli_argv.insert(cli_argv.end(), qwords.begin(), qwords.end());
            } else if (action == "check") {
                cli_argv = {"memory", "check", "--root", store_dir};
                for (const std::string& ex : exclude) { cli_argv.emplace_back("--exclude"); cli_argv.push_back(ex); }
                if (limit_val > 0) { cli_argv.emplace_back("--k"); cli_argv.push_back(std::to_string(limit_val)); }
                cli_argv.emplace_back("-");
                stdin_payload = text;
            } else if (action == "stats") {
                cli_argv = {"memory", "stats", "--root", store_dir};
                for (const std::string& ex : exclude) { cli_argv.emplace_back("--exclude"); cli_argv.push_back(ex); }
            } else if (action == "verify") {
                cli_argv = {"memory", "verify", "--root", store_dir, "--links", links.empty() ? "gate" : links};
                for (const std::string& c : coverage) { cli_argv.emplace_back("--coverage"); cli_argv.push_back(c); }
                for (const std::string& f : frontmatter) { cli_argv.emplace_back("--frontmatter"); cli_argv.push_back(f); }
                for (const std::string& ex : exclude) { cli_argv.emplace_back("--exclude"); cli_argv.push_back(ex); }
                for (const std::string& em : exempt) { cli_argv.emplace_back("--exempt"); cli_argv.push_back(em); }
            } else if (action == "self-talk") {
                cli_argv = {"self-talk", "-"};
                stdin_payload = text;
            } else if (action == "version") {
                cli_argv = {"version"};
            } else {
                cli_argv = {action, "--store", store_dir};
            }
        }
        if (!ai_project_dir.empty()) working_dir = ai_project_dir;
        policy_action = action;
        writes = (action == "open" || action == "append" || action == "import");
    } else if (tool_name == "nexus_config") {
        bin_name = "nova-config";
        std::vector<std::string> extra_args;
        std::string arr_err;
        if (!parse_checked_string_array("args", extra_args, true, 64, arr_err)) {
            return immediate(make_refusal("friend watch", bin_name, "bridge.nexus_config", caller.access_domain(), {}, arr_err));
        }
        for (const auto& arg : extra_args) {
            if (arg == "add" || arg == "set" || arg == "remove") writes = true;
            if (nova_config_server_flag(arg)) {
                return immediate(make_refusal("friend watch", bin_name, "bridge.nexus_config", caller.access_domain(), {},
                                              "nova-config: --pg, --actor and --output are set by nexus, never by an AI"));
            }
        }
        policy_action = "friend watch";
        cli_argv = {"friend", "watch", "--as", caller.ai_name};
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        push_unique_port(net_tcp_ports, pg_port_from_env(inherited_env));
        push_redactable_env_secret(secret_env, inherited_env, "NOVA_PG_DSN");
        push_redactable_env_secret(secret_env, inherited_env, "NOVA_PG_PASSWORD");
    } else if (tool_name == "nexus_fleet") {
        // v1.0.80 tools/nova/args.go fleetCommand: action, args, secrets, timeoutSeconds; NO --as.
        bin_name = "nova-fleet";
        finish_kind = NovaBridgeFinishKind::NovaExitPrefix;
        if (!match_fleet_verb_or_play(action)) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_fleet", caller.access_domain(), {},
                                          "nexus-nova: fleet: action: a nova-fleet verb or play name (plays, show, check, rented, up, help, or a play from plays)"));
        }
        std::vector<std::string> fleet_args;
        std::string arr_err;
        if (!parse_checked_string_array("args", fleet_args, true, 0, arr_err)) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_fleet", caller.access_domain(), {}, arr_err));
        }
        const bool ro = secret_names.empty() && read_only_fleet(action, fleet_args);
        writes = !ro;
        // Whose call it is decides (a sub-agent asks as its AI). What needs a credential is refused a sub-agent by the engine.
        if (writes && !caller.is_admin) {
            if (!tool_grants_allow(grants_path, caller.ai_name, "fleet.run")) {
                return immediate(make_refusal(
                    action, bin_name, "bridge.nexus_fleet", caller.access_domain(), {},
                    "only plays, show, check and help, with their own arguments, run without the admin mark; this call " +
                        capability_refusal(grants_path, caller.ai_name, "fleet.run")));
            }
            if (const std::string beyond = granted_play_shape(action, fleet_args); !beyond.empty()) {
                return immediate(make_refusal(
                    action, bin_name, "bridge.nexus_fleet", caller.access_domain(), {},
                    "fleet.run runs a play with --check, --diff and, after --, only -l/--limit, -t/--tags, --skip-tags, "
                    "--list-hosts, --list-tasks and -v; " + beyond +
                        " needs ais.json's admin mark (only the admin AI administers the fleet)"));
            }
            for (const std::string& sn : secret_names) {
                if (!play_reads_name(sn)) continue;
                return immediate(make_refusal(action, bin_name, "bridge.nexus_fleet", caller.access_domain(), {},
                                              "secrets: a play is not handed " + sn + ": its programs read that name; it needs "
                                              "ais.json's admin mark"));
            }
            if (!secret_names.empty() && !tool_grants_allow(grants_path, caller.ai_name, "secrets.exec")) {
                for (const std::string& sn : secret_names) {
                    if (!tool_grants_allow(grants_path, caller.ai_name, "secrets.exec-name." + sn)) {
                        return immediate(make_refusal(
                            action, bin_name, "bridge.nexus_fleet", caller.access_domain(), {},
                            "secrets: a play handed secrets " +
                                capability_refusal(grants_path, caller.ai_name, "secrets.exec")));
                    }
                }
            }
        }
        policy_action = action;
        if (is_effective_admin && fleet_reads_record(action)) fleet_files_from_project(ai_project_dir, fleet_args);
        cli_argv.push_back(action);
        cli_argv.insert(cli_argv.end(), fleet_args.begin(), fleet_args.end());
        extra_clean_env.emplace_back("GIT_NO_LAZY_FETCH=1");  // commit-guard reads the project's history, and fetches nothing
        extra_clean_env.emplace_back("TZ=UTC");
        push_unique_port(net_tcp_ports, "443");
        if (fleet_reads_record(action)) {
            push_unique_port(net_tcp_ports, pg_port_from_env(inherited_env));
            push_redactable_env_secret(secret_env, inherited_env, "NOVA_PG_DSN");
            push_redactable_env_secret(secret_env, inherited_env, "NOVA_PG_PASSWORD");
        }
    } else if (tool_name == "nexus_reserve") {
        // v1.0.80 tools/reserve: status, acquire, renew, release, set, run, sandbox; NO --as.
        static const std::set<std::string_view> kReserveActions = {
            "status", "acquire", "renew", "release", "set", "run", "sandbox",
        };
        if (!kReserveActions.count(action)) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                          "nexus_reserve: unknown action '" + action + "'"));
        }
        std::vector<std::string> run_argv;
        std::string arr_err;
        if (!parse_checked_string_array("argv", run_argv, false, 0, arr_err)) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {}, arr_err));
        }
        auto read_bounded_int = [&](const char* k, int lo, int hi, std::optional<int>& dst) -> bool {
            const JsonValue* v = args.find(k);
            if (v == nullptr) return true;
            if (!v->is_int() || v->int_val < lo || v->int_val > hi) return false;
            dst = static_cast<int>(v->int_val);
            return true;
        };
        std::optional<int> seconds_v, wait_v, slots_v, minutes_v;
        if (!read_bounded_int("seconds", 1, 7200, seconds_v) ||
            !read_bounded_int("waitSeconds", 0, 3600, wait_v) ||
            !read_bounded_int("slots", 1, 1024, slots_v) ||
            !read_bounded_int("minutes", 1, 120, minutes_v)) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                          "nexus_reserve: integer field out of bounds"));
        }
        if (const JsonValue* ev = args.find("exclusive"); ev != nullptr) {
            if (!ev->is_bool()) {
                return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                              "nexus_reserve: exclusive must be a boolean"));
            }
        }
        std::string lease_v;
        if (const JsonValue* lv = args.find("lease"); lv != nullptr) {
            if (!lv->is_string() || has_ctrl_or_nul(lv->string_val) ||
                is_spoof_cli_flag(lv->string_val) || has_spoof_word_in_text(lv->string_val)) {
                return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                              "nexus_reserve: invalid lease token"));
            }
            lease_v = lv->string_val;
        }
        if ((action == "run" || action == "sandbox") && run_argv.empty()) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                          "nexus_reserve: " + action + " requires non-empty argv"));
        }
        if ((action == "renew" || action == "release") && lease_v.empty()) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                          "nexus_reserve: " + action + " requires lease"));
        }
        if (action == "set" && !slots_v.has_value()) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                          "nexus_reserve: set requires slots"));
        }
        writes = (action != "status");
        if (action == "set" && !is_effective_admin &&
            !tool_grants_allow(grants_path, caller.ai_name, "reserve.set") &&
            !tool_grants_allow(grants_path, caller.ai_name, "fleet.run")) {
            return immediate(make_refusal(action, "nova-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                          capability_refusal(grants_path, caller.ai_name, "reserve.set")));
        }
        policy_action = action;

        // v1 runs its own nexus-reserve on the host, with a pool in the server's directory, which a seat's wall holds
        // shut: it needs the run the broker owns. Never nova-reserve in its place: that keeps its pool in the fleet's
        // Redis, so `run` would start the AI's command as a child of a process holding the bus password.
        return immediate(make_refusal(action, "nexus-reserve", "bridge.nexus_reserve", caller.access_domain(), {},
                                      "nexus_reserve: not in v2 yet"));
    } else if (tool_name == "nexus_sandbox") {
        // v1.0.80 tools/nova/args.go sandboxCommand: run, check, probe, help; NO --as.
        bin_name = packaged("nexus-sandbox") ? "nexus-sandbox" : "nova-sandbox";
        finish_kind = NovaBridgeFinishKind::NovaExitPrefix;
        std::string topic;
        if (const JsonValue* tpv = args.find("topic"); tpv != nullptr) {
            if (!tpv->is_string() || has_ctrl_or_nul(tpv->string_val) || tpv->string_val.size() > 65536u ||
                is_spoof_cli_flag(tpv->string_val) || has_spoof_word_in_text(tpv->string_val)) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                              "nexus-nova: sandbox: invalid topic"));
            }
            topic = tpv->string_val;
        }
        bool net_deny = false, gpu = false;
        if (const JsonValue* nd = args.find("netDeny"); nd != nullptr) {
            if (!nd->is_bool()) return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {}, "nexus-nova: sandbox: netDeny must be a boolean"));
            net_deny = nd->bool_val;
        }
        if (const JsonValue* gp = args.find("gpu"); gp != nullptr) {
            if (!gp->is_bool()) return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {}, "nexus-nova: sandbox: gpu must be a boolean"));
            gpu = gp->bool_val;
        }
        std::vector<std::string> reads, writes_dirs, net_allow, pass_env, run_argv;
        std::string arr_err;
        if (!parse_checked_string_array("read", reads, true, 0, arr_err) ||
            !parse_checked_string_array("write", writes_dirs, true, 0, arr_err) ||
            !parse_checked_string_array("netAllow", net_allow, true, 0, arr_err) ||
            !parse_checked_string_array("env", pass_env, true, 0, arr_err) ||
            !parse_checked_string_array("argv", run_argv, false, 0, arr_err)) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {}, arr_err));
        }
        const bool has_wall_opts = !reads.empty() || !writes_dirs.empty() || net_deny || !net_allow.empty() || gpu || !pass_env.empty();
        if (action == "check" || action == "probe" || action == "help") {
            if (has_wall_opts || !run_argv.empty() || (!topic.empty() && action != "help")) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                              "nexus-nova: sandbox: " + action + " takes no wall or argv (topic only with help)"));
            }
            cli_argv.push_back(action);
            if (!topic.empty()) cli_argv.push_back(topic);
            writes = false;
        } else if (action == "run") {
            if (run_argv.empty()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                              "nexus-nova: sandbox: run needs argv: the command and its arguments"));
            }
            if (!topic.empty()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                              "nexus-nova: sandbox: topic is only for help"));
            }
            if (reads.empty() && writes_dirs.empty()) {
                if (ai_project_dir.empty() || !std::filesystem::path(ai_project_dir).is_absolute()) {
                    return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                                  "nexus-nova: sandbox: run needs a directory to run in: give \"read\": [\"<a directory inside your wall, such as your work directory>\"]"));
                }
                reads.push_back(ai_project_dir);
            }
            for (const std::string& d : reads) {
                if (!std::filesystem::path(d).is_absolute() || has_path_part(d, "..")) {
                    return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                                  "nexus-nova: sandbox: read paths must be clean absolute directories"));
                }
                cli_argv.emplace_back("--read");
                cli_argv.push_back(d);
            }
            for (const std::string& d : writes_dirs) {
                if (!std::filesystem::path(d).is_absolute() || has_path_part(d, "..")) {
                    return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                                  "nexus-nova: sandbox: write paths must be clean absolute directories"));
                }
                cli_argv.emplace_back("--write");
                cli_argv.push_back(d);
            }
            if (net_deny) cli_argv.emplace_back("--net-deny");
            for (const std::string& h : net_allow) {
                cli_argv.emplace_back("--net-allow");
                cli_argv.push_back(h);
            }
            if (gpu) cli_argv.emplace_back("--gpu");
            for (const std::string& n : pass_env) {
                cli_argv.emplace_back("--env");
                cli_argv.push_back(n);
            }
            cli_argv.emplace_back("--");
            cli_argv.insert(cli_argv.end(), run_argv.begin(), run_argv.end());
            working_dir = !writes_dirs.empty() ? writes_dirs.front() : reads.front();
            writes = !writes_dirs.empty();
        } else {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_sandbox", caller.access_domain(), {},
                                          "nexus-nova: sandbox: action: run, check, probe or help"));
        }
        policy_action = action;
    } else if (tool_name == "nexus_roadmap") {
        // v1.0.80 tools/roadmap/call.go: example, render, check, help, version; NO --as, zero network.
        static const std::set<std::string_view> kRoadmapActions = {
            "example", "render", "check", "help", "version",
        };
        if (!kRoadmapActions.count(action)) {
            return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                          "unknown roadmap action"));
        }
        std::string topic, data_s, page_s, data_path, page_path, source_s;
        bool has_data = false, has_page = false, has_evidence = false;
        auto read_rm_str = [&](const char* k, std::string& dst, bool& present, std::size_t max_len, bool check_spoof) -> bool {
            present = false;
            const JsonValue* v = args.find(k);
            if (v == nullptr) return true;
            if (!v->is_string() || has_nul(v->string_val) || v->string_val.size() > max_len) return false;
            if (check_spoof && is_spoof_cli_flag(v->string_val)) return false;
            dst = v->string_val;
            present = true;
            return true;
        };
        bool dummy = false;
        if (!read_rm_str("topic", topic, dummy, 64u, true) ||
            !read_rm_str("data", data_s, has_data, 1048576u, false) ||
            !read_rm_str("page", page_s, has_page, 1048576u, false) ||
            !read_rm_str("dataPath", data_path, dummy, 4096u, true) ||
            !read_rm_str("pagePath", page_path, dummy, 4096u, true) ||
            !read_rm_str("source", source_s, dummy, 4096u, true)) {
            return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                          "SEC REFUSED: invalid or spoofed nexus_roadmap string argument"));
        }
        if (!topic.empty()) {
            if (action != "help") {
                return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                              "topic is only valid with help"));
            }
            if (topic != "example" && topic != "render" && topic != "check" && topic != "form") {
                return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                              "unknown roadmap help topic"));
            }
        }
        for (const std::string& relp : {data_path, page_path}) {
            if (!relp.empty() && (has_ctrl_or_nul(relp) || relp.front() == '/' || has_path_part(relp, ".."))) {
                return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                              "SEC REFUSED: roadmap paths must be relative to the caller project without '..'"));
            }
        }
        if (const JsonValue* ev = args.find("evidence"); ev != nullptr) {
            if (!ev->is_object()) {
                return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                              "nexus_roadmap: evidence must be an object mapping filenames to contents"));
            }
            has_evidence = !ev->object_val.empty();
            for (const auto& [ek, eval] : ev->object_val) {
                if (ek.empty() || has_ctrl_or_nul(ek) || ek.front() == '/' || has_path_part(ek, "..") ||
                    is_spoof_cli_flag(ek) || !eval.is_string() || has_nul(eval.string_val)) {
                    return immediate(make_refusal(action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                                                  "nexus_roadmap: invalid evidence entry"));
                }
            }
        }

        if (packaged("nexus-roadmap")) {
            bin_name = "nexus-roadmap";
            finish_kind = NovaBridgeFinishKind::McpSidecarStderrOnFail;
            cli_argv = {"mcp-call"};
            if (!ai_project_dir.empty()) cli_argv.push_back(ai_project_dir);
            stdin_payload = dump_json(strip_timeout_seconds_key(args));
        } else {
            bin_name = "nova-roadmap";
            // nova-roadmap works on the project's files: it takes no text and has no way to answer with a page's.
            if (has_data || has_page || has_evidence || action == "example" || (action == "render" && page_path.empty()) ||
                !source_s.empty()) {
                return immediate(make_refusal(
                    action, "nova-roadmap", "bridge.nexus_roadmap", caller.access_domain(), {},
                    "nexus_roadmap: this server has no packaged nexus-roadmap, so it answers only render with dataPath and "
                    "pagePath, check with dataPath, help and version; data, page, evidence and source are not served"));
            }
            cli_argv.push_back(action);
            if (!topic.empty()) cli_argv.push_back(topic);
            if (!data_path.empty()) { cli_argv.emplace_back("--file"); cli_argv.push_back(data_path); }
            if (!page_path.empty()) { cli_argv.emplace_back("--out"); cli_argv.push_back(page_path); }
        }
        if (!ai_project_dir.empty()) working_dir = ai_project_dir;
        policy_action = action;
        writes = (action == "render" && !page_path.empty());
    } else if (tool_name == "nexus_go_cache_clean") {
        // v1.0.80 tools/nova/args.go cacheCommand: action (clean|dry-run), cache (required Go build cache),
        // ageMinutes, pressedMinutes, warnPercent, timeoutSeconds; settings passed via DISK_CLEAN_* env, NO --as.
        bin_name = "nova-go-cache-clean";
        finish_kind = NovaBridgeFinishKind::NovaExitPrefix;
        if (action != "clean" && action != "dry-run") {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_go_cache_clean", caller.access_domain(), {},
                                          "nexus-nova: go-cache-clean: action: clean, or dry-run to remove nothing and say WOULD"));
        }
        std::string raw_cache;
        if (const JsonValue* cv = args.find("cache"); cv != nullptr) {
            if (!cv->is_string()) {
                return immediate(make_refusal(action, bin_name, "bridge.nexus_go_cache_clean", caller.access_domain(), {},
                                              "nexus-nova: go-cache-clean: cache must be a string"));
            }
            raw_cache = cv->string_val;
        }
        if (raw_cache.empty()) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_go_cache_clean", caller.access_domain(), {},
                                          "nexus-nova: go-cache-clean: cache: the Go build cache to trim, as `go env GOCACHE` prints it"));
        }
        if (has_ctrl_or_nul(raw_cache) || raw_cache.size() > 65536u ||
            is_spoof_cli_flag(raw_cache) || has_spoof_word_in_text(raw_cache)) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_go_cache_clean", caller.access_domain(), {},
                                          "SEC REFUSED: invalid or spoofed cache path"));
        }
        std::string clean_cache;
        if (!std::filesystem::path(raw_cache).is_absolute()) {
            return immediate(make_refusal(action, bin_name, "bridge.nexus_go_cache_clean", caller.access_domain(), {},
                                          "Exit 2\n" + not_a_go_cache(raw_cache) + "\n"));
        }
        clean_cache = std::filesystem::path(raw_cache).lexically_normal().generic_string();
        while (clean_cache.size() > 1 && clean_cache.back() == '/') clean_cache.pop_back();
        // Whether it is a Go cache is read from files the AI chose, which can block: on the worker, before the start.
        check_before_start = [raw_cache]() -> std::string {
            const std::string err = validate_go_build_cache_dir(raw_cache);
            return err.empty() ? std::string() : "Exit 2\n" + err + "\n";
        };
        extra_clean_env.push_back("DISK_CLEAN_CACHE=" + clean_cache);
        if (action == "dry-run") {
            extra_clean_env.emplace_back("DISK_CLEAN_DRY=1");
        }
        for (const auto& [jkey, ekey, maxv] : std::array<std::tuple<const char*, const char*, std::int64_t>, 3>{{
                 {"ageMinutes", "DISK_CLEAN_AGE_MIN", INT64_MAX},
                 {"pressedMinutes", "DISK_CLEAN_PRESSED_MIN", INT64_MAX},
                 {"warnPercent", "DISK_WARN_PCT", 100},
             }}) {
            if (const JsonValue* iv = args.find(jkey); iv != nullptr) {
                if (!iv->is_int() || iv->int_val < 0 || iv->int_val > maxv) {
                    return immediate(make_refusal(action, bin_name, "bridge.nexus_go_cache_clean", caller.access_domain(), {},
                                                  std::string("nexus-nova: go-cache-clean: ") + ekey + ": invalid integer"));
                }
                extra_clean_env.push_back(std::string(ekey) + "=" + std::to_string(iv->int_val));
            }
        }
        extra_clean_env.emplace_back("TZ=UTC");
        policy_action = action;
        writes = (action == "clean");
    } else {
        return immediate(make_refusal(action, "", "bridge.unknown", caller.access_domain(), {},
                                      "POLICY REFUSED: unknown bridged tool '" + std::string(tool_name) + "'"));
    }

    PolicyQuery pq{caller, std::string(tool_name), policy_action, bin_name, writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) {
        return immediate(make_refusal(policy_action, bin_name, dec.capability, dec.domain, dec.key_names, dec.reason));
    }

    // nexus_fleet secrets: each named value in the play's environment; whoever runs it gives its output back with each
    // as <NAME>. A sub-agent's play is handed none (engine.cpp, async_nova_bridge) and is told so before the store is
    // read: the answer is the same whether a name is there or not.
    if (!secret_names.empty() && caller.is_child) {
        for (auto& kv : secret_env) wipe_secret(kv.second);
        return immediate(make_refusal(policy_action, bin_name, dec.capability, dec.domain, secret_names,
                                      std::string(tool_name) + ": a sub-agent's play is handed no secrets"));
    }
    if (!secret_names.empty()) {
        std::vector<std::pair<std::string, std::string>> handed;
        std::string missing;
        if (!read_handed_secrets(caller, dir, secret_names, redactor, handed, missing)) {
            for (auto& kv : secret_env) wipe_secret(kv.second);
            return immediate(make_refusal(policy_action, bin_name, dec.capability, dec.domain, secret_names,
                                          "secrets: not in the store: " + missing));
        }
        for (auto& kv : handed) secret_env.push_back(std::move(kv));
    }

    NovaBridgePreparedCall prep;
    prep.finish_kind = finish_kind;
    prep.helper_name = bin_name;
    prep.explicit_program_path = resolve_nova_bin_dir(dir, inherited_env, bin_name) + "/" + bin_name;
    prep.working_directory = std::move(working_dir);
    prep.argv_after_bin = std::move(cli_argv);
    prep.first_argv = std::move(first_argv);
    prep.session_notes_dir = std::move(session_notes_dir);
    // As v1's sandboxEnv (tools/nova/main.go): a sandbox run is the AI's own command, so it gets no NOVA_* setting.
    prep.clean_env = tool_name == "nexus_sandbox" ? minimal_safe_env(inherited_env)
                                                  : clean_nova_bridge_env(inherited_env, caller);
    for (std::string& kv : extra_clean_env) prep.clean_env.push_back(std::move(kv));
    prep.secret_env = std::move(secret_env);
    prep.net_tcp_ports = std::move(net_tcp_ports);
    prep.stdin_data = std::move(stdin_payload);
    prep.check_before_start = std::move(check_before_start);
    prep.timeout_seconds = timeout_s;
    prep.capability = dec.capability;
    prep.target = bin_name;
    prep.action = policy_action;
    prep.domain = dec.domain;
    prep.key_names = dec.key_names;
    return prep;
}

BrokerInfraResult finish_nova_bridge_call(const NovaBridgePreparedCall& prepared, const CommandOutput& out) {
    if (prepared.has_immediate) return prepared.immediate;

    if (prepared.finish_kind == NovaBridgeFinishKind::LocalConfigSidecar) {
        const bool ok = out.spawn_error.empty() && !out.timed_out && out.exit_code == 0;
        std::string text = out.stdout_text;
        if (!ok) {
            if (!out.spawn_error.empty()) text = "nexus_config: could not start the configured helper";
            else if (out.timed_out) text = "nexus_config: helper timed out after 15 seconds";
            else if (!out.stderr_text.empty()) text = out.stderr_text;
            while (!text.empty() && text.back() == '\n') text.pop_back();
        }
        if (text.empty() && !ok) text = "nexus_config: helper exited with status " + std::to_string(out.exit_code);
        return BrokerInfraResult{ok, false, text, prepared.capability, prepared.target, prepared.action,
                                 prepared.domain, prepared.key_names};
    }

    if (prepared.finish_kind == NovaBridgeFinishKind::McpSidecarStderrOnFail) {
        if (!out.spawn_error.empty()) {
            return BrokerInfraResult{false, false, "NOVA BRIDGE ERROR (" + prepared.target + "): " + out.spawn_error,
                                     prepared.capability, prepared.target, prepared.action,
                                     prepared.domain, prepared.key_names};
        }
        if (out.timed_out) {
            return BrokerInfraResult{false, false,
                                     "Timed out after " + std::to_string(prepared.timeout_seconds) +
                                         " s (the limit), killed: " + prepared.helper_name + " did not answer in time.",
                                     prepared.capability, prepared.target, prepared.action,
                                     prepared.domain, prepared.key_names};
        }
        const bool ok = (out.exit_code == 0);
        std::string text = ok ? out.stdout_text : (!out.stderr_text.empty() ? out.stderr_text : out.stdout_text);
        if (!ok) {
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.erase(text.begin());
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
        }
        return BrokerInfraResult{ok, false, text, prepared.capability, prepared.target, prepared.action,
                                 prepared.domain, prepared.key_names};
    }

    if (prepared.finish_kind == NovaBridgeFinishKind::NovaExitPrefix) {
        // check_before_start's refusal is the answer v1's helper gave, its "Exit <n>" line with it; nothing started.
        if (out.spawn_error.rfind("Exit ", 0) == 0) {
            return BrokerInfraResult{false, false, out.spawn_error, prepared.capability, prepared.target,
                                     prepared.action, prepared.domain, prepared.key_names};
        }
        if (!out.spawn_error.empty()) {
            return BrokerInfraResult{false, false, "NOVA BRIDGE ERROR (" + prepared.target + "): " + out.spawn_error,
                                     prepared.capability, prepared.target, prepared.action,
                                     prepared.domain, prepared.key_names};
        }
        if (out.timed_out) {
            std::string tool_short = "tool";
            if (prepared.helper_name == "nova-fleet") tool_short = "fleet";
            else if (prepared.helper_name == "nova-go-cache-clean") tool_short = "go-cache-clean";
            else if (prepared.helper_name == "nova-sandbox" || prepared.helper_name == "nexus-sandbox") tool_short = "sandbox";
            std::string text = "Exit timeout\nTimed out after " + std::to_string(prepared.timeout_seconds) +
                               " s (the limit), killed: nexus-nova " + tool_short +
                               " was ended when its timeoutSeconds ran out. Run it again with a higher timeoutSeconds "
                               "(any length; there is no upper limit).\n";
            return BrokerInfraResult{false, false, std::move(text), prepared.capability, prepared.target,
                                     prepared.action, prepared.domain, prepared.key_names};
        }
        std::string body = out.stdout_text;
        if (!out.stderr_text.empty()) {
            if (!body.empty() && body.back() != '\n') body.push_back('\n');
            body += out.stderr_text;
        }
        return BrokerInfraResult{out.exit_code == 0, false,
                                 "Exit " + std::to_string(out.exit_code) + "\n" + body,
                                 prepared.capability, prepared.target, prepared.action,
                                 prepared.domain, prepared.key_names};
    }

    if (prepared.finish_kind == NovaBridgeFinishKind::RegistryConfig) {
        const NovaConfigPlan& plan = prepared.registry_plan;
        auto mask_private = [&](std::string text) {
            for (const auto& entry : plan.env) {
                const std::size_t eq = entry.find('=');
                if (eq == std::string::npos) continue;
                const std::string_view key(entry.data(), eq);
                if (key != "NOVA_PG_PASSWORD" && key != "NOVA_PG_DSN") continue;
                const std::string value = entry.substr(eq + 1);
                const std::string quoted = dump_json(JsonValue::make_string(value));
                const std::string marker = key == "NOVA_PG_PASSWORD" ? "<NOVA_PG_CONFIG_PASSWORD>" : "<NOVA_PG_DSN>";
                const std::string escaped = quoted.substr(1, quoted.size() - 2);
                for (const auto& literal : {escaped, escaped == value ? std::string{} : value}) {
                    if (literal.empty()) continue;
                    for (std::size_t at = 0; (at = text.find(literal, at)) != std::string::npos; at += marker.size()) {
                        text.replace(at, literal.size(), marker);
                    }
                }
            }
            const std::string stream_marker = "<NOVA_PG_PASSWORD>";
            const std::string v1_marker = "<NOVA_PG_CONFIG_PASSWORD>";
            for (std::size_t at = 0; (at = text.find(stream_marker, at)) != std::string::npos; at += v1_marker.size()) {
                text.replace(at, stream_marker.size(), v1_marker);
            }
            return text;
        };
        if (!out.spawn_error.empty()) {
            return BrokerInfraResult{false, false,
                                     "NOVA BRIDGE ERROR (" + prepared.target + "): " + mask_private(out.spawn_error),
                                     prepared.capability, prepared.target, prepared.action,
                                     prepared.domain, prepared.key_names};
        }
        if (out.timed_out) {
            return BrokerInfraResult{false, false,
                                     "Timed out after " + std::to_string(prepared.timeout_seconds) +
                                         " s (the limit), killed: nova-config did not answer",
                                     prepared.capability, prepared.target, prepared.action,
                                     prepared.domain, prepared.key_names};
        }
        // Only stdout is shaped: an inventory's JSON is nova-config's standard output.
        bool ok = out.exit_code == 0;
        std::string text = finish_nova_config_output(plan, mask_private(out.stdout_text), ok);
        if (!out.stderr_text.empty()) {
            if (!text.empty() && text.back() != '\n') text.push_back('\n');
            text += nova_config_hints(mask_private(out.stderr_text));
        }
        // An error is said as v1 said it (tools/secrets/mcp.go): its trailing newlines trimmed.
        if (!ok) {
            while (!text.empty() && text.back() == '\n') text.pop_back();
        }
        return BrokerInfraResult{ok, false, text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
                                 prepared.capability, prepared.target, prepared.action,
                                 prepared.domain, prepared.key_names};
    }

    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "NOVA BRIDGE ERROR (" + prepared.target + "): " + out.spawn_error,
                                 prepared.capability, prepared.target, prepared.action,
                                 prepared.domain, prepared.key_names};
    }
    if (out.timed_out) {
        std::string text = "Timed out after " + std::to_string(prepared.timeout_seconds) + " s";
        std::string tail = out.stdout_text;
        if (!out.stderr_text.empty()) {
            if (!tail.empty() && tail.back() != '\n') tail.push_back('\n');
            tail += out.stderr_text;
        }
        if (!tail.empty()) {
            text.push_back('\n');
            text += tail;
        }
        return BrokerInfraResult{false, false, text, prepared.capability, prepared.target, prepared.action,
                                 prepared.domain, prepared.key_names};
    }
    std::string text = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!text.empty() && text.back() != '\n') text.push_back('\n');
        text += out.stderr_text;
    }
    return BrokerInfraResult{out.exit_code == 0, false,
                             text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
                             prepared.capability, prepared.target, prepared.action,
                             prepared.domain, prepared.key_names};
}

BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env, SecretRedactor* redactor) {
    NovaBridgePreparedCall prep =
        prepare_nova_bridge_call(caller, tool_name, args, policy, dir, inherited_env, redactor);
    if (prep.has_immediate) return prep.immediate;

    if (prep.check_before_start) {
        if (const std::string why = prep.check_before_start(); !why.empty()) {
            return make_refusal(prep.action, prep.target, prep.capability, prep.domain, prep.key_names, why);
        }
    }
    CommandSpec spec;
    spec.program = prep.explicit_program_path;
    spec.cwd = prep.working_directory;
    if (!prep.first_argv.empty()) {
        CommandSpec first = spec;
        first.argv.push_back(first.program);
        first.argv.insert(first.argv.end(), prep.first_argv.begin(), prep.first_argv.end());
        first.env = prep.clean_env;
        (void)runner.run(first, 60, {});
    }
    spec.argv.push_back(spec.program);
    spec.argv.insert(spec.argv.end(), prep.argv_after_bin.begin(), prep.argv_after_bin.end());
    spec.env = prep.clean_env;
    for (const auto& [k, v] : prep.secret_env) {
        spec.env.push_back(k + "=" + v);
    }
    const int runner_timeout = prep.timeout_seconds == 0
        ? 0
        : (prep.timeout_seconds > static_cast<std::uint64_t>(INT_MAX)
               ? INT_MAX
               : static_cast<int>(prep.timeout_seconds));
    CommandOutput out = runner.run(spec, runner_timeout, prep.stdin_data);
    for (std::string& e : spec.env) wipe_secret(e);
    if (tool_name == "nexus_fleet" && !prep.secret_env.empty()) {
        // This runner gives its output unmasked. A stream cut at its cap may end in the first bytes of a value, which
        // masking cannot recognise: once masked (so a whole value at the end is already its mark), that tail is dropped.
        for (std::string* stream : {&out.stdout_text, &out.stderr_text, &out.spawn_error}) {
            const bool cut = stream->size() >= kHostRunnerMaxCapture;
            std::string masked = mask_handed_secrets(*stream, prep.secret_env);
            wipe_secret(*stream);
            *stream = std::move(masked);
            if (cut) drop_cut_value_tail(*stream, prep.secret_env);
        }
    }
    for (auto& [k, v] : prep.secret_env) wipe_secret(v);
    return finish_nova_bridge_call(prep, out);
}

}  // namespace nexus::app::broker
