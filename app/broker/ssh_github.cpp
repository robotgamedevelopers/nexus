// nexus application, layer A7: nexus_own, PQ nexus_ssh, SEC-02 nexus_github, scoped nexus_secrets, and HostNovaBridge.
#include "app/broker/ssh_github.h"
#include "app/broker/ssh_login.h"
#include "core/platform/platform.h"
#include "app/broker/confined_io.h"
#include "app/broker/registry_tool.h"
#include "app/broker/ssh_fleet.h"
#include "app/broker/ssh_job.h"

#include <algorithm>
#include <atomic>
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

std::string resolve_nova_bin_dir(const BrokerDirectory& dir, const std::vector<std::string>& inherited) {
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

bool is_spoof_cli_flag(std::string_view arg) {
    std::string low(arg);
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return low == "--as" || low == "-as" || low.rfind("--as=", 0) == 0 || low.rfind("-as=", 0) == 0 ||
           low == "--from" || low.rfind("--from=", 0) == 0 || low == "--caller" || low.rfind("--caller=", 0) == 0 ||
           low == "--ai" || low.rfind("--ai=", 0) == 0;
}

}  // namespace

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
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_seconds <= 0 ? 120 : timeout_seconds);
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
        if (std::chrono::steady_clock::now() >= deadline) {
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

bool OwnedWorkLedger::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                              const std::string& how_to_stop, std::string& out_id, std::string& why) {
    out_id.clear();
    why.clear();
    if (ai_name.empty()) { why = "empty caller ai"; return false; }
    if (what.empty() || what.size() > 200) { why = "what must be 1 to 200 bytes"; return false; }
    if (!valid_until(until)) { why = "until must match +<N>m/+<N>h or UTC YYYY-MM-DDTHH:MM:SSZ"; return false; }
    if (how_to_stop.size() > 400) { why = "how_to_stop must be at most 400 bytes"; return false; }
    std::lock_guard<std::mutex> lock(mu_);
    constexpr std::size_t kMaxOwnedPerAi = 32;  // v1.0.80's (src/sync/ledger.h kMaxOwnedPerAI), and its words
    const auto held = static_cast<std::size_t>(std::count_if(
        items_.begin(), items_.end(), [&](const OwnedWorkItem& item) { return item.ai_name == ai_name; }));
    if (held >= kMaxOwnedPerAi) {
        why = "You hold " + std::to_string(held) + " declarations, the most there may be; release one first (nexus_own "
              "list shows them).";
        return false;
    }
    out_id = "own-" + std::to_string(++next_id_);
    items_.push_back(OwnedWorkItem{out_id, ai_name, what, until, how_to_stop});
    return true;
}

bool OwnedWorkLedger::release(const std::string& ai_name, const std::string& id, std::string& why) {
    why.clear();
    if (id.rfind("own-", 0) != 0) { why = "id must match own-<n>"; return false; }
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
        if (!ledger.declare(caller.ai_name, what, until, how, id, why)) {
            return make_refusal(action, "", "own.declare", caller.access_domain(), {}, "REFUSED: " + why);
        }
        return make_ok(action, id, "own.declare", caller.access_domain(), {}, "Declared " + id + ": " + what);
    }
    if (action == "release") {
        std::string id;
        args.get_string("id", id);
        if (!ledger.release(caller.ai_name, id, why)) return make_refusal(action, id, "own.release", caller.access_domain(), {}, why);
        return make_ok(action, id, "own.release", caller.access_domain(), {}, "Released " + id);
    }
    if (action == "list") {
        const auto items = ledger.list(caller.ai_name);
        std::string txt = "In flight for " + caller.ai_name + (items.empty() ? ": (none)" : ":\n");
        for (const auto& it : items) {
            txt += "- " + it.id + ": " + it.what;
            if (!it.until.empty()) txt += " (until " + it.until + ")";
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
                                          ssh_copy_fence_for(dir, caller))) {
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
                              std::string& why) {
    JsonValue args = JsonValue::make_object();
    JsonValue list = JsonValue::make_array();
    for (const char* a : {"machine", "list", "--json"}) list.array_val.push_back(JsonValue::make_string(a));
    args.set("args", std::move(list));
    // A read: every AI may make it, so no grant is ever looked up.
    const GrantCheck no_grants = [](const std::string&, const std::string&) { return false; };
    const NovaConfigPlan plan = plan_registry_call(caller, args, no_grants, std::string(), inherited_env);
    if (!plan.ok) {
        why = plan.refusal;
        return false;
    }
    spec = CommandSpec{};
    spec.program = resolve_nova_bin_dir(dir, inherited_env) + "/nova-config";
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

BrokerInfraResult finish_ssh(const CallerContext& caller, const BrokerRunPlan& plan, const CommandOutput& out,
                             OwnedWorkLedger& ledger) {
    const std::string& action = plan.action;
    const std::string& host = plan.target;
    if (action == "login") return finish_ssh_login(plan, out);
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "SSH ERROR: " + out.spawn_error, plan.capability, host, action, plan.domain, plan.key_names};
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
        // v1 job_reply, and v1 _record_ssh_ledger: a run the machine may still be running is declared in the caller's
        // ledger until a wait finds it ended.
        const ssh_job::JobReply r = ssh_job::job_reply(
            host, plan.ssh_job, plan.timeout_seconds,
            out.timed_out ? std::optional<int>() : std::optional<int>(out.exit_code), body, out.truncated);
        if (action == "run" && r.said == "running") {
            std::string own_id, own_err;
            if (ledger.declare(caller.ai_name, ssh_job::job_what(host, plan.ssh_job, plan.ssh_command), "",
                               "nexus_ssh action wait, host " + host + ", job " + plan.ssh_job, own_id, own_err)) {
                ledger.link_ssh_job(caller.ai_name, host, plan.ssh_job, own_id);
            }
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
        if (!item.is_string() || item.string_val.empty() || has_nul(item.string_val)) {
            return refused_plan(make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: every arg must be a non-empty string"));
        }
        gh_args.push_back(item.string_val);
    }
    std::int64_t seconds = 0;
    if (!call_seconds(args, kGithubDefaultSeconds, 1, seconds, why)) {
        return refused_plan(make_refusal(gh_args[0], "", "github", caller.access_domain(), {}, "nexus_github: " + why));
    }

    std::string repo;
    bool writes = false;
    if (const std::string floor_err = github_security_floor(gh_args, repo, writes); !floor_err.empty()) {
        return refused_plan(make_refusal(gh_args[0], repo, "github." + gh_args[0], caller.access_domain(), {}, floor_err));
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
    // The token gh reads (GH_TOKEN), from the vault secret dir.github_secret_name: put in gh's environment by the
    // runner after its plan, never in argv or in this plan, and redacted from what gh prints.
    if (!dir.github_secret_name.empty()) plan.secret_env.emplace_back("GH_TOKEN", dir.github_secret_name);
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
    return plan;
}

BrokerInfraResult finish_github(const BrokerRunPlan& plan, const CommandOutput& out) {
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
    return BrokerInfraResult{out.exit_code == 0, false,
                             text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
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

// v1's one fixed error for a vault verb that did not succeed (tools/secrets/mcp.go).
static const char* const kVaultOperationFailed = "vault operation failed";

static bool ascii_iequals(const std::string& a, const char* b) {
    std::size_t i = 0;
    for (; i < a.size() && b[i] != '\0'; ++i) {
        char c = a[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != b[i]) return false;
    }
    return i == a.size() && b[i] == '\0';
}

static bool lower_alnum(const std::string& s, std::size_t from) {
    for (std::size_t i = from; i < s.size(); ++i) {
        const char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

// v1's envName: ^[A-Za-z_][A-Za-z0-9_]*$
static bool env_name(const std::string& s) {
    if (s.empty()) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
        if (!alpha && !(i > 0 && c >= '0' && c <= '9')) return false;
    }
    return true;
}

// nova-secrets' seatName (^[A-Za-z0-9_-]+$), and never a leading '-', so a seat is never read as a flag.
static bool seat_name(const std::string& s) {
    if (s.empty() || s[0] == '-') return false;
    for (const char c : s) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return true;
}

// v1's agePub: ^age1(pq1[0-9a-z]{1952}|[0-9a-z]{58})$
static bool age_public_key(const std::string& s) {
    if (s.rfind("age1", 0) != 0) return false;
    if (s.size() == 4 + 3 + 1952 && s.compare(4, 3, "pq1") == 0) return lower_alnum(s, 7);
    return s.size() == 4 + 58 && lower_alnum(s, 4);
}

// The public shape of one `nova-secrets seat list` line: "<seat> file=yes|no rule=yes|no", the seat as nova-secrets
// names one (letters, digits, - and _). Anything else is dropped; "None." when nothing is left.
static std::string seat_list_public_lines(const std::string& raw) {
    std::string public_text;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t end = raw.find('\n', pos);
        if (end == std::string::npos) end = raw.size();
        const std::string line = raw.substr(pos, end - pos);
        pos = end + 1;
        const std::size_t sp = line.find(' ');
        if (sp == 0 || sp == std::string::npos || sp > 64) continue;
        bool seat_ok = true;
        for (std::size_t i = 0; i < sp; ++i) {
            const char c = line[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) {
                seat_ok = false;
                break;
            }
        }
        const std::string rest = line.substr(sp);
        if (!seat_ok || (rest != " file=yes rule=yes" && rest != " file=yes rule=no" && rest != " file=no rule=yes" &&
                         rest != " file=no rule=no")) {
            continue;
        }
        if (!public_text.empty()) public_text.push_back('\n');
        public_text += line;
    }
    return public_text.empty() ? "None." : public_text;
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
        return make_ok(action, "", dec.capability, dec.domain, {},
                       dir.known_secret_names.empty() ? "(no configured secret names)" : join_strings(dir.known_secret_names, "\n"));
    }

    if (action == "exec") {
        const JsonValue* cmd_val = args.find("command");
        if (cmd_val == nullptr || !cmd_val->is_array() || cmd_val->array_val.empty()) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: non-empty command array required");
        }
        std::vector<std::string> argv;
        for (const auto& item : cmd_val->array_val) {
            if (!item.is_string() || item.string_val.empty() || has_nul(item.string_val)) {
                return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: invalid command element");
            }
            argv.push_back(item.string_val);
        }
        std::vector<std::string> only;
        const JsonValue* ov = args.find("only");
        if (ov == nullptr || !ov->is_array() || ov->array_val.empty()) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: non-empty only array of secret names required");
        }
        for (const auto& s : ov->array_val) {
            if (!s.is_string() || !valid_secret_name(s.string_val)) {
                return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: invalid secret name in only");
            }
            only.push_back(s.string_val);
        }
        int timeout_s = 120;
        if (const JsonValue* tv = args.find("timeoutSeconds")) {
            if (!tv->is_int() || tv->int_val < 1 || tv->int_val > 3600) {
                return make_refusal(action, target, dec.capability, dec.domain, {}, "nexus_secrets exec: timeoutSeconds must be 1..3600");
            }
            timeout_s = static_cast<int>(tv->int_val);
        }

        std::string raw_cwd, resolved_cwd;
        args.get_string("cwd", raw_cwd);
        if (!validate_secrets_exec_target(argv[0], raw_cwd, dir.allowed_workspace_roots, resolved_cwd, why)) {
            return make_refusal(action, target, dec.capability, dec.domain, {}, why);
        }

        CommandSpec spec;
        spec.program = argv[0];
        spec.argv = std::move(argv);
        spec.cwd = std::move(resolved_cwd);
        // F9: Scrub inherited broker environment down to safe minimal PATH/HOME/LANG + ONLY secrets named in `only`.
        spec.env = minimal_safe_env(inherited_env);
        spec.env.push_back("NEXUS_SECRETS_ONLY=" + join_strings(only, ","));
        for (const std::string& sec_name : only) {
            const auto it = dir.raw_secrets_for_tests.find(sec_name);
            if (it != dir.raw_secrets_for_tests.end() && !has_nul(it->second)) {
                if (redactor != nullptr) redactor->register_secret(it->second);
                spec.env.push_back(sec_name + "=" + it->second);
            }
        }

        const CommandOutput out = runner.run(spec, timeout_s, {});
        if (!out.spawn_error.empty()) {
            return BrokerInfraResult{false, false, "SECRETS EXEC ERROR: " + out.spawn_error, dec.capability, target,
                                     action, dec.domain, only};
        }
        std::string body = out.stdout_text;
        if (!out.stderr_text.empty()) {
            if (!body.empty() && body.back() != '\n') body.push_back('\n');
            body += out.stderr_text;
        }
        if (!body.empty() && body.back() != '\n') body.push_back('\n');
        body += "SECRETS EXEC EXIT " + std::to_string(out.exit_code);
        return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false, body, dec.capability, target, action,
                                 dec.domain, only};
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
        VaultPromptAnswer ans = vault_prompt->prompt_secret({caller.ai_name, acct, caller.session_id, target, vault_path});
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
    // Each verb hands nova-secrets exactly the form its help gives, built from checked fields only; anything else is
    // refused before it runs, with v1's one fixed error (tools/secrets/mcp.go):
    //   seat list                          seat list
    //   init (publicKey)                   init --recovery <age1>
    //   seat add (seat, publicKey)         seat add <seat> <age1>
    //   seat remove (seat)                 seat remove <seat>          (never the owner seat, as v1)
    //   grant (seat, publicKey, names)     grant NAME[,NAME] --to <seat> --pub <age1>   (1 to 64 names, as v1)
    // A seat is nova-secrets' seat name ([A-Za-z0-9_-]+, tools/secrets/main.go seatName) and never starts with '-';
    // a key is an age public key; names are grant's alone.
    //
    // Which store: no --store is passed, so nova-secrets acts on the store of the login the broker runs as (its
    // NOVA_SECRETS_STORE, else ~/.config/nova-secrets/store), with that login's seat. v1 instead ran these verbs on the
    // calling AI's own vault on its account (<server>/vault/<ai>/<account>, tools/secrets/popup.go lockedSlot); v2's
    // per-AI vault is the A3 C++ vault, which nova-secrets cannot open (row n2-fold-sops-age, not done). Which store
    // v2 means for these verbs: decided (review of #1926) that until row n2-fold-sops-age lands they keep acting on the
    // server login's store, the admin seat's own, so every one of them, seat list included, is the non-child admin
    // AI's alone (policy.cpp). Per-AI seat listing returns when the vaults are folded.
    std::string seat, pubkey;
    args.get_string("seat", seat);
    args.get_string("publicKey", pubkey);
    const JsonValue* names_val = args.find("names");
    auto failed = [&]() { return make_refusal(action, target, dec.capability, dec.domain, {}, kVaultOperationFailed); };
    if (names_val != nullptr && action != "grant") return failed();
    CommandSpec spec;
    spec.program = dir.nova_bin_dir + "/nova-secrets";
    spec.argv.push_back(spec.program);
    if (action == "seat list") {
        spec.argv.insert(spec.argv.end(), {"seat", "list"});
    } else if (action == "init") {
        if (!age_public_key(pubkey)) return failed();
        spec.argv.insert(spec.argv.end(), {"init", "--recovery", pubkey});
    } else if (action == "seat add") {
        if (!seat_name(seat) || !age_public_key(pubkey)) return failed();
        spec.argv.insert(spec.argv.end(), {"seat", "add", seat, pubkey});
    } else if (action == "seat remove") {
        if (!seat_name(seat) || ascii_iequals(seat, "owner")) return failed();
        spec.argv.insert(spec.argv.end(), {"seat", "remove", seat});
    } else if (action == "grant") {
        if (!seat_name(seat) || !age_public_key(pubkey) || names_val == nullptr || !names_val->is_array() ||
            names_val->array_val.empty() || names_val->array_val.size() > 64) {
            return failed();
        }
        std::vector<std::string> names;
        for (const auto& n : names_val->array_val) {
            if (!n.is_string() || !env_name(n.string_val)) return failed();
            names.push_back(n.string_val);
        }
        spec.argv.insert(spec.argv.end(), {"grant", join_strings(names, ","), "--to", seat, "--pub", pubkey});
    } else {
        return failed();
    }
    spec.env = clean_nova_bridge_env(inherited_env, caller);
    const CommandOutput out = runner.run(spec, 60, {});
    // Vault audit L1 + follow-up: nova-secrets' own words (store paths, recovery instructions, stderr, a spawn error)
    // never cross, for any bridged verb, as in v1 (tools/secrets/mcp.go): one fixed error, "vault operation failed";
    // seat list answers only the lines of the fixed shape "<seat> file=yes|no rule=yes|no", or "None."; init, seat add,
    // seat remove and grant answer "Done.".
    if (!out.spawn_error.empty() || out.timed_out || out.exit_code != 0) {
        return BrokerInfraResult{false, false, kVaultOperationFailed, dec.capability, target, action, dec.domain, {}};
    }
    return BrokerInfraResult{true, false, action == "seat list" ? seat_list_public_lines(out.stdout_text) : "Done.",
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

BrokerInfraResult handle_local_config(const CallerContext& caller, const JsonValue& args,
                                      const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                      const std::vector<std::string>& inherited_env) {
    const std::string tool = "nexus_config";
    const std::string helper = "nexus-config";
    std::string action, grant;
    auto refuse = [&](const std::string& reason) {
        return make_refusal(action, helper, "bridge." + tool, caller.access_domain(), {}, reason);
    };
    if (!caller.is_valid()) return refuse("nexus_config: missing caller binding");
    const std::string input = dump_json(args);
    if (input.size() > 65536) return refuse("invalid config request");
    const std::string why = validate_config_request(args, action, grant);
    if (!why.empty()) return refuse(why);
    const bool writes = !grant.empty();
    const bool server_ok = !dir.server_dir.empty() && dir.server_dir.front() == '/' && !has_ctrl_or_nul(dir.server_dir);
    // origin/main tools/config/call.go decides a missing config.* grant before it opens the store, and an
    // inventory of a catalog with no machine before it builds rows. Those answers do not need the helper binary.
    // A missing binary must not hide them, and must not send the call on to the fleet registry.
    if (writes && server_ok && !tool_grants_allow(dir.server_dir + "/tool-grants", caller.ai_name, grant)) {
        return refuse(capability_refusal(dir.server_dir + "/tool-grants", caller.ai_name, grant));
    }
    if (dir.config_sidecar.empty()) {
        if (!writes && action == "inventory" && server_ok && local_catalog_has_no_machines(dir.server_dir)) {
            return refuse("nexus's own records hold no machines, so nexus_config has no inventory to give; the fleet's inventory is the registry's: nexus_registry [\"inventory\"] (a summary), [\"inventory\", \"--host\", <name>] or [\"inventory\", \"--list\"]");
        }
        // A missing local catalog must never redirect a structured call to the fleet registry.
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
    if (!dec.allowed) return make_refusal(action, helper, dec.capability, dec.domain, dec.key_names, dec.reason);

    CommandSpec spec;
    spec.program = dir.config_sidecar;
    spec.argv = {spec.program, "mcp-call", dir.server_dir + "/fleet-config", caller.ai_name};
    spec.env = minimal_safe_env(inherited_env);
    const CommandOutput out = runner.run(spec, 15, input);
    const bool ok = out.spawn_error.empty() && !out.timed_out && out.exit_code == 0;
    std::string text = out.stdout_text;
    if (!ok) {
        if (!out.spawn_error.empty()) text = "nexus_config: could not start the configured helper";
        else if (out.timed_out) text = "nexus_config: helper timed out after 15 seconds";
        else if (!out.stderr_text.empty()) text = out.stderr_text;
        while (!text.empty() && text.back() == '\n') text.pop_back();
    }
    if (text.empty() && !ok) text = "nexus_config: helper exited with status " + std::to_string(out.exit_code);
    return BrokerInfraResult{ok, false, text, dec.capability, helper, action, dec.domain, dec.key_names};
}

// nexus_registry (registry_tool.h, v1 tools/secrets/registry.go): nova-config
// with no --as (it takes none); the caller is the actor through NOVA_ACTOR, reads for every AI, a write for the admin or
// with registry.<kind>.<op> in the server's tool-grants, friend watch refused.
BrokerInfraResult handle_nova_config(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env) {
    const std::string grants_path = tool_grants_path(dir.server_dir, inherited_env);
    const GrantCheck granted = [&](const std::string& ai, const std::string& cap) {
        return tool_grants_allow(grants_path, ai, cap);
    };
    const NovaConfigPlan plan = plan_registry_call(caller, args, granted, grants_path, inherited_env);
    const std::string bin_name = "nova-config";
    if (!plan.ok) {
        return make_refusal(plan.action, bin_name, "bridge." + std::string(tool_name), caller.access_domain(), {},
                            plan.refusal);
    }
    PolicyQuery pq{caller, std::string(tool_name), plan.action, bin_name, plan.writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return make_refusal(plan.action, bin_name, dec.capability, dec.domain, dec.key_names, dec.reason);

    CommandSpec spec;
    spec.program = resolve_nova_bin_dir(dir, inherited_env) + "/" + bin_name;
    spec.argv.push_back(spec.program);
    spec.argv.insert(spec.argv.end(), plan.args.begin(), plan.args.end());
    spec.env = clean_nova_bridge_env(inherited_env, caller);
    spec.env.insert(spec.env.end(), plan.env.begin(), plan.env.end());
    // Scrub the helper's output before inventory parsing or command-hint rewriting.
    auto mask_private = [&](std::string text) {
        for (const auto& entry : plan.env) {
            const std::size_t eq = entry.find('=');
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
        return text;
    };
    const CommandOutput out = runner.run(spec, plan.timeout_seconds, {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "NOVA BRIDGE ERROR (" + bin_name + "): " + mask_private(out.spawn_error),
                                 dec.capability, bin_name, plan.action, dec.domain, dec.key_names};
    }
    if (out.timed_out) {
        return BrokerInfraResult{false, false, "Timed out after " + std::to_string(plan.timeout_seconds) +
                                 " s (the limit), killed: nova-config did not answer", dec.capability, bin_name,
                                 plan.action, dec.domain, dec.key_names};
    }
    // Only stdout is shaped: an inventory's JSON is nova-config's standard output.
    bool ok = out.exit_code == 0;
    std::string text = finish_nova_config_output(plan, mask_private(out.stdout_text), ok);
    if (!out.stderr_text.empty()) {
        if (!text.empty() && text.back() != '\n') text.push_back('\n');
        text += nova_config_hints(mask_private(out.stderr_text));
    }
    // An error is said as v1 said it (tools/secrets/mcp.go): its trailing newlines trimmed.
    if (!ok) while (!text.empty() && text.back() == '\n') text.pop_back();
    return BrokerInfraResult{ok, false, text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
                             dec.capability, bin_name, plan.action, dec.domain, dec.key_names};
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

// The values of the secrets a call hands a program, read where nexus_secrets exec reads them today
// (dir.raw_secrets_for_tests, handle_secrets) and registered with the redactor; when that read becomes the vault's,
// this follows. A name with no value, or a value holding a NUL, is named in `missing` and nothing is handed.
bool read_handed_secrets(const BrokerDirectory& dir, const std::vector<std::string>& names, SecretRedactor* redactor,
                         std::vector<std::pair<std::string, std::string>>& out, std::string& missing) {
    out.clear();
    std::vector<std::string> lacking;
    for (const std::string& name : names) {
        const auto it = dir.raw_secrets_for_tests.find(name);
        if (it == dir.raw_secrets_for_tests.end() || it->second.empty() || has_nul(it->second)) {
            lacking.push_back(name);
            continue;
        }
        out.emplace_back(name, it->second);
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

BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env, SecretRedactor* redactor) {
    if (tool_name == "nexus_config") {
        // Only the legacy friend watch (also the default) uses the host bridge.
        const auto* requested = args.find("action");
        const bool legacy_watch = !requested || (requested->is_string() &&
            (requested->string_val.empty() || requested->string_val == "friend watch"));
        if (!dir.config_sidecar.empty() || !legacy_watch) {
            return handle_local_config(caller, args, policy, dir, runner, inherited_env);
        }
        const auto* wait = args.find("waitSeconds");
        if (wait && (!wait->is_int() || wait->int_val < 0 || wait->int_val > 8)) {
            return make_refusal("friend watch", "nova-config", "bridge.nexus_config", caller.access_domain(), {},
                                "invalid watch cursor");
        }
    }
    if (tool_name == "nexus_registry") {
        return handle_nova_config(caller, tool_name, args, policy, dir, runner, inherited_env);
    }
    static const std::set<std::string_view> allowed_common = {
        "action", "args", "to", "subject", "body", "re", "id", "tool", "name", "full",
        "query", "text", "waitSeconds", "timeoutSeconds",
    };
    // secrets is nexus_fleet's alone (v1 076cbed36).
    static const std::set<std::string_view> allowed_fleet = {
        "action", "args", "to", "subject", "body", "re", "id", "tool", "name", "full",
        "query", "text", "waitSeconds", "timeoutSeconds", "secrets",
    };
    const std::set<std::string_view>& allowed = tool_name == "nexus_fleet" ? allowed_fleet : allowed_common;
    static const std::set<std::string_view> spoof = {
        "as", "from", "ai", "ai_name", "caller", "caller_ai", "account", "owner", "is_admin", "admin",
        "session_id", "is_child",
    };
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("", "", "bridge." + std::string(tool_name), caller.access_domain(), {}, why);
    }
    std::vector<std::string> secret_names;
    if (!parse_fleet_secrets(args, secret_names, why)) {
        return make_refusal("", "nova-fleet", "bridge.nexus_fleet", caller.access_domain(), {}, why);
    }

    std::string action;
    args.get_string("action", action);
    if (tool_name == "nexus_bus_send") action = "send";
    else if (tool_name == "nexus_bus_status" && action.empty()) action = "who";

    std::vector<std::string> extra_args;
    if (const JsonValue* av = args.find("args")) {
        if (!av->is_array()) {
            return make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                std::string(tool_name) + ": args must be an array of strings");
        }
        for (const auto& item : av->array_val) {
            if (!item.is_string() || has_nul(item.string_val)) {
                return make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                    std::string(tool_name) + ": every arg must be a valid string without NUL");
            }
            if (is_spoof_cli_flag(item.string_val)) {
                return make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                    "SEC REFUSED: caller identity flags (--as/--from/--ai) are server-pinned");
            }
            extra_args.push_back(item.string_val);
        }
    }
    if (!action.empty() && (has_ctrl_or_nul(action) || is_spoof_cli_flag(action))) {
        return make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                            "SEC REFUSED: invalid or spoofed action");
    }

    int timeout_s = 120;
    if (const JsonValue* tv = args.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 1 || tv->int_val > 3600) {
            return make_refusal(action, "", "bridge." + std::string(tool_name), caller.access_domain(), {},
                                "timeoutSeconds must be 1..3600");
        }
        timeout_s = static_cast<int>(tv->int_val);
    }

    std::string bin_name;
    std::vector<std::string> cli_argv;
    bool writes = false;

    if (tool_name == "nexus_tools") {
        PolicyQuery pq{caller, "nexus_tools", action.empty() ? "help" : action, "nova-tools", false, args};
        const PolicyDecision dec = policy.evaluate(pq);
        if (!dec.allowed) return make_refusal(action, "nova-tools", dec.capability, dec.domain, {}, dec.reason);
        return make_ok(action.empty() ? "help" : action, "nova-tools", dec.capability, dec.domain, {},
                       "HostNovaBridge active: nova-bus, nova-cairn, nova-config, nova-fleet, nova-go-cache-clean, "
                       "nova-reserve, nova-roadmap, nova-sandbox, nova-secrets, nova-sprint (server-pinned --as " +
                       caller.ai_name + ")");
    } else if (tool_name == "nexus_bus_send") {
        bin_name = "nova-bus";
        writes = true;
        std::vector<std::string> recipients;
        if (const JsonValue* tv = args.find("to")) {
            if (tv->is_string() && !tv->string_val.empty()) recipients.push_back(tv->string_val);
            else if (tv->is_array()) {
                for (const auto& r : tv->array_val) if (r.is_string() && !r.string_val.empty()) recipients.push_back(r.string_val);
            }
        }
        std::string subject, body, re_id;
        args.get_string("subject", subject);
        args.get_string("body", body);
        args.get_string("re", re_id);
        if (recipients.empty() || subject.empty() || body.empty() || has_ctrl_or_nul(subject) || has_nul(body)) {
            return make_refusal("send", "nova-bus", "bridge.nexus_bus_send", caller.access_domain(), {},
                                "nexus_bus_send requires valid to, subject, and body");
        }
        cli_argv = {"send", "--as", caller.ai_name};
        for (const auto& r : recipients) {
            if (has_ctrl_or_nul(r) || is_spoof_cli_flag(r)) {
                return make_refusal("send", "nova-bus", "bridge.nexus_bus_send", caller.access_domain(), {},
                                    "nexus_bus_send: invalid recipient");
            }
            cli_argv.emplace_back("--to");
            cli_argv.push_back(r);
        }
        if (!re_id.empty()) {
            if (has_ctrl_or_nul(re_id) || is_spoof_cli_flag(re_id)) {
                return make_refusal("send", "nova-bus", "bridge.nexus_bus_send", caller.access_domain(), {},
                                    "nexus_bus_send: invalid re id");
            }
            cli_argv.emplace_back("--re");
            cli_argv.push_back(re_id);
        }
        cli_argv.push_back(subject);
        cli_argv.push_back(body);
    } else if (tool_name == "nexus_bus_status") {
        bin_name = "nova-bus";
        if (action == "hook") {
            return make_refusal(action, bin_name, "bridge.nexus_bus_status", caller.access_domain(), {},
                                "SEC REFUSED: nova-bus hook is managed by nexus server, never an AI call");
        }
        split_ws_words(action, cli_argv);
        if (cli_argv.empty() || (cli_argv[0] != "who" && cli_argv[0] != "pending" && cli_argv[0] != "show")) {
            return make_refusal(action, bin_name, "bridge.nexus_bus_status", caller.access_domain(), {},
                                "nexus_bus_status: action must be who, pending, or show");
        }
        if (cli_argv[0] == "pending") {
            cli_argv.emplace_back("--as");
            cli_argv.push_back(caller.ai_name);
        }
        std::string msg_id;
        if (args.get_string("id", msg_id) && !msg_id.empty()) {
            if (has_ctrl_or_nul(msg_id) || is_spoof_cli_flag(msg_id)) {
                return make_refusal(action, bin_name, "bridge.nexus_bus_status", caller.access_domain(), {}, "invalid id");
            }
            cli_argv.push_back(msg_id);
        }
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
    } else if (tool_name == "nexus_sprint") {
        bin_name = "nova-sprint";
        if (action.empty() && !extra_args.empty()) {
            action = extra_args.front();
            extra_args.erase(extra_args.begin());
        }
        if (action.empty()) action = "help";
        split_ws_words(action, cli_argv);
        if (!cli_argv.empty() && (cli_argv[0] == "run" || cli_argv[0] == "worker" || cli_argv[0] == "dash")) {
            return make_refusal(action, bin_name, "bridge.nexus_sprint", caller.access_domain(), {},
                                "SEC REFUSED: nova-sprint " + cli_argv[0] + " is a server service, never an AI call");
        }
        writes = (action != "help" && action != "version" && action != "show" && action != "queue" && action != "read");
        if (action != "help" && action != "version") {
            cli_argv.emplace_back("--as");
            cli_argv.push_back(caller.ai_name);
        }
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
    } else if (tool_name == "nexus_cairn") {
        bin_name = "nova-cairn";
        if (action.empty() && !extra_args.empty()) {
            action = extra_args.front();
            extra_args.erase(extra_args.begin());
        }
        if (action == "check" || action == "search" || action == "stats" || action == "verify") {
            cli_argv = {"memory", action};
        } else if (action == "document-search") {
            cli_argv = {"memory", "search"};
        } else {
            split_ws_words(action.empty() ? "index" : action, cli_argv);
        }
        writes = (action == "open" || action == "append");
        cli_argv.emplace_back("--as");
        cli_argv.push_back(caller.ai_name);
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
    } else if (tool_name == "nexus_config") {
        bin_name = "nova-config";
        for (const auto& arg : extra_args) {
            if (arg == "add" || arg == "set" || arg == "remove") writes = true;
            if (nova_config_server_flag(arg)) {
                return make_refusal("friend watch", bin_name, "bridge.nexus_config", caller.access_domain(), {},
                                    "nova-config: --pg, --actor and --output are set by nexus, never by an AI");
            }
        }
        cli_argv = {"friend", "watch", "--as", caller.ai_name};
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
    } else if (tool_name == "nexus_fleet") {
        bin_name = "nova-fleet";
        split_ws_words(action.empty() ? "help" : action, cli_argv);
        cli_argv.emplace_back("--as");
        cli_argv.push_back(caller.ai_name);
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        writes = (action != "help" && action != "plays" && action != "show" && action != "check" && action != "health");
        // A play handed secrets runs a command with them, as nexus_secrets exec does: never a read (v1 076cbed36).
        if (!secret_names.empty()) writes = true;
    } else if (tool_name == "nexus_reserve") {
        bin_name = "nova-reserve"; split_ws_words(action.empty() ? "status" : action, cli_argv);
        cli_argv.insert(cli_argv.end(), {"--as", caller.ai_name}); cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        writes = (action == "set" || action == "run");
    } else if (tool_name == "nexus_sandbox") {
        bin_name = "nova-sandbox"; split_ws_words(action.empty() ? "check" : action, cli_argv);
        cli_argv.insert(cli_argv.end(), {"--as", caller.ai_name}); cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        writes = (action == "run");
    } else if (tool_name == "nexus_roadmap") {
        bin_name = "nova-roadmap"; split_ws_words(action.empty() ? "check" : action, cli_argv);
        cli_argv.insert(cli_argv.end(), {"--as", caller.ai_name}); cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        writes = (action == "render");
    } else if (tool_name == "nexus_go_cache_clean") {
        bin_name = "nova-go-cache-clean";
        if (action == "dry-run") cli_argv.emplace_back("--dry-run");
        else if (!action.empty() && action != "clean") split_ws_words(action, cli_argv);
        cli_argv.emplace_back("--as");
        cli_argv.push_back(caller.ai_name);
        cli_argv.insert(cli_argv.end(), extra_args.begin(), extra_args.end());
        writes = (action != "dry-run");
    } else {
        return make_refusal(action, "", "bridge.unknown", caller.access_domain(), {},
                            "POLICY REFUSED: unknown bridged tool '" + std::string(tool_name) + "'");
    }

    PolicyQuery pq{caller, std::string(tool_name), action, bin_name, writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return make_refusal(action, bin_name, dec.capability, dec.domain, dec.key_names, dec.reason);

    const std::string bin_dir = resolve_nova_bin_dir(dir, inherited_env);
    CommandSpec spec; spec.program = bin_dir + "/" + bin_name;
    spec.argv.push_back(spec.program); spec.argv.insert(spec.argv.end(), cli_argv.begin(), cli_argv.end());
    spec.env = clean_nova_bridge_env(inherited_env, caller);
    // nexus_fleet secrets: each named value in the play's environment, and its output given back with each as <NAME>.
    std::vector<std::pair<std::string, std::string>> handed;
    if (!secret_names.empty()) {
        std::string missing;
        if (!read_handed_secrets(dir, secret_names, redactor, handed, missing)) {
            return make_refusal(action, bin_name, dec.capability, dec.domain, secret_names,
                                "secrets: not in the store: " + missing);
        }
        for (const auto& kv : handed) spec.env.push_back(kv.first + "=" + kv.second);
    }

    CommandOutput out = runner.run(spec, timeout_s, {});
    if (!handed.empty()) {
        for (std::string& e : spec.env) wipe_secret(e);
    }
    // A stream cut at the runner's cap may end in the first bytes of a value, which masking cannot recognise: once
    // masked (so a whole value at the end is already its mark), that tail is dropped.
    const auto mask_stream = [&handed](const std::string& raw) {
        std::string masked = mask_handed_secrets(raw, handed);
        if (!handed.empty() && raw.size() >= kHostRunnerMaxCapture) drop_cut_value_tail(masked, handed);
        return masked;
    };
    // Masked, then the unmasked captures are wiped: they can hold the values.
    const auto wipe_captures = [&out, &handed] {
        if (handed.empty()) return;
        wipe_secret(out.stdout_text);
        wipe_secret(out.stderr_text);
        wipe_secret(out.spawn_error);
        for (auto& kv : handed) wipe_secret(kv.second);
    };
    if (!out.spawn_error.empty()) {
        std::string err = mask_handed_secrets(out.spawn_error, handed);
        wipe_captures();
        return BrokerInfraResult{false, false, "NOVA BRIDGE ERROR (" + bin_name + "): " + err,
                                 dec.capability, bin_name, action, dec.domain, dec.key_names};
    }
    std::string text = mask_stream(out.stdout_text);
    if (!out.stderr_text.empty()) {
        if (!text.empty() && text.back() != '\n') text.push_back('\n');
        text += mask_stream(out.stderr_text);
    }
    wipe_captures();
    return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false,
                             text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
                             dec.capability, bin_name, action, dec.domain, dec.key_names};
}

}  // namespace nexus::app::broker
