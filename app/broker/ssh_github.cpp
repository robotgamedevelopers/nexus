// nexus application, layer A7: nexus_own, PQ nexus_ssh, SEC-02 nexus_github, scoped nexus_secrets, and HostNovaBridge.
#include "app/broker/ssh_github.h"
#include "app/broker/own_time.h"
#include "core/platform/platform.h"
#include "app/broker/confined_io.h"
#include "app/broker/registry_tool.h"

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
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

bool decode_next_utf8(std::string_view s, std::size_t& i, std::uint32_t& out_cp) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    const std::size_t len = (b < 0x80u) ? 1 : ((b & 0xE0u) == 0xC0u) ? 2 : ((b & 0xF0u) == 0xE0u) ? 3 : ((b & 0xF8u) == 0xF0u) ? 4 : 0;
    if (len == 0 || i + len > s.size()) return false;
    std::uint32_t cp = (len == 1) ? b : (b & (0x7Fu >> len));
    for (std::size_t j = 1; j < len; ++j) {
        const unsigned char c = static_cast<unsigned char>(s[i + j]);
        if ((c & 0xC0u) != 0x80u) return false;
        cp = (cp << 6) | (c & 0x3Fu);
    }
    if ((len == 2 && cp < 0x80u) || (len == 3 && cp < 0x800u) || (len == 4 && cp < 0x10000u) ||
        (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) return false;
    i += len;
    out_cp = cp;
    return true;
}

bool is_bidi_or_ctrl(std::uint32_t cp) {
    return cp < 0x20u || cp == 0x7Fu || (cp >= 0x80u && cp <= 0x9Fu) || cp == 0x061Cu ||
           (cp >= 0x200Bu && cp <= 0x200Fu) || (cp >= 0x202Au && cp <= 0x202Eu) ||
           (cp >= 0x2066u && cp <= 0x2069u) || cp == 0xFEFFu;
}

bool valid_session_name(std::string_view name, std::string& why) {
    if (name.empty() || name.size() > 64) { why = "refused: session name must be 1..64 bytes"; return false; }
    if (name.front() == ' ' || name.back() == ' ') { why = "refused: session name cannot have leading or trailing space"; return false; }
    for (std::size_t i = 0; i < name.size();) {
        std::uint32_t cp = 0;
        if (!decode_next_utf8(name, i, cp)) { why = "refused: session name must be valid UTF-8"; return false; }
        if (is_bidi_or_ctrl(cp)) { why = "refused: session name cannot contain control or BiDi characters"; return false; }
        if (cp >= 'A' && cp <= 'Z') { why = "refused: session name must be lowercase"; return false; }
    }
    return true;
}

bool valid_session_brief(std::string_view brief, std::string& why) {
    if (brief.empty() || brief.size() > 256u * 1024u) { why = "refused: brief must be non-empty and <= 256 KiB"; return false; }
    bool has_non_ws = false;
    for (std::size_t i = 0; i < brief.size();) {
        std::uint32_t cp = 0;
        if (!decode_next_utf8(brief, i, cp)) { why = "refused: brief must be valid UTF-8"; return false; }
        if (cp == 0u) { why = "refused: brief cannot contain NUL bytes"; return false; }
        if (cp > ' ') has_non_ws = true;
    }
    if (!has_non_ws) { why = "refused: brief must not be whitespace-only"; return false; }
    return true;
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

std::string extract_job_id(std::string_view out_text) {
    const std::size_t at = out_text.find("JOB_ID:");
    if (at == std::string_view::npos) return {};
    std::string id;
    for (std::size_t i = at + 7; i < out_text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(out_text[i]);
        if (std::isalnum(c) || c == '-' || c == '_') id.push_back(static_cast<char>(c));
        else break;
    }
    return id;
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

std::vector<std::string> clean_gh_env(const std::vector<std::string>& inherited, const BrokerDirectory& dir,
                                      const std::string& cfg) {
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
    if (!dir.github_secret_name.empty()) env.push_back("NEXUS_GITHUB_TOKEN_KEY=" + dir.github_secret_name);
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
    in_b.reset(); out_b.reset(); err_b.reset();
    if (!sp.ok()) { out.spawn_error = sp.what; return out; }

    if (!stdin_data.empty()) (void)core::platform::write_all(in_a, stdin_data.data(), stdin_data.size());
    in_a.reset();

    constexpr std::size_t kMaxCapture = 4u * 1024u * 1024u;
    auto read_chunk = [](const core::platform::Handle& h, std::string& dst, std::size_t cap, bool& open_f) {
        if (!open_f) return;
        char buf[4096]; std::size_t got = 0;
        const auto rs = core::platform::read_some(h, buf, std::min<std::size_t>(sizeof buf, cap), got);
        if (!rs.ok() || got == 0) { open_f = false; return; }
        if (dst.size() < kMaxCapture) dst.append(buf, std::min<std::size_t>(got, kMaxCapture - dst.size()));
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

namespace {
constexpr char kWorkHeader[] = "nexus-owned-work 1";
}

// Explicit declarations and ended notices share a journal. Automatic SSH tracking includes
// command fragments and is scoped to the live broker and its job table.
OwnedWorkLedger::OwnedWorkLedger(const std::string& dir, const house::Disk& disk) {
    if (dir.empty()) return;
    disk_ = disk;
    journal_ = dir + "/owned-work";
    std::string bytes;
    if (!disk_.read(journal_, &bytes)) {
        const auto names = disk_.list(dir);
        ready_ = std::find(names.begin(), names.end(), "owned-work") == names.end();
        return;
    }
    const auto lines = house::completeLines(bytes);
    if (lines.empty()) return;
    ready_ = false;
    if (lines.front() != kWorkHeader) return;
    std::vector<OwnedWorkItem> active;
    Notices notices;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        auto fields = house::parseRecord(lines[i]);
        const auto& ai = fields["ai"];
        const auto& id = fields["id"];
        if (ai.empty()) return;
        if (fields["op"] == "notice") {
            const auto notice = own_time_detail::number(id);
            const auto next = own_time_detail::number(fields["next"]);
            const auto count = own_time_detail::number(fields["lines"]);
            const auto later = own_time_detail::number(fields["later"]);
            if (!notice || !next || !count || !later || fields["session"].empty() ||
                *count > fields.size() || *later > fields.size()) return;
            Ended item{*notice, {}, {}, *next};
            for (std::uint64_t j = 0; j < *count + *later; ++j) {
                const auto entry = fields.find("line" + std::to_string(j));
                if (entry == fields.end()) return;
                (j < *count ? item.lines : item.later).push_back(entry->second);
            }
            apply_notice(notices, ai, fields["session"], std::move(item));
            continue;
        }
        if (fields["op"] == "ack") {
            if (apply_release(notices, ai, id).empty()) return;
            continue;
        }
        if (id.rfind("own-", 0) != 0) return;
        if (fields["op"] == "release") {
            const auto it = std::find_if(active.begin(), active.end(), [&](const OwnedWorkItem& item) {
                return item.id == id && item.ai_name == ai;
            });
            if (it == active.end()) return;
            active.erase(it);
            continue;
        }
        auto n = own_time_detail::number(std::string_view(id).substr(4));
        auto at = own_time_detail::number(fields["at"]);
        auto end = own_time_detail::number(fields["end"]);
        if (fields["op"] != "declare" || fields["what"].empty() || !at || !end || !n ||
            *n <= next_id_[ai] || *n == UINT64_MAX) return;
        next_id_[ai] = *n;
        active.push_back({id, ai, fields["what"], fields["until"], fields["stop"], *at, *end, true});
    }
    items_ = std::move(active);
    ended_ = std::move(notices);
    ready_ = true;
}

bool OwnedWorkLedger::record(const house::Fields& fields, std::string& why) {
    if (journal_.empty()) return true;
    if (!ready_ || !disk_.append(journal_, kWorkHeader, house::recordLine(fields), &why)) {
        ready_ = false;
        why = "The work ledger is unavailable. Check the server's storage before retrying.";
        return false;
    }
    return true;
}

bool OwnedWorkLedger::declare(const std::string& ai_name, const std::string& what, const std::string& until,
                              const std::string& how_to_stop, std::string& out_id, std::string& why,
                              std::uint64_t now_ms, std::uint64_t until_ms, bool explicit_declaration) {
    out_id.clear();
    why.clear();
    if (ai_name.empty()) { why = "empty caller ai"; return false; }
    if (what.empty() || what.size() > 200) {
        why = "Say what you own in what: one line of at most 200 bytes.";
        return false;
    }
    if (how_to_stop.size() > 400) {
        why = "Give how_to_stop as one line of at most 400 bytes.";
        return false;
    }
    if (!valid_until(until)) {
        why = "Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.";
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    const auto held = std::count_if(items_.begin(), items_.end(),
                                    [&](const OwnedWorkItem& item) { return item.ai_name == ai_name; });
    if (held >= 32) {
        why = "You hold " + std::to_string(held) + " declarations, the most there may be; release one first "
              "(nexus_own list shows them).";
        return false;
    }
    const auto id = "own-" + std::to_string(next_id_[ai_name] + 1);
    if (explicit_declaration && !record({{"op", "declare"}, {"ai", ai_name}, {"id", id}, {"what", what},
        {"until", until}, {"stop", how_to_stop}, {"at", std::to_string(now_ms)}, {"end", std::to_string(until_ms)}},
        why)) return false;
    ++next_id_[ai_name];
    out_id = id;
    items_.push_back({id, ai_name, what, until, how_to_stop, now_ms, until_ms, explicit_declaration});
    return true;
}

bool OwnedWorkLedger::release(const std::string& ai_name, const std::string& id, std::string& why, std::string* what) {
    why.clear();
    if (what) what->clear();
    if (id.rfind("own-", 0) != 0) {
        why = "Name what to release by the id nexus_own list shows: own-<n>, or ended-work-<n>.";
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->ai_name == ai_name && it->id == id) {
            if (it->recorded && !record({{"op", "release"}, {"ai", ai_name}, {"id", id}}, why)) return false;
            if (what) *what = it->what;
            items_.erase(it);
            return true;
        }
    }
    // IDs are consecutive per AI. An issued ID absent from the active list was already released.
    const auto last = next_id_.find(ai_name);
    if (last != next_id_.end() && id.size() > 4 && id[4] != '0') {
        std::uint64_t number = 0;
        const auto end = id.data() + id.size();
        const auto parsed = std::from_chars(id.data() + 4, end, number);
        if (parsed.ec == std::errc{} && parsed.ptr == end && number <= last->second) return true;
    }
    why = "No declaration " + id + " of yours. nexus_own list shows what you hold.";
    return false;
}

#include "app/broker/own_ended.inc"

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

BrokerInfraResult handle_own(const CallerContext& caller, const JsonValue& args, OwnedWorkLedger& ledger,
                             std::uint64_t now_ms) {
    static const std::set<std::string_view> allowed = {"action", "id", "what", "until", "how_to_stop"};
    static const std::set<std::string_view> spoof = {"ai", "owner", "as"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return make_refusal("", "", "own", caller.access_domain(), {}, why);
    std::string action;
    const auto invalid = [&]() {
        return make_refusal(action, "", "own", caller.access_domain(), {}, "Invalid ledger call: see the tool's schema.");
    };
    if (caller.ai_name.empty())
        return make_refusal("", "", "own", caller.access_domain(), {}, "Ask from a configured nexus AI's conversation.");
    if (!args.get_string("action", action) || (action != "declare" && action != "release" && action != "list") ||
        (action == "declare") != (args.find("what") != nullptr) ||
        (action == "release") != (args.find("id") != nullptr) ||
        (action != "declare" && (args.find("until") || args.find("how_to_stop")))) return invalid();
    if (action == "declare") {
        std::string what, until, how, id;
        if (!args.get_string("what", what) ||
            (args.find("how_to_stop") && !args.get_string("how_to_stop", how)) ||
            (args.find("until") && !args.get_string("until", until))) return invalid();
        const auto refuse = [&](const std::string& reason) {
            return make_refusal(action, "", "own.declare", caller.access_domain(), {}, reason);
        };
        if (what.size() > 200 || what.find_first_not_of(' ') == std::string::npos || has_ctrl_or_nul(what))
            return refuse("Say what you own in what: one line of at most 200 bytes.");
        if (args.find("how_to_stop") &&
            (how.size() > 400 || how.find_first_not_of(' ') == std::string::npos || has_ctrl_or_nul(how)))
            return refuse("Give how_to_stop as one line of at most 400 bytes.");
        std::uint64_t until_ms = 0;
        if (args.find("until") && (until.empty() || !own_until(until, now_ms, until_ms)))
            return refuse("Give until as +<n>m or +<n>h from now, or a UTC time after now such as 2026-12-01T18:00:00Z.");
        if (!ledger.declare(caller.ai_name, what, until, how, id, why, now_ms, until_ms, true)) return refuse(why);
        std::string txt = "Declared " + id + ": " + what +
            ". It stays on your ledger, across restarts, until you release it (nexus_own release " + id + ")";
        if (until_ms) txt += "; at " + own_time(until_ms) + " your next turn asks you about it";
        return make_ok(action, id, "own.declare", caller.access_domain(), {}, txt + ".");
    }
    if (action == "release") {
        std::string id, what, txt;
        if (!args.get_string("id", id)) return invalid();
        const bool ended = id.rfind("ended-work-", 0) == 0;
        const std::size_t prefix = ended ? 11 : 4;
        if ((!ended && id.rfind("own-", 0) != 0) || id.size() <= prefix || id[prefix] == '0' ||
            id.find_first_not_of("0123456789", prefix) != std::string::npos) return invalid();
        if (ended) {
            txt = ledger.release_ended(caller.ai_name, id);
            if (txt.rfind("Released ", 0) != 0)
                return make_refusal(action, id, "own.release", caller.access_domain(), {}, txt);
        } else {
            if (!ledger.release(caller.ai_name, id, why, &what))
                return make_refusal(action, id, "own.release", caller.access_domain(), {}, why);
            txt = what.empty() ? id + " was released already." : "Released " + id + ": " + what + ".";
        }
        return make_ok(action, id, "own.release", caller.access_domain(), {}, std::move(txt));
    }
    const auto items = ledger.list(caller.ai_name);
    const auto ended = ledger.ended_list(caller.ai_name);
    std::string txt = "[nexus: your ledger]";
    if (!ended.empty()) txt += "\n" + ended;
    if (!items.empty()) txt += "\nWhat you left running:";
    for (const auto& it : items) {
        txt += "\n- " + it.id + ": " + it.what + " (declared " + own_time(it.at_ms);
        if (it.until_ms) {
            txt += it.until_ms <= now_ms ? ", past its until time " : ", until ";
            txt += own_time(it.until_ms);
        }
        txt += "). To stop: " + (it.how_to_stop.empty() ? std::string("not given") : it.how_to_stop) +
               ". Its state now: unknown to nexus, which cannot see it; check it before starting it again";
    }
    if (items.empty() && ended.empty()) txt += "\nNothing is in flight.";
    txt += "\nYour presence: on duty.";
    return make_ok(action, "", "own.list", caller.access_domain(), {}, std::move(txt));
}

#if !defined(_WIN32)
struct ScpStageGuard {
    std::string dir;
    std::string file;
    ~ScpStageGuard() {
        if (!file.empty()) ::unlink(file.c_str());
        if (!dir.empty()) ::rmdir(dir.c_str());
    }
};

bool create_scp_stage(ScpStageGuard& stage, std::string& err) {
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

struct ScpStageGuard {
    std::string dir;
    std::string file;
    ~ScpStageGuard() {
        if (!file.empty()) DeleteFileW(win_u8_to_w(file).c_str());
        if (!dir.empty()) RemoveDirectoryW(win_u8_to_w(dir).c_str());
    }
};

bool create_scp_stage(ScpStageGuard& stage, std::string& err) {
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

BrokerInfraResult handle_ssh(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                             const BrokerDirectory& dir, ProcessRunner& runner, OwnedWorkLedger& ledger,
                             const std::vector<std::string>& inherited_env) {
    static const std::set<std::string_view> allowed = {"action", "host", "command", "job", "timeoutSeconds", "path", "remote"};
    static const std::set<std::string_view> spoof = {"ai", "user", "login", "key", "identity", "identity_file",
                                                     "ssh_auth_sock", "as", "from"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return make_refusal("", "", "ssh", caller.access_domain(), {}, why);
    std::string action, host, command, job, path, remote;
    SshCopyLocalTarget local_target;
    if (!args.get_string("action", action) || !args.get_string("host", host)) {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: action and host are required");
    }
    args.get_string("command", command);
    args.get_string("job", job);
    args.get_string("path", path);
    args.get_string("remote", remote);
    std::int64_t timeout_s = (action == "copy_to" || action == "copy_from") ? 600 : 150;
    if (const JsonValue* tv = args.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 0 || tv->int_val > 3600) {
            return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: timeoutSeconds must be 0..3600");
        }
        timeout_s = tv->int_val;
    }
    if (has_nul(host) || has_nul(command) || has_nul(job) || has_nul(path) || has_nul(remote)) {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: NUL byte rejected");
    }
    if (!valid_ssh_name(host)) return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: invalid fleet host name");
    if (action == "run") {
        if (command.empty()) return make_refusal(action, host, "ssh.run", caller.access_domain(), {}, "nexus_ssh: command required");
    } else if (action == "wait") {
        if (job.empty()) return make_refusal(action, host, "ssh.wait", caller.access_domain(), {}, "nexus_ssh: job required");
    } else if (action == "copy_to" || action == "copy_from") {
        if (path.empty() || remote.empty() || remote.front() == '-' || has_path_part(path, ".git") || has_path_part(path, "..")) {
            return make_refusal(action, host, "ssh." + action, caller.access_domain(), {}, "nexus_ssh: valid local path and remote path required (outside .git)");
        }
        if (!validate_ssh_copy_local_path(path, action == "copy_to", ssh_copy_roots_for(dir, caller), local_target, why,
                                          ssh_copy_fence_for(dir, caller))) {
            return make_refusal(action, host, "ssh." + action, caller.access_domain(), {}, why);
        }
        path = local_target.resolved;
    } else {
        return make_refusal(action, host, "ssh", caller.access_domain(), {}, "nexus_ssh: action must be run, wait, copy_to, or copy_from");
    }

    PolicyQuery pq{caller, "nexus_ssh", action, host, action == "copy_to" || action == "run", args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, dec.reason);

    const auto it = dir.ssh_hosts.find(host);
    if (it == dir.ssh_hosts.end()) return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "SSH REFUSED: host '" + host + "' not registered");
    const SshHostEntry& entry = it->second;
    const std::string login = entry.user_override.empty() ? caller.ai_name : entry.user_override;
    std::string path_err;
    if (!validate_broker_private_path(dir.known_hosts_path, "known_hosts_path", path_err)) {
        return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "SSH REFUSED: " + path_err);
    }
    if (!validate_broker_private_path(dir.broker_agent_socket, "broker_agent_socket", path_err)) {
        return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, "SSH REFUSED: " + path_err);
    }
    const std::string& known_hosts = dir.known_hosts_path;
    const std::string& agent_sock = dir.broker_agent_socket;

    CommandSpec spec;
    const bool is_scp = (action == "copy_to" || action == "copy_from");
    spec.program = is_scp ? "/usr/bin/scp" : "/usr/bin/ssh";
    spec.argv.push_back(spec.program);
    if (is_scp) spec.argv.emplace_back("-q");
    const std::set<std::string>& supported_keys =
        dir.supported_ssh_key_algorithms.empty() ? cached_host_ssh_key_algorithms()
                                                 : dir.supported_ssh_key_algorithms;
    const std::string host_keys = select_ssh_key_algorithms(kPqSshHostKeys, supported_keys);
    const std::vector<std::pair<const char*, std::string>> opts = {
        {"IdentitiesOnly=", "yes"}, {"IdentityFile=", "none"}, {"IdentityAgent=", agent_sock}, {"BatchMode=", "yes"},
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
    const std::string dest = entry.address.empty() ? entry.host : entry.address;
    ScpStageGuard scp_stage;
    std::string scp_local_arg = path;
    if (is_scp) {
        std::string stage_err;
        if (!create_scp_stage(scp_stage, stage_err)) {
            return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, stage_err);
        }
        if (action == "copy_to" &&
            !confined_stage_copy_to(local_target.root, local_target.rel, scp_stage.file, stage_err)) {
            return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, stage_err);
        }
        scp_local_arg = scp_stage.file;
    }
    if (action == "run") { spec.argv.push_back(dest); spec.argv.push_back(command); }
    else if (action == "wait") { spec.argv.push_back(dest); spec.argv.push_back("nexus-ssh-wait --job " + job); }
    else if (action == "copy_to") { spec.argv.push_back(scp_local_arg); spec.argv.push_back(dest + ":" + remote); }
    else { spec.argv.push_back(dest + ":" + remote); spec.argv.push_back(scp_local_arg); }

    if (!verify_pq_ssh_argv(spec.argv, why)) return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, why);
    spec.env = clean_ssh_env(inherited_env, agent_sock, dec.key_names);

    const CommandOutput out = runner.run(spec, static_cast<int>(timeout_s), {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "SSH ERROR: " + out.spawn_error, dec.capability, host, action, dec.domain, dec.key_names};
    }
    if (action == "copy_from" && !out.timed_out && out.exit_code == 0) {
        std::string commit_err;
        if (!confined_commit_copy_from(scp_stage.file, local_target.root, local_target.rel, commit_err)) {
            return make_refusal(action, host, dec.capability, dec.domain, dec.key_names, commit_err);
        }
    }

    std::string body = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!body.empty() && body.back() != '\n') body.push_back('\n');
        body += out.stderr_text;
    }

    if (action == "run") {
        std::string detected_job = extract_job_id(body);
        if (out.timed_out && detected_job.empty()) detected_job = "ssh-" + host + "-bg";
        if (!detected_job.empty()) {
            std::string own_id, own_err;
            if (ledger.declare(caller.ai_name, "ssh " + host + ": " + command.substr(0, 120), "+2h",
                               "nexus_ssh wait/stop on " + host + " job " + detected_job, own_id, own_err)) {
                ledger.link_ssh_job(caller.ai_name, host, detected_job, own_id);
                if (!body.empty() && body.back() != '\n') body.push_back('\n');
                body += "[nexus_own declared: " + own_id + " for ssh job " + detected_job + "]";
            }
        }
    } else if (action == "wait" && !out.timed_out && out.exit_code == 0) {
        std::string linked_own, rel_err;
        if (ledger.take_ssh_job_own_id(caller.ai_name, host, job, linked_own) &&
            ledger.release(caller.ai_name, linked_own, rel_err)) {
            if (!body.empty() && body.back() != '\n') body.push_back('\n');
            body += "[nexus_own released: " + linked_own + "]";
        }
    }

    std::string text = body + (body.empty() || body.back() == '\n' ? "" : "\n") +
                       "Exit " + std::to_string(out.exit_code) + (out.timed_out ? " (timed out)" : "");
    return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false, std::move(text), dec.capability, host, action,
                             dec.domain, dec.key_names};
}

BrokerInfraResult handle_github(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                const BrokerDirectory& dir, ProcessRunner& runner,
                                const std::vector<std::string>& inherited_env) {
    static const std::set<std::string_view> allowed = {"args", "timeoutSeconds"};
    static const std::set<std::string_view> spoof = {"ai", "token", "gh_token", "github_token", "as", "credential"};
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return make_refusal("", "", "github", caller.access_domain(), {}, why);
    const JsonValue* arr = args.find("args");
    if (arr == nullptr || !arr->is_array() || arr->array_val.empty()) {
        return make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: non-empty args array required");
    }
    std::vector<std::string> gh_args;
    for (const auto& item : arr->array_val) {
        if (!item.is_string() || item.string_val.empty() || has_nul(item.string_val)) {
            return make_refusal("", "", "github", caller.access_domain(), {}, "nexus_github: every arg must be a non-empty string");
        }
        gh_args.push_back(item.string_val);
    }
    int timeout_s = 600;
    if (const JsonValue* tv = args.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 1 || tv->int_val > 3600) {
            return make_refusal(gh_args[0], "", "github", caller.access_domain(), {}, "nexus_github: timeoutSeconds must be 1..3600");
        }
        timeout_s = static_cast<int>(tv->int_val);
    }

    std::string repo;
    bool writes = false;
    if (const std::string floor_err = github_security_floor(gh_args, repo, writes); !floor_err.empty()) {
        return make_refusal(gh_args[0], repo, "github." + gh_args[0], caller.access_domain(), {}, floor_err);
    }

    PolicyQuery pq{caller, "nexus_github", gh_args[0], repo, writes, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, dec.reason);

    std::string cfg_err;
    if (!validate_broker_private_path(dir.github_config_dir, "github_config_dir", cfg_err)) {
        return make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, "GITHUB REFUSED: " + cfg_err);
    }

    std::string cfg_why;
    if (!validate_gh_config_dir(dir.github_config_dir, cfg_why)) {
        return make_refusal(gh_args[0], repo, dec.capability, dec.domain, dec.key_names, cfg_why);
    }

    CommandSpec spec;
    spec.program = "/usr/bin/gh";
    spec.cwd = dir.github_config_dir;
    spec.argv.emplace_back("gh");
    spec.argv.insert(spec.argv.end(), gh_args.begin(), gh_args.end());
    spec.env = clean_gh_env(inherited_env, dir, dir.github_config_dir);

    const CommandOutput out = runner.run(spec, timeout_s, {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "GITHUB ERROR: " + out.spawn_error, dec.capability, repo, gh_args[0],
                                 dec.domain, dec.key_names};
    }
    std::string text = out.stdout_text;
    if (!out.stderr_text.empty()) { if (!text.empty() && text.back() != '\n') text.push_back('\n'); text += out.stderr_text; }
    return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false,
                             text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
                             dec.capability, repo, gh_args[0], dec.domain, dec.key_names};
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
    CommandSpec spec;
    spec.program = dir.nova_bin_dir + "/nova-secrets";
    spec.argv.push_back(spec.program);
    split_ws_words(action, spec.argv);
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

BrokerInfraResult handle_session_open(const CallerContext& caller, const JsonValue& args,
                                      const PolicyEvaluator& policy, SessionManagerHost* session_host) {
    static const std::set<std::string_view> allowed = {"name", "brief"};
    static const std::set<std::string_view> spoof = {
        "ai", "account", "owner", "session_id", "is_admin", "admin", "is_child", "focus_steal", "auto_close_on_turn_end",
    };
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) return make_refusal("open", "", "session.open", caller.access_domain(), {}, why);
    std::string name, brief;
    if (!args.get_string("name", name) || !valid_session_name(name, why)) {
        return make_refusal("open", name, "session.open", caller.access_domain(), {}, why.empty() ? "refused: name string is required" : why);
    }
    if (!args.get_string("brief", brief) || !valid_session_brief(brief, why)) {
        return make_refusal("open", name, "session.open", caller.access_domain(), {}, why.empty() ? "refused: brief string is required" : why);
    }
    PolicyQuery pq{caller, "nexus_session_open", "open", name, true, args};
    const PolicyDecision dec = policy.evaluate(pq);
    if (!dec.allowed) return make_refusal("open", name, dec.capability, dec.domain, dec.key_names, dec.reason);
    if (session_host == nullptr) return make_refusal("open", name, dec.capability, dec.domain, {}, "refused: session manager host unavailable");

    SessionOpenRequest req;
    req.ai = caller.ai_name;
    req.account = caller.bound_account();
    req.parent_session_id = caller.session_id;
    req.name = name;
    req.brief = brief;
    req.focus_steal = false;
    req.auto_close_on_turn_end = false;
    const SessionOpenResult res = session_host->open_secondary_session(req);
    if (!res.ok) {
        return BrokerInfraResult{false, res.refused, "refused: " + (res.error.empty() ? "session open failed" : res.error),
                                 dec.capability, name, "open", dec.domain, {}};
    }
    return make_ok("open", res.session_id, dec.capability, dec.domain, {},
                   "Opened secondary session '" + name + "' (" + res.session_id + ") for " + caller.ai_name);
}

namespace {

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
    if (dir.config_sidecar.empty()) {
        // A missing local catalog must never redirect a structured write to the fleet registry.
        return refuse("nexus_config: local config helper is not configured");
    }
    if (dir.server_dir.empty() || dir.server_dir.front() != '/' || has_ctrl_or_nul(dir.server_dir) ||
        dir.config_sidecar.front() != '/' || has_ctrl_or_nul(dir.config_sidecar)) {
        return refuse("nexus_config: missing server binding");
    }
    if (writes && !tool_grants_allow(dir.server_dir + "/tool-grants", caller.ai_name, grant)) {
        return refuse(capability_refusal({}, caller.ai_name, grant));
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
    const NovaConfigPlan plan = plan_registry_call(caller, args, granted, {}, inherited_env);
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

}  // namespace

BrokerInfraResult handle_nova_bridge(const CallerContext& caller, std::string_view tool_name, const JsonValue& args,
                                     const PolicyEvaluator& policy, const BrokerDirectory& dir, ProcessRunner& runner,
                                     const std::vector<std::string>& inherited_env) {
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
    static const std::set<std::string_view> allowed = {
        "action", "args", "to", "subject", "body", "re", "id", "tool", "name", "full",
        "query", "text", "waitSeconds", "timeoutSeconds",
    };
    static const std::set<std::string_view> spoof = {
        "as", "from", "ai", "ai_name", "caller", "caller_ai", "account", "owner", "is_admin", "admin", "session_id",
    };
    std::string why;
    if (!check_unknown_keys(args, allowed, spoof, why)) {
        return make_refusal("", "", "bridge." + std::string(tool_name), caller.access_domain(), {}, why);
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

    const CommandOutput out = runner.run(spec, timeout_s, {});
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "NOVA BRIDGE ERROR (" + bin_name + "): " + out.spawn_error,
                                 dec.capability, bin_name, action, dec.domain, dec.key_names};
    }
    std::string text = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!text.empty() && text.back() != '\n') text.push_back('\n');
        text += out.stderr_text;
    }
    return BrokerInfraResult{!out.timed_out && out.exit_code == 0, false,
                             text.empty() ? ("Exit " + std::to_string(out.exit_code)) : text,
                             dec.capability, bin_name, action, dec.domain, dec.key_names};
}

}  // namespace nexus::app::broker
