#include <filesystem>
#include "wall_spec.h"
#include "startup_text.h"
#include "rooms.h"
#include "muse_resume_read.h"

#include "common/ai_name.h"
#include "wall/kept_out.h"
#include "wall/nexus_dirs.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <initializer_list>
#include <sstream>

#include "json.h"
#include <chrono>
#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <filesystem>
#include <fstream>
#endif

namespace nexus::app::drivers {

namespace {

// The value of an environment variable, empty when unset. MSVC's /WX build refuses std::getenv (C4996).
std::string read_env(const char* name) {
#if defined(_WIN32)
    char* value = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) return {};
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

bool starts_with(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}

bool contains_case_insensitive(std::string_view s, std::string_view sub) {
    if (sub.empty()) return true;
    if (s.size() < sub.size()) return false;
    for (std::size_t i = 0; i + sub.size() <= s.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < sub.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(s[i + j])) !=
                std::tolower(static_cast<unsigned char>(sub[j]))) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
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

std::string normalize_abs(std::string_view p) {
    if (p.empty()) return {};
    std::string prefix;
    std::size_t i = 0;
    if (is_drive_abs(p)) {
        prefix.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(p[0]))));
        prefix.push_back(':');
        i = 2;
    }
    std::vector<std::string_view> parts;
    while (i < p.size()) {
        while (i < p.size() && (p[i] == '/' || p[i] == '\\')) ++i;
        std::size_t j = i;
        while (j < p.size() && p[j] != '/' && p[j] != '\\') ++j;
        if (j > i) {
            const std::string_view seg = p.substr(i, j - i);
            if (seg == "..") {
                if (!parts.empty()) parts.pop_back();
            } else if (seg != ".") {
                parts.push_back(seg);
            }
        }
        i = j;
    }
    if (parts.empty()) return prefix + "/";
    std::string out = prefix;
    for (auto seg : parts) {
        out.push_back('/');
        out.append(seg.data(), seg.size());
    }
    return out;
}

bool path_prefix_match(std::string_view a, std::string_view p) {
#if defined(_WIN32)
    if (a.size() < p.size()) return false;
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(p[i]))) {
            return false;
        }
    }
    return true;
#else
    return starts_with(a, p);
#endif
}

bool path_equal(std::string_view a, std::string_view b) {
    return a.size() == b.size() && path_prefix_match(a, b);
}

bool is_fs_root(std::string_view p) {
    return p == "/" || (p.size() == 3 && p[1] == ':' && p[2] == '/');
}

bool is_under_or_equal(std::string_view path, std::string_view root) {
    if (root == "/") return !path.empty() && path[0] == '/';
    if (is_fs_root(root)) return path_prefix_match(path, root);
    if (path_equal(path, root)) return true;
    return path_prefix_match(path, root) && path.size() > root.size() && path[root.size()] == '/';
}

bool is_valid_ai_name(std::string_view name) {
    if (name.empty() || name.size() > 64) return false;
    const unsigned char first = static_cast<unsigned char>(name.front());
    if (!(std::isalnum(first) || first == '_')) return false;
    for (unsigned char c : name) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return ai_name::windows_alias_reason(name) == nullptr;
}

std::string join_root(std::string_view norm_root, std::string_view rel) {
    std::string out(norm_root);
    if (!out.empty() && out.back() == '/') out.pop_back();
    out.append(rel.data(), rel.size());
    return out;
}

bool is_default_memory_place(std::string_view norm_mem, std::string_view norm_home) {
    for (const char* rel_ais : {"/.nexus/server/ais/", "/.nexus/ais/"}) {
        const std::string ais_top = join_root(norm_home, rel_ais);
        if (!path_prefix_match(norm_mem, ais_top)) continue;
        const std::string_view rest = norm_mem.substr(ais_top.size());
        const std::size_t slash = rest.find('/');
        if (slash == std::string_view::npos) continue;
        const std::string_view ai = rest.substr(0, slash);
        const std::string_view tail = rest.substr(slash + 1);
        if (is_valid_ai_name(ai) && tail == "memory") return true;
    }
    // A server that keeps its state in a directory of its own beside the first one's: where an import brought an AI's memory
    // (engine/imported_memory.h), or below the directory the AI works in there.
    for (const std::string_view name : wall::kNexusDirs) {
        if (name == ".nexus" || wall::is_wrap_dir_name(name)) continue;
        for (const std::string_view in : {std::string_view("/ais/"), std::string_view("/work/")}) {
            const std::string top = join_root(norm_home, "/" + std::string(name) + std::string(in));
            if (!path_prefix_match(norm_mem, top)) continue;
            const std::string_view rest = norm_mem.substr(top.size());
            const std::size_t slash = rest.find('/');
            if (slash == std::string_view::npos || !is_valid_ai_name(rest.substr(0, slash)) || slash + 1 >= rest.size()) continue;
            if (in == "/work/" || rest.substr(slash + 1) == "memory") return true;
        }
    }
    return false;
}

#if !defined(_WIN32)
Status write_private_file_at(int dir_fd, const std::string& filename, std::string_view content) {
    const std::string tmp = ".nexus-tmp-" + filename;
    ::unlinkat(dir_fd, tmp.c_str(), 0);
    const int fd = ::openat(dir_fd, tmp.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW, 0600);
    if (fd < 0) {
        return Status::failed("cannot stage " + filename + ": errno " + std::to_string(errno));
    }
    std::size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            ::close(fd);
            ::unlinkat(dir_fd, tmp.c_str(), 0);
            return Status::failed("write failed for " + filename + ": errno " + std::to_string(err));
        }
        off += static_cast<std::size_t>(n);
    }
    (void)::fsync(fd);
    ::close(fd);
    if (::renameat(dir_fd, tmp.c_str(), dir_fd, filename.c_str()) != 0) {
        const int err = errno;
        ::unlinkat(dir_fd, tmp.c_str(), 0);
        return Status::failed("renameat failed for " + filename + ": errno " + std::to_string(err));
    }
    return Status::ok();
}

Status open_or_mkdir_chain(const std::string& root, const std::vector<std::string>& parts, int& out_fd) {
    int fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) {
        if (errno != ENOENT) return Status::failed("cannot open directory " + root + ": errno " + std::to_string(errno));
        // Create root recursively if it is inside tmp or a test path: walk segments cautiously without touching parent/..
        std::string cur;
        std::size_t pos = 0;
        while (pos < root.size()) {
            const std::size_t next = root.find('/', pos + 1);
            cur = (next == std::string::npos) ? root : root.substr(0, next);
            if (!cur.empty()) (void)::mkdir(cur.c_str(), 0700);
            if (next == std::string::npos) break;
            pos = next;
        }
        fd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) return Status::failed("cannot open created directory " + root);
    }
    for (const auto& part : parts) {
        if (::mkdirat(fd, part.c_str(), 0700) != 0 && errno != EEXIST) {
            const int err = errno;
            ::close(fd);
            return Status::failed("mkdirat " + part + " failed: errno " + std::to_string(err));
        }
        const int next_fd = ::openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        ::close(fd);
        if (next_fd < 0) {
            return Status::failed("openat " + part + " failed (symlink/permissions): errno " + std::to_string(errno));
        }
        struct stat st{};
        if (::fstat(next_fd, &st) != 0 || st.st_uid != ::getuid() || (st.st_mode & 0022u) != 0) {
            ::close(next_fd);
            return Status::refused("directory " + part + " has unsafe ownership or group/world write bits");
        }
        fd = next_fd;
    }
    out_fd = fd;
    return Status::ok();
}
#else
Status write_win32_file(const std::filesystem::path& dir, const std::string& filename, std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return Status::failed("cannot create directory " + dir.string() + ": " + ec.message());
    if (std::filesystem::is_symlink(dir, ec)) {
        return Status::refused("directory is symlink: " + dir.string());
    }
    const std::filesystem::path target = dir / filename;
    if (std::filesystem::is_symlink(target, ec)) {
        return Status::refused("target is symlink: " + target.string());
    }
    const std::filesystem::path tmp = dir / (".nexus-tmp-" + filename);
    std::filesystem::remove(tmp, ec);
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return Status::failed("cannot stage " + target.string());
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) return Status::failed("write failed for " + target.string());
    }
    std::filesystem::rename(tmp, target, ec);
    if (ec) {
        std::error_code ec2;
        std::filesystem::remove(tmp, ec2);
        return Status::failed("rename failed for " + target.string() + ": " + ec.message());
    }
    return Status::ok();
}
#endif

std::string trim_copy(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::string build_macos_antigravity_profile(bool with_project, bool with_child_socket = false) {
    std::string p =
        "(version 1)\n"
        "(deny default)\n"
        "(import \"system.sb\")\n"
        "(allow signal (target self))\n"
        "(allow process-info* (target self))\n"
        "(allow process-fork)\n"
        "(allow process-exec file-read* file-map-executable (literal (param \"BINARY\")))\n"
        "(allow file-read-metadata (path-ancestors (param \"ACCOUNT\")) (path-ancestors (param \"BINARY\")))\n"
        "(allow file-read* (literal (param \"ACCOUNT\")) (subpath (param \"ROOM\"))\n"
        "    (literal \"/private/etc/hosts\") (literal \"/private/etc/resolv.conf\")\n"
        "    (literal \"/private/var/run/resolv.conf\"))\n"
        "(allow file-read* file-write* (subpath (param \"DATA\")) (subpath (param \"TMP\")))\n"
        "(allow file-ioctl)\n"
        "(allow file-read* file-write-data (literal \"/dev/tty\"))\n"
        "(allow mach-lookup (global-name \"com.apple.SystemConfiguration.configd\")\n"
        "    (global-name \"com.apple.dnssd.service\"))\n"
        "(deny mach-lookup (global-name-prefix \"com.apple.securityd\")\n"
        "    (global-name-prefix \"com.apple.security.\") (global-name-prefix \"com.apple.AppSSO\"))\n"
        "(allow network-outbound (literal \"/private/var/run/mDNSResponder\") (remote tcp \"*:443\")\n"
        "    (remote tcp \"localhost:*\"))\n"
        "(allow network-inbound network-bind (local tcp \"localhost:*\"))\n";
    if (with_project) {
        p += "(allow process-exec file-read* file-map-executable (literal \"/usr/bin/nc\"))\n";
        p += "(allow network-outbound (literal (param \"SOCKET\")))\n";
        if (with_child_socket) {
            p += "(allow network-outbound (literal (param \"SOCKET_CHILD\")))\n";
        }
    }
    return p;
}

std::string project_room_lines(std::string_view project) {
    if (project.empty()) return {};
    return "\n\nYour assigned project is " + std::string(project) +
           ": use the nexus_project project_shell tool there for files, Git, builds and tests. "
           "The workspace and command directory Antigravity names (a room/project-... folder) is "
           "nexus's configuration room, not your project: never read or write files there.";
}

} // namespace

bool is_api_key_var(std::string_view name) {
    if (name == "CLAUDE_CONFIG_DIR" || name == "CLAUDECODE" || name == "AWS_BEARER_TOKEN_BEDROCK" ||
        name == "SSH_AUTH_SOCK" || name == "SSH_AGENT_PID") {
        return true;
    }
    if (starts_with(name, "ANTHROPIC_") || starts_with(name, "CLAUDE_CODE_")) return true;
    const bool pfx = starts_with(name, "VERTEX_") || starts_with(name, "BEDROCK_") ||
                     starts_with(name, "FOUNDRY_") || starts_with(name, "AZURE_FOUNDRY_");
    return pfx && (contains_case_insensitive(name, "KEY") || contains_case_insensitive(name, "TOKEN"));
}

bool is_credential_var(std::string_view name) {
    if (starts_with(name, "AWS_") || name == "SSH_AUTH_SOCK" || name == "SSH_AGENT_PID") return true;
    static constexpr std::string_view kNeedles[] = {
        "TOKEN", "SECRET", "PASSWORD", "PASSWD", "PASSPHRASE", "CREDENTIAL",
        "API_KEY", "APIKEY", "ACCESS_KEY", "ACCESSKEY", "PRIVATE_KEY", "PRIVATEKEY"
    };
    for (auto n : kNeedles) {
        if (contains_case_insensitive(name, n)) return true;
    }
    return false;
}

std::map<std::string, std::string> scrub_api_key_vars(const std::map<std::string, std::string>& env,
                                                        std::vector<std::string>* removed) {
    std::map<std::string, std::string> out;
    if (removed) removed->clear();
    for (const auto& [k, v] : env) {
        if (is_api_key_var(k)) {
            if (removed) removed->push_back(k);
        } else {
            out.emplace(k, v);
        }
    }
    return out;
}

std::map<std::string, std::string> strip_credential_vars(const std::map<std::string, std::string>& env,
                                                         std::vector<std::string>* removed) {
    std::map<std::string, std::string> out;
    if (removed) removed->clear();
    for (const auto& [k, v] : env) {
        if (is_credential_var(k)) {
            if (removed) removed->push_back(k);
        } else {
            out.emplace(k, v);
        }
    }
    return out;
}

namespace {

bool has_control_byte(std::string_view v) {
    for (const char ch : v) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

// An absolute POSIX path with no "." or ".." part, without its trailing slashes; empty when `p` is not one.
std::string clean_absolute_path(std::string_view p) {
    if (p.empty() || p.front() != '/' || has_control_byte(p)) return {};
    std::string out;
    std::size_t pos = 1;
    while (pos <= p.size()) {
        const std::size_t slash = p.find('/', pos);
        const std::string_view part = p.substr(pos, slash == std::string_view::npos ? std::string_view::npos : slash - pos);
        if (part == "." || part == "..") return {};
        if (!part.empty()) {
            out.push_back('/');
            out.append(part);
        }
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return out.empty() ? std::string("/") : out;
}

// Whether `path` (clean, absolute) is one of `reach` or inside one of them.
bool inside_reach(const std::string& path, const std::vector<std::string>& reach) {
    for (const std::string& raw : reach) {
        const std::string root = clean_absolute_path(raw);
        if (root.empty()) continue;
        if (root == "/" || path == root) return true;
        if (path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/') {
            return true;
        }
    }
    return false;
}

bool plain_user_name(std::string_view v) {
    if (v.empty() || v.size() > 256 || has_control_byte(v)) return false;
    for (const char ch : v) {
        if (ch == '/' || ch == '=' || ch == ':' || ch == ' ') return false;
    }
    return true;
}

bool plain_term_name(std::string_view v) {
    if (v.empty() || v.size() > 64) return false;
    for (const char ch : v) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
                        ch == '.' || ch == '_' || ch == '+' || ch == '-';
        if (!ok) return false;
    }
    return true;
}

}  // namespace

std::map<std::string, std::string> driver_base_env(Harness harness, const EngineEnvLookup& engine_env, bool admin,
                                                   const std::vector<std::string>& walled_reach) {
#if defined(_WIN32)
    constexpr char kListSeparator = ';';
    constexpr bool kPosixPaths = false;  // no /bin or /usr/bin to name
#else
    constexpr char kListSeparator = ':';
    constexpr bool kPosixPaths = true;
#endif
    std::map<std::string, std::string> env;
    switch (harness) {
        case Harness::Grok:
        case Harness::Antigravity:
        case Harness::Muse:
            // v1's process_env: a fixed PATH, none of the engine's names, the same for every seat.
            if constexpr (kPosixPaths) env["PATH"] = std::string(kRpcHarnessPath);
            return env;
        case Harness::Codex:
            if constexpr (!kPosixPaths) return env;
            break;
        case Harness::Claude:
        case Harness::Mock:
            break;
    }

    auto engine_value = [&](std::string_view name) -> std::optional<std::string> {
        if (!engine_env) return std::nullopt;
        std::optional<std::string> v = engine_env(name);
        if (!v.has_value() || v->empty() || has_control_byte(*v)) return std::nullopt;
        return v;
    };

    if (std::optional<std::string> path = engine_value("PATH")) {
        if (admin) {
            env["PATH"] = *path;
        } else {
            std::string kept;
            std::vector<std::string> seen;
            std::size_t pos = 0;
            while (pos <= path->size()) {
                const std::size_t sep = path->find(kListSeparator, pos);
                const std::string entry = clean_absolute_path(
                    std::string_view(*path).substr(pos, sep == std::string::npos ? std::string::npos : sep - pos));
                if (!entry.empty() && inside_reach(entry, walled_reach) &&
                    std::find(seen.begin(), seen.end(), entry) == seen.end()) {
                    if (!kept.empty()) kept.push_back(kListSeparator);
                    kept += entry;
                    seen.push_back(entry);
                }
                if (sep == std::string::npos) break;
                pos = sep + 1;
            }
            if (!kept.empty()) env["PATH"] = kept;
        }
    }
    if constexpr (kPosixPaths) {
        env.try_emplace("PATH", harness == Harness::Codex ? kRpcHarnessPath : kDriverFallbackPath);
    }
    if (harness == Harness::Codex) return env;

    for (const std::string_view name : {std::string_view("USER"), std::string_view("LOGNAME")}) {
        if (std::optional<std::string> v = engine_value(name); v.has_value() && plain_user_name(*v)) {
            env[std::string(name)] = *v;
        }
    }

    if (std::optional<std::string> shell = engine_value("SHELL")) {
        const std::string clean = clean_absolute_path(*shell);
        if (admin && !clean.empty()) {
            env["SHELL"] = *shell;
        } else if (!clean.empty() && inside_reach(clean, walled_reach)) {
            env["SHELL"] = clean;
        }
    }

    if (std::optional<std::string> term = engine_value("TERM"); term.has_value() && plain_term_name(*term)) {
        env["TERM"] = *term;
    }
    if (harness == Harness::Claude && admin) {
        for (std::string_view name : kClaudeAdminHomeEnvNames) {
            if (std::optional<std::string> value = engine_value(name)) env[std::string(name)] = *value;
        }
    }
    return env;
}

void add_no_keychain_git_env(std::map<std::string, std::string>& env) {
    env["GIT_TERMINAL_PROMPT"] = "0";
    env["GIT_ASKPASS"] = "/usr/bin/false";
    env["SSH_ASKPASS"] = "/usr/bin/false";
    std::size_t count = 0;
    if (const auto it = env.find("GIT_CONFIG_COUNT"); it != env.end()) {
        const std::string& c = it->second;
        const bool digits = !c.empty() && c.size() <= 4 &&
                            std::all_of(c.begin(), c.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
        if (digits) {
            count = static_cast<std::size_t>(std::stoul(c));
        } else {
            for (auto e = env.begin(); e != env.end();) {
                if (e->first.rfind("GIT_CONFIG_KEY_", 0) == 0 || e->first.rfind("GIT_CONFIG_VALUE_", 0) == 0) {
                    e = env.erase(e);
                } else {
                    ++e;
                }
            }
            env.erase("GIT_CONFIG_COUNT");
        }
    }
    std::optional<std::string> last_helper;
    for (std::size_t n = 0; n < count; ++n) {
        const auto key = env.find("GIT_CONFIG_KEY_" + std::to_string(n));
        if (key == env.end() || key->second != "credential.helper") continue;
        const auto value = env.find("GIT_CONFIG_VALUE_" + std::to_string(n));
        last_helper = value == env.end() ? std::string() : value->second;
    }
    if (last_helper.has_value() && last_helper->empty()) return;
    env["GIT_CONFIG_KEY_" + std::to_string(count)] = "credential.helper";
    env["GIT_CONFIG_VALUE_" + std::to_string(count)] = "";
    env["GIT_CONFIG_COUNT"] = std::to_string(count + 1);
}

void add_git_settings_env(std::map<std::string, std::string>& env, const GitSettings& git) {
    std::size_t count = 0;
    if (const auto it = env.find("GIT_CONFIG_COUNT"); it != env.end()) count = static_cast<std::size_t>(std::stoul(it->second));
    for (const auto& [key, value] : git.config) {
        env["GIT_CONFIG_KEY_" + std::to_string(count)] = key;
        env["GIT_CONFIG_VALUE_" + std::to_string(count)] = value;
        ++count;
    }
    if (count > 0) env["GIT_CONFIG_COUNT"] = std::to_string(count);
    for (const auto& [name, value] : git.environment) env[name] = value;
}

std::map<std::string, std::string> build_process_env(Harness harness, std::string_view account_home,
                                                     const std::map<std::string, std::string>& base_env,
                                                     bool admin, std::optional<int> claude_token_fd,
                                                     std::string_view wall_tmp_dir) {
    std::map<std::string, std::string> env = scrub_api_key_vars(base_env);
    if (!admin) {
        env = strip_credential_vars(env);
    }
    const std::string home(account_home);
    if (!home.empty() && !(harness == Harness::Claude && admin)) {
        env["HOME"] = home;
        env["XDG_CONFIG_HOME"] = home + "/.config";
        env["XDG_DATA_HOME"] = home + "/.local/share";
        env["XDG_CACHE_HOME"] = home + "/.cache";
        env["XDG_STATE_HOME"] = home + "/.local/state";
    }
    env["LANG"] = "en_US.UTF-8";
    env["BROWSER"] = "/usr/bin/false";

    const std::string empty_home_tmp =
        !wall_tmp_dir.empty() ? std::string(wall_tmp_dir) : (admin ? std::string("/tmp") : std::string{});
    std::string tmp_dir;
    switch (harness) {
        case Harness::Claude:
            if (!home.empty()) env["CLAUDE_CONFIG_DIR"] = home + "/.claude";
            tmp_dir = home.empty() ? empty_home_tmp : (home + "/tmp");
            if (!tmp_dir.empty() && env.find("CLAUDE_CODE_TMPDIR") == env.end()) {
                env["CLAUDE_CODE_TMPDIR"] = tmp_dir;
            }
            if (claude_token_fd.has_value()) {
                env["CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR"] = std::to_string(*claude_token_fd);
            }
            break;
        case Harness::Codex:
            if (!home.empty()) env["CODEX_HOME"] = home + "/.codex";
            tmp_dir = home.empty() ? empty_home_tmp : (home + "/tmp");
            break;
        case Harness::Antigravity:
            env["AGY_CLI_FORCE_FILE_TOKEN_STORAGE"] = "1";
            tmp_dir = !home.empty() ? (home + "/tmp") : (!wall_tmp_dir.empty() ? std::string(wall_tmp_dir) : std::string{});
            break;
        case Harness::Grok:
            if (!home.empty()) {
                env["GROK_HOME"] = home + "/.grok";
                tmp_dir = home + "/.grok/tmp";
            } else if (!wall_tmp_dir.empty()) {
                tmp_dir = std::string(wall_tmp_dir);
            }
            env["GROK_MAX_MCP_OUTPUT_BYTES"] = std::to_string(kGrokMcpOutputBytes);
            break;
        case Harness::Muse:
            env["TBH_CREDENTIAL_BACKEND"] = "file";
            tmp_dir = !home.empty() ? (home + "/tmp") : (!wall_tmp_dir.empty() ? std::string(wall_tmp_dir) : std::string{});
            break;
        case Harness::Mock:
            tmp_dir = !home.empty() ? (home + "/tmp") : (!wall_tmp_dir.empty() ? std::string(wall_tmp_dir) : std::string{});
            break;
    }

    // Every vendor harness's git and ssh, as v1's: no prompt, no credential helper (row 1.20). Not Mock, which is
    // no vendor's and runs no git.
    if (harness != Harness::Mock) add_no_keychain_git_env(env);

    if (!tmp_dir.empty()) {
        env["TMPDIR"] = tmp_dir;
        env["TMPPREFIX"] = tmp_dir + "/zsh";
        env["PYTHONPYCACHEPREFIX"] = tmp_dir + "/pycache";
    }
    const std::string cache_dir =
        !home.empty() ? (home + "/.cache") : (!tmp_dir.empty() ? (tmp_dir + "/cache") : std::string{});
    if (!cache_dir.empty()) {
        if (env.find("GOCACHE") == env.end()) env["GOCACHE"] = cache_dir + "/go-build";
        if (env.find("GOPATH") == env.end()) env["GOPATH"] = cache_dir + "/go";
        if (env.find("GOMODCACHE") == env.end()) env["GOMODCACHE"] = cache_dir + "/go/pkg/mod";
        if (env.find("GOENV") == env.end()) env["GOENV"] = cache_dir + "/go/env";
        if (env.find("CARGO_HOME") == env.end()) env["CARGO_HOME"] = cache_dir + "/cargo";
        if (env.find("PIP_CACHE_DIR") == env.end()) env["PIP_CACHE_DIR"] = cache_dir + "/pip";
        if (env.find("npm_config_cache") == env.end() && env.find("NPM_CONFIG_CACHE") == env.end()) {
            env["npm_config_cache"] = cache_dir + "/npm";
        }
    }
    return env;
}

Status validate_memory_dir(std::string_view memory_dir, std::string_view server_home,
                           const std::vector<std::string>& keep_out,
                           std::string_view core_root) {
    if (!is_abs_path(memory_dir) || !is_abs_path(server_home)) {
        return Status::refused("AI memory directory and server HOME must be absolute paths");
    }
    auto fold_firmlink = [](std::string p) -> std::string {
        static constexpr std::string_view kFirmlink = "/System/Volumes/Data";
        if (p == kFirmlink) return "/";
        if (p.size() > kFirmlink.size() &&
            std::string_view(p).substr(0, kFirmlink.size()) == kFirmlink &&
            p[kFirmlink.size()] == '/') {
            return p.substr(kFirmlink.size());
        }
        return p;
    };
    auto detect_case_fold = [&](const std::string& p) -> bool {
#if !defined(_WIN32) && defined(_PC_CASE_SENSITIVE)
        std::string cur = fold_firmlink(p);
        for (int depth = 0; depth < 64 && !cur.empty(); ++depth) {
            errno = 0;
            const long cs = ::pathconf(cur.c_str(), _PC_CASE_SENSITIVE);
            if (cs == 1) return false;
            if (cs == 0) return true;
            if (cur == "/") break;
            const std::size_t slash = cur.rfind('/');
            if (slash == std::string::npos) break;
            cur = (slash == 0) ? std::string("/") : cur.substr(0, slash);
        }
#else
        (void)p;
#endif
#if defined(__APPLE__)
        return true;
#else
        return false;
#endif
    };
    auto fold_path = [&](std::string p, bool cf) -> std::string {
        p = fold_firmlink(std::move(p));
        if (cf) {
            for (char& ch : p) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        return p;
    };
    auto canon_or_norm = [](std::string_view raw) -> std::string {
        std::error_code ec;
        std::filesystem::path p = std::filesystem::weakly_canonical(std::filesystem::path(raw), ec);
        if (!ec && !p.empty()) return normalize_abs(p.generic_string());
        return normalize_abs(raw);
    };
    const std::string raw_lex_mem = fold_firmlink(normalize_abs(memory_dir));
    const std::string raw_lex_home = fold_firmlink(normalize_abs(server_home));
    const std::string raw_canon_mem = fold_firmlink(canon_or_norm(memory_dir));
    const std::string raw_canon_home = fold_firmlink(canon_or_norm(server_home));
    const bool cf = detect_case_fold(raw_canon_mem) || detect_case_fold(raw_canon_home);

    const std::string lex_mem = fold_path(raw_lex_mem, cf);
    const std::string lex_home = fold_path(raw_lex_home, cf);
    const std::string canon_mem = fold_path(raw_canon_mem, cf);
    const std::string canon_home = fold_path(raw_canon_home, cf);

    auto check_pair = [&](const std::string& mem, const std::string& home,
                          const std::string& exact_mem, const std::string& exact_home) -> Status {
        if (is_fs_root(mem) || is_under_or_equal(home, mem)) {
            return Status::refused("AI memory directory cannot be root, HOME, or an ancestor of HOME: " + exact_mem);
        }
        const std::string ssh_dir = join_root(home, "/.ssh");
        if (is_under_or_equal(mem, ssh_dir)) {
            return Status::refused("AI memory directory cannot reside inside ~/.ssh: " + exact_mem);
        }
        const std::string nova_secrets_dir = join_root(home, "/.config/nova-secrets");
        if (is_under_or_equal(mem, nova_secrets_dir) || is_under_or_equal(nova_secrets_dir, mem)) {
            return Status::refused("AI memory directory cannot touch ~/.config/nova-secrets: " + exact_mem);
        }
        const std::string nova_bus_dir = join_root(home, "/.config/nova-bus");
        if (is_under_or_equal(mem, nova_bus_dir) || is_under_or_equal(nova_bus_dir, mem)) {
            return Status::refused("AI memory directory cannot touch ~/.config/nova-bus: " + exact_mem);
        }
        for (const std::string& own : wall::nexus_dirs(home, {})) {
            if (is_under_or_equal(mem, own) && !is_default_memory_place(exact_mem, exact_home)) {
                return Status::refused("AI memory directory inside Nexus's own (" + own +
                                       ") must be the place the server gives it, ais/<AI>/memory: " + exact_mem);
            }
        }
        auto check_core_overlap = [&](std::string_view raw_core) -> Status {
            if (raw_core.empty() || !is_abs_path(raw_core)) return Status::ok();
            const std::string lex_core = fold_path(normalize_abs(raw_core), cf);
            const std::string can_core = fold_path(canon_or_norm(raw_core), cf);
            if ((!is_fs_root(lex_core) && (is_under_or_equal(mem, lex_core) || is_under_or_equal(lex_core, mem))) ||
                (!is_fs_root(can_core) && (is_under_or_equal(mem, can_core) || is_under_or_equal(can_core, mem)))) {
                return Status::refused("AI memory directory cannot overlap supervisor core root: " + exact_mem);
            }
            return Status::ok();
        };
        if (Status cs = check_core_overlap(core_root); !cs.is_ok()) return cs;
        for (const char* var : {"NEXUS_CORE_HOME", "NEXUS_APP_ROOT"}) {
            if (const std::string env_core = read_env(var); !env_core.empty()) {
                if (Status cs = check_core_overlap(env_core); !cs.is_ok()) return cs;
            }
        }
        return Status::ok();
    };
    if (Status s = check_pair(lex_mem, lex_home, raw_lex_mem, raw_lex_home); !s.is_ok()) return s;
    if (Status s = check_pair(canon_mem, canon_home, raw_canon_mem, raw_canon_home); !s.is_ok()) return s;
    if (std::string why = wall::kept_out_refusal(keep_out, {{"memory directory", std::string(memory_dir)}}); !why.empty()) {
        return Status::refused(std::move(why));
    }
    for (const auto& k : keep_out) {
        if (!is_abs_path(k)) continue;
        const std::string norm_k = fold_path(normalize_abs(k), cf);
        const std::string canon_k = fold_path(canon_or_norm(k), cf);
        if (is_under_or_equal(lex_mem, norm_k) || is_under_or_equal(norm_k, lex_mem) ||
            is_under_or_equal(canon_mem, canon_k) || is_under_or_equal(canon_k, canon_mem)) {
            return Status::refused("AI memory directory overlaps kept-out path: " + k);
        }
    }
    return Status::ok();
}

std::string render_antigravity_settings_json() {
    // v1.0.80 antigravity_account._SETTINGS, byte for byte (json.dumps, then a newline): agy's own tools denied, every
    // MCP call an ask, never a deny, so agy asks nexus (session/request_permission) and nexus's answer is the guard.
    // agy 1.5.30 applies a deny of mcp(*) before asking, which refused every nexus tool (v1 #1773).
    return "{\"useG1Credits\": true, \"permissions\": {\"deny\": [\"read_file(*)\", \"write_file(*)\", "
           "\"command(*)\", \"read_url(*)\", \"execute_url(*)\"], \"ask\": [\"mcp(*)\"]}}\n";
}

std::string render_antigravity_dialogue_agent_md() {
    return "---\n"
           "name: nexus-dialogue\n"
           "description: nexus text conversation\n"
           "mainAgent: true\n"
           "subagent: false\n"
           "commandExecutionPolicy: \"off\"\n"
           "inheritMcp: false\n"
           "inheritCustomizations: false\n"
           "tools:\n"
           "  - send_message\n"
           "---\n"
           "Reply to the conversation using the AI's supplied standing instructions.\n";
}

std::string render_antigravity_project_agent_md(const AntigravityRoomConfig& cfg) {
    // v1.0.80 antigravity_account._PROJECT_AGENT, and write_project_agents' additions to it.
    std::string body =
        "---\n"
        "name: nexus-project\n"
        "description: nexus text conversation\n"
        "mainAgent: true\n"
        "subagent: false\n"
        "commandExecutionPolicy: \"off\"\n"
        "inheritMcp: true\n"
        "inheritCustomizations: true\n"
        "tools:\n"
        "  - send_message\n"
        "  - invoke_subagent\n"
        "  - manage_subagents\n"
        "---\n"
        "Reply to the conversation using the AI's supplied standing instructions.\n";
    body += project_room_lines(cfg.project_dir);
    if (!cfg.instructions.empty()) {
        // v1: re.search(r"^Home checkout: (/[^\n]+)$", instructions, re.MULTILINE).
        std::string home;
        constexpr std::string_view kHome = "Home checkout: /";
        for (std::size_t at = 0; at <= cfg.instructions.size() && home.empty();) {
            const std::size_t end = std::min(cfg.instructions.find('\n', at), cfg.instructions.size());
            const std::string_view line = std::string_view(cfg.instructions).substr(at, end - at);
            if (line.size() > kHome.size() && line.substr(0, kHome.size()) == kHome) {
                home = std::string(line.substr(kHome.size() - 1));
            }
            at = end + 1;
        }
        body += "\n\nYour standing instructions are appended to this prompt";
        if (!home.empty()) body += " from the files of your home checkout, " + home;
        body += ". If they are no longer in your context (after a compaction), read those files again before you act.";
    }
    return body;
}

std::string render_antigravity_worker_agent_md(const AntigravityRoomConfig& cfg) {
    // v1.0.80 antigravity_account._WORKER_AGENT: the parent's served tools (inheritMcp) and send_message, no command,
    // file or sub-agent tool of agy's own; and write_project_agents' additions: the project, and the AI's standing
    // instructions whole, for a sub-agent inherits none of its parent's customizations.
    std::string body =
        "---\n"
        "name: nexus-worker\n"
        "description: A sub-agent with the same nexus tools as you, for work you hand it\n"
        "mainAgent: false\n"
        "subagent: true\n"
        "commandExecutionPolicy: \"off\"\n"
        "inheritMcp: true\n"
        "inheritCustomizations: false\n"
        "tools:\n"
        "  - send_message\n"
        "---\n"
        "Do the work you are given with your nexus tools, then report what you found. Your project shell starts in "
        "the AI's\nwork directory, whatever folder you start in: that folder is only the harness's private chat "
        "folder.\n";
    body += project_room_lines(cfg.project_dir);
    if (!cfg.instructions.empty()) {
        body += "\n\nThe standing instructions of the AI you work for, which hold for you too:\n\n" + cfg.instructions;
    }
    return body;
}

SeatMcpStdioCommand build_mcp_stdio_command(std::string_view mcp_socket, std::optional<int> dial_fd,
                                            std::string_view mcp_bridge_bin) {
    SeatMcpStdioCommand out;
    if (dial_fd.has_value()) {
        out.command = mcp_bridge_bin.empty() ? "nexus-sandbox" : std::string(mcp_bridge_bin);
        out.args = {"dial", "--fd", std::to_string(*dial_fd)};
    } else if (!mcp_bridge_bin.empty()) {
        out.command = std::string(mcp_bridge_bin);
        out.args = {"dial", "--socket", std::string(mcp_socket)};
    } else {
        out.command = "/usr/bin/nc";
        out.args = {"-U", std::string(mcp_socket)};
    }
    return out;
}

std::string render_claude_mcp_config_json(std::string_view mcp_socket, std::optional<int> dial_fd,
                                          std::string_view mcp_bridge_bin) {
    const auto cmd = build_mcp_stdio_command(mcp_socket, dial_fd, mcp_bridge_bin);
    JsonValue::Array args;
    for (const auto& a : cmd.args) args.emplace_back(a);

    JsonValue::Object server;
    server["type"] = "stdio";
    server["command"] = cmd.command;
    server["args"] = JsonValue(std::move(args));
    // As v1 gave its own server (drivers/claude/src/driver.ts:553-555): its tools are there from the start, never behind a
    // search, and a call runs as long as the AI's own timeoutSeconds says. Without it Claude ends one that is silent for
    // half an hour.
    server["alwaysLoad"] = true;
    server["timeout"] = kClaudeMcpTimeoutMs;

    JsonValue::Object servers;
    servers["nexus"] = JsonValue(std::move(server));

    JsonValue::Object root;
    root["mcpServers"] = JsonValue(std::move(servers));
    return JsonValue(std::move(root)).dump() + "\n";
}

std::vector<std::string> codex_approved_mcp_tools() {
    return {"nexus_roadmap", "nexus_cairn", "nexus_secrets", "nexus_registry", "nexus_bus_status", "nexus_config",
            "nexus_reserve", "nexus_tools", "nexus_bus_send", "nexus_github", "nexus_ssh", "nexus_sprint",
            "nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean", "nexus_ask_secret", "nexus_health",
            "nexus_own", "nexus_duty", "nexus_source", "nexus_rough_edge", "nexus_asked", "nexus_ui",
            "nexus_version", "nexus_discord", "nexus_bsky", "nexus_mail"};
}

std::string render_antigravity_mcp_config_json(std::string_view mcp_socket, std::optional<int> dial_fd,
                                               std::string_view mcp_bridge_bin) {
    const auto cmd = build_mcp_stdio_command(mcp_socket, dial_fd, mcp_bridge_bin);
    JsonValue::Array args;
    for (const auto& a : cmd.args) args.emplace_back(a);

    JsonValue::Object server;
    server["command"] = cmd.command;
    server["args"] = JsonValue(std::move(args));
    server["eager"] = true;

    JsonValue::Object servers;
    servers["nexus_project"] = JsonValue(std::move(server));

    JsonValue::Object root;
    root["mcpServers"] = JsonValue(std::move(servers));
    return JsonValue(std::move(root)).dump() + "\n";
}

Status write_antigravity_room(const AntigravityRoomConfig& cfg) {
    if (cfg.home_dir.empty()) return Status::refused("Antigravity home_dir must not be empty");
#if !defined(_WIN32)
    int tmp_fd = -1;
    Status st = open_or_mkdir_chain(cfg.home_dir, {"tmp"}, tmp_fd);
    if (!st.is_ok()) return st;
    ::close(tmp_fd);

    int cli_fd = -1;
    st = open_or_mkdir_chain(cfg.home_dir, {".gemini", "antigravity-cli"}, cli_fd);
    if (!st.is_ok()) return st;
    st = write_private_file_at(cli_fd, "settings.json", render_antigravity_settings_json());
    ::close(cli_fd);
    if (!st.is_ok()) return st;

    // v1.0.41 (63e052dd): Seed userSettings.useAiCredits = true in <home>/.gemini/config/config.json,
    // preserving existing keys, healing malformed files, and tightening vendor-created 0755 dirs to 0700; the merge is
    // v1.0.80's (merge_antigravity_user_config, rooms.h).
    {
        int cfg_fd = -1;
        st = open_or_mkdir_chain(cfg.home_dir, {".gemini", "config"}, cfg_fd);
        if (!st.is_ok()) return st;
        struct stat cst{};
        if (::fstat(cfg_fd, &cst) == 0 && (cst.st_mode & 0077u) != 0) {
            (void)::fchmod(cfg_fd, 0700);
        }
        std::optional<std::string> existing;
        const int rfd = ::openat(cfg_fd, "config.json", O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
        if (rfd >= 0) {
            struct stat fst{};
            if (::fstat(rfd, &fst) == 0 && S_ISREG(fst.st_mode) && fst.st_uid == ::getuid() &&
                fst.st_nlink == 1 && fst.st_size <= 65536) {
                std::string raw(static_cast<std::size_t>(fst.st_size), '\0');
                const ssize_t nr = raw.empty() ? 0 : ::read(rfd, raw.data(), raw.size());
                if (nr >= 0) {
                    raw.resize(static_cast<std::size_t>(nr));
                    existing = std::move(raw);
                }
            }
            ::close(rfd);
        }
        st = write_private_file_at(cfg_fd, "config.json", merge_antigravity_user_config(existing));
        ::close(cfg_fd);
        if (!st.is_ok()) return st;
    }

    const auto room_parts = [&](std::initializer_list<const char*> tail) {
        std::vector<std::string> parts{"room"};
        if (!cfg.tab_room.empty()) parts.push_back(cfg.tab_room);
        parts.insert(parts.end(), tail.begin(), tail.end());
        return parts;
    };
    int dlg_fd = -1;
    st = open_or_mkdir_chain(cfg.home_dir, room_parts({".agents", "agents", "nexus-dialogue"}), dlg_fd);
    if (!st.is_ok()) return st;
    st = write_private_file_at(dlg_fd, "agent.md", render_antigravity_dialogue_agent_md());
    ::close(dlg_fd);
    if (!st.is_ok()) return st;

    int proj_fd = -1;
    st = open_or_mkdir_chain(cfg.home_dir, room_parts({".agents", "agents", "nexus-project"}), proj_fd);
    if (!st.is_ok()) return st;
    st = write_private_file_at(proj_fd, "agent.md", render_antigravity_project_agent_md(cfg));
    ::close(proj_fd);
    if (!st.is_ok()) return st;

    int wrk_fd = -1;
    st = open_or_mkdir_chain(cfg.home_dir, room_parts({".agents", "agents", "nexus-worker"}), wrk_fd);
    if (!st.is_ok()) return st;
    st = write_private_file_at(wrk_fd, "agent.md", render_antigravity_worker_agent_md(cfg));
    ::close(wrk_fd);
    if (!st.is_ok()) return st;

    if (cfg.include_project_tools && (!cfg.mcp_socket.empty() || cfg.dial_fd.has_value())) {
        int agents_dir_fd = -1;
        st = open_or_mkdir_chain(cfg.home_dir, room_parts({".agents"}), agents_dir_fd);
        if (!st.is_ok()) return st;
        st = write_private_file_at(agents_dir_fd, "mcp_config.json",
                                   render_antigravity_mcp_config_json(cfg.mcp_socket, cfg.dial_fd, cfg.mcp_bridge_bin));
        ::close(agents_dir_fd);
        if (!st.is_ok()) return st;
    }
    return Status::ok();
#else
    namespace fs = std::filesystem;
    const fs::path home(cfg.home_dir);
    std::error_code ec;
    fs::create_directories(home / "tmp", ec);
    if (ec) return Status::failed("cannot create tmp directory: " + ec.message());

    Status st = write_win32_file(home / ".gemini" / "antigravity-cli", "settings.json",
                                 render_antigravity_settings_json());
    if (!st.is_ok()) return st;
    {
        JsonValue::Object us_obj;
        us_obj["useAiCredits"] = true;
        JsonValue::Object root_obj;
        root_obj["userSettings"] = JsonValue(std::move(us_obj));
        st = write_win32_file(home / ".gemini" / "config", "config.json",
                              JsonValue(std::move(root_obj)).dump() + "\n");
        if (!st.is_ok()) return st;
    }

    fs::path room = home / "room";
    if (!cfg.tab_room.empty()) room /= cfg.tab_room;
    const fs::path agents_dir = room / ".agents";
    st = write_win32_file(agents_dir / "agents" / "nexus-dialogue", "agent.md",
                          render_antigravity_dialogue_agent_md());
    if (!st.is_ok()) return st;

    st = write_win32_file(agents_dir / "agents" / "nexus-project", "agent.md",
                          render_antigravity_project_agent_md(cfg));
    if (!st.is_ok()) return st;

    st = write_win32_file(agents_dir / "agents" / "nexus-worker", "agent.md",
                          render_antigravity_worker_agent_md(cfg));
    if (!st.is_ok()) return st;

    if (cfg.include_project_tools && (!cfg.mcp_socket.empty() || cfg.dial_fd.has_value())) {
        st = write_win32_file(agents_dir, "mcp_config.json",
                              render_antigravity_mcp_config_json(cfg.mcp_socket, cfg.dial_fd, cfg.mcp_bridge_bin));
        if (!st.is_ok()) return st;
    }
    return Status::ok();
#endif
}

Status remove_antigravity_mcp_config_nofol(const std::string& home_dir, const std::string& tab_room) {
    if (home_dir.empty()) return Status::ok();
#if !defined(_WIN32)
    const int home_fd = ::open(home_dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (home_fd < 0) {
        if (errno == ENOENT) return Status::ok();
        return Status::refused("Antigravity account_home is a symlink or inaccessible: " + home_dir);
    }
    int room_fd = ::openat(home_fd, "room", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    const int room_err = errno;
    ::close(home_fd);
    if (room_fd < 0) {
        if (room_err == ENOENT) return Status::ok();
        return Status::refused("Antigravity room directory is a symlink or inaccessible");
    }
    if (!tab_room.empty()) {
        const int tab_fd = ::openat(room_fd, tab_room.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int tab_err = errno;
        ::close(room_fd);
        if (tab_fd < 0) {
            if (tab_err == ENOENT) return Status::ok();
            return Status::refused("Antigravity tab room is a symlink or inaccessible");
        }
        room_fd = tab_fd;
    }
    const int agents_fd = ::openat(room_fd, ".agents", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    const int agents_err = errno;
    ::close(room_fd);
    if (agents_fd < 0) {
        if (agents_err == ENOENT) return Status::ok();
        return Status::refused("Antigravity .agents directory is a symlink or inaccessible");
    }
    struct stat lst{};
    if (::fstatat(agents_fd, "mcp_config.json", &lst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(lst.st_mode)) {
        ::close(agents_fd);
        return Status::refused("Antigravity mcp_config.json is unexpectedly a directory");
    }
    const int rc = ::unlinkat(agents_fd, "mcp_config.json", 0);
    const int unlink_err = errno;
    ::close(agents_fd);
    if (rc == 0 || unlink_err == ENOENT) return Status::ok();
    return Status::failed("cannot unlink Antigravity mcp_config.json");
#else
    std::error_code ec;
    auto room = std::filesystem::path(home_dir) / "room";
    if (!tab_room.empty()) room /= tab_room;
    std::filesystem::remove(room / ".agents" / "mcp_config.json", ec);
    return Status::ok();
#endif
}

std::string render_grok_agent_md(bool with_tools_and_bus) {
    std::string s =
        "---\n"
        "name: nexus-conversation\n"
        "description: nexus text conversation\n"
        "discoverSkills: false\n"
        "agentsMd: false\n"
        // v1: "mcpInheritance: none", or "mcpInheritance:\n  named: [nexus_project]" with no space before the line end.
        "mcpInheritance:" + std::string(with_tools_and_bus ? "\n  named: [nexus_project]" : " none") + "\n"
        "injectDefaultTools: false\n"
        "toolConfig:\n"
        "  tools:\n"
        "    - id: GrokBuild:read_file\n";
    if (with_tools_and_bus) {
        s += "    - id: GrokBuild:search_tool\n"
             "    - id: GrokBuild:use_tool\n"
             "    - id: GrokBuild:task\n"
             "    - id: GrokBuild:get_task_output\n"
             "    - id: GrokBuild:wait_tasks\n"
             "    - id: GrokBuild:kill_task\n";
    }
    s += "disallowedTools:\n"
         "  - GrokBuild:read_file\n"
         "---\n";
    return s;
}

std::string render_grok_worker_md(std::string_view name, std::string_view effort) {
    // v1.0.80 grok_account._worker_agent(name, effort): _SERVED_AGENT with its name, a description that says its
    // effort, and Grok 1.0.88's AgentDefinition `effort` field.
    return "---\n"
           "name: " + std::string(name) + "\n"
           "description: A sub-agent with the same nexus tools as you, at " + std::string(effort) +
           " effort, for work you hand it\n"
           "effort: " + std::string(effort) + "\n"
           "discoverSkills: false\n"
           "agentsMd: false\n"
           "mcpInheritance:\n"
           "  named: [nexus_project]\n"
           "injectDefaultTools: false\n"
           "toolConfig:\n"
           "  tools:\n"
           "    - id: GrokBuild:read_file\n"
           "    - id: GrokBuild:search_tool\n"
           "    - id: GrokBuild:use_tool\n"
           "disallowedTools:\n"
           "  - GrokBuild:read_file\n"
           "---\n";
}

bool grok_version_audited(std::string_view version_output) {
    const std::string t = trim_copy(version_output);
    return t == kGrokAuditedVersion || t == (std::string(kGrokAuditedVersion) + " [stable]");
}

unsigned clamp_max_subagents(unsigned n) {
    if (n == 0) return kDefaultMaxSubagents;
    return n > kMostMaxSubagents ? kMostMaxSubagents : n;
}

unsigned muse_execution_capacity(unsigned max_subagents) {
    const unsigned cap = clamp_max_subagents(max_subagents) + 1u;
    return cap > kMuseMostCapacity ? kMuseMostCapacity : cap;
}

std::vector<std::string> claude_memory_settings_args(std::string_view memory_dir, bool memory_off) {
    JsonValue::Object settings;
    if (memory_off) {
        settings["autoMemoryEnabled"] = false;
    } else if (!memory_dir.empty()) {
        settings["autoMemoryDirectory"] = std::string(memory_dir);
    } else {
        return {};
    }
    return {"--settings", JsonValue(std::move(settings)).dump()};
}

std::vector<std::string> claude_effort_args(std::string_view effort) {
    if (effort.empty()) return {};
    return {"--effort=" + std::string(effort)};
}

std::string codex_shell_git_setting(const GitSettings& git, std::string_view path) {
    std::map<std::string, std::string> env;
    add_no_keychain_git_env(env);
    add_git_settings_env(env, git);
    if (!path.empty()) env.emplace("PATH", path);
    std::string out = "shell_environment_policy.set={";
    bool first = true;
    for (const auto& [name, value] : env) {
        if (!first) out += ", ";
        first = false;
        out += name + "=" + JsonValue(value).dump();
    }
    out += "}";
    return out;
}

std::vector<std::string> codex_config_overrides(const WallOptions& wall, std::string_view model,
                                                std::string_view effort, bool with_project_tools,
                                                unsigned max_subagents, std::string_view path) {
    std::vector<std::string> out = {
        "-c", "forced_login_method=\"chatgpt\"",
        "-c", "cli_auth_credentials_store=\"file\"",
        "-c", "project_doc_max_bytes=0",
        "-c", "tool_timeout_seconds=" + std::to_string(kCodexToolTimeoutSeconds),
    };
    // Codex's own sandbox is off, limited or not: nexus's wall is round the whole process. On macOS a sandbox inside a
    // sandbox is refused whatever the outer one allows (sandbox_apply: Operation not permitted; mini-m5, 2026-12-24), so
    // with workspace-write no command ran at all; anywhere it would keep .git read-only and the network off, which v1's
    // own profile did not (codex_account.py permission_settings). What v1's profile kept of .git, the wall keeps
    // (wall_enforcer.cpp wrap_driver).
    out.push_back("-c");
    out.push_back("sandbox_mode=\"danger-full-access\"");
    out.push_back("-c");
    out.push_back("approval_policy=\"never\"");
    // Walled and admin alike, as v1: git's settings again for Codex's shell, with the harness's own PATH.
    out.push_back("-c");
    out.push_back(codex_shell_git_setting(wall.git, path));
    if (with_project_tools) {
        out.push_back("-c");
        out.push_back("features.multi_agent=true");
        // A child whose spawn_agent names no effort runs at medium, as its startup text says (v1 codex_account.py
        // CHILD_EFFORT; startup_text.cpp child_choice_line).
        out.push_back("-c");
        out.push_back("agents.default_subagent_reasoning_effort=\"medium\"");
        if (!wall.mcp_socket.empty() || wall.dial_fd.has_value()) {
            const auto cmd = build_mcp_stdio_command(wall.mcp_socket, wall.dial_fd, wall.mcp_bridge_bin);
            JsonValue::Array args_arr;
            for (const auto& a : cmd.args) args_arr.emplace_back(a);
            out.push_back("-c");
            out.push_back("mcp_servers.nexus.command=" + JsonValue(cmd.command).dump());
            out.push_back("-c");
            out.push_back("mcp_servers.nexus.args=" + JsonValue(std::move(args_arr)).dump());
            out.push_back("-c");
            out.push_back("mcp_servers.nexus.startup_timeout_sec=15");
            out.push_back("-c");
            out.push_back("mcp_servers.nexus.tool_timeout_sec=" + std::to_string(kCodexToolTimeoutSeconds));
            for (const auto& tool_name : codex_approved_mcp_tools()) {
                out.push_back("-c");
                out.push_back("mcp_servers.nexus.tools." + tool_name + ".approval_mode=\"approve\"");
            }
        }
    }
    out.push_back("-c");
    out.push_back("agents.max_concurrent_threads_per_session=" + std::to_string(clamp_max_subagents(max_subagents)));
    if (!model.empty()) {
        out.push_back("-c");
        out.push_back("model=" + JsonValue(std::string(model)).dump());
    }
    if (!effort.empty()) {
        out.push_back("-c");
        out.push_back("model_reasoning_effort=" + JsonValue(std::string(effort)).dump());
    }
    return out;
}

std::vector<std::string> muse_excluded_tools() {
    return {"workflow", "read_file", "search", "read_memory", "work_stop", "work_list", "monitor",
            "cron_create", "cron_delete", "cron_list", "get_goal", "create_goal", "update_goal",
            "report_progress", "read_skill", "snooze_reminder"};
}

bool antigravity_use_g1_credits_enabled(std::string_view account_home) {
    if (account_home.empty()) return true;
#if !defined(_WIN32)
    auto read_dict = [](const std::string& home, const std::vector<std::string>& parts,
                        const char* file, JsonValue& out) -> bool {
        int fd = ::open(home.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd < 0) return false;
        for (const auto& p : parts) {
            const int nfd = ::openat(fd, p.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
            ::close(fd);
            if (nfd < 0) return false;
            struct stat dst{};
            if (::fstat(nfd, &dst) != 0 || dst.st_uid != ::getuid()) {
                ::close(nfd);
                return false;
            }
            fd = nfd;
        }
        const int rfd = ::openat(fd, file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
        ::close(fd);
        if (rfd < 0) return false;
        struct stat fst{};
        if (::fstat(rfd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_uid != ::getuid() ||
            fst.st_nlink != 1 || fst.st_size > 65536) {
            ::close(rfd);
            return false;
        }
        std::string raw(static_cast<std::size_t>(fst.st_size), '\0');
        const ssize_t nr = raw.empty() ? 0 : ::read(rfd, raw.data(), raw.size());
        ::close(rfd);
        if (nr < 0) return false;
        raw.resize(static_cast<std::size_t>(nr));
        return parse_json(raw, out).is_ok() && out.is_object();
    };
    const std::string home(account_home);
    JsonValue cfg;
    if (read_dict(home, {".gemini", "config"}, "config.json", cfg)) {
        for (const char* sec_k : {"userSettings", "user_settings"}) {
            if (const JsonValue* sec = cfg.get(sec_k); sec && sec->is_object()) {
                for (const char* fk : {"useAiCredits", "use_ai_credits"}) {
                    if (auto b = sec->get_bool(fk); b.has_value() && !*b) return false;
                }
            }
        }
    }
    JsonValue set_doc;
    if (read_dict(home, {".gemini", "antigravity-cli"}, "settings.json", set_doc)) {
        if (auto b = set_doc.get_bool("useG1Credits"); b.has_value()) return *b;
    }
    return true;
#else
    (void)account_home;
    return true;
#endif
}

namespace {
// v1's also sends them to nexus_reserve (drivers/rpc/nexus_rpc/muse_account.py); left out while v2 refuses every call of it.
constexpr std::string_view kMuseChildToolsNote =
    "Your tools: your shell is the nexus MCP tool mcp__nexus__project_shell, which runs in your parent's project; "
    "reach fleet machines with mcp__nexus__nexus_ssh. "
    "Muse's line that shell execution or file writes are disabled is about Muse's own tools only and does not "
    "apply to these: use them.";

// v1 worker_types.slug: lowercase, each run of other marks one hyphen.
std::string muse_model_slug(std::string_view model) {
    std::string out;
    bool gap = true;
    for (char c : model) {
        const char lower = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        if ((lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9')) {
            out += lower;
            gap = false;
        } else if (!gap) {
            out += '-';
            gap = true;
        }
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

// v1 worker_types._MODEL_ID: a safe model id, so the definition is a safe file and agent name.
bool valid_muse_model_id(std::string_view id) {
    if (id.empty() || id.size() > 128) return false;
    auto ok_first = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    auto ok_rest = [&ok_first](char c) { return ok_first(c) || c == '.' || c == '_' || c == '-'; };
    if (!ok_first(id.front())) return false;
    for (char c : id.substr(1)) {
        if (!ok_rest(c)) return false;
    }
    return true;
}

// v1 worker_types._TYPE_NAME and muse_account._AGENT_FILE: a safe agent file stem.
bool valid_muse_type_name(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    if (!(name.front() >= 'a' && name.front() <= 'z')) return false;
    for (char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

// v1 worker_types._EFFORT: a safe effort level.
bool valid_muse_effort(std::string_view effort) {
    if (effort.empty() || effort.size() > 16) return false;
    for (char c : effort) {
        if (!(c >= 'a' && c <= 'z')) return false;
    }
    return true;
}

// v1 worker_types.offered: the safe effort levels in catalog order, each once.
std::vector<std::string> muse_child_efforts(const MuseChildModel& m) {
    std::vector<std::string> levels;
    for (const auto& e : m.efforts) {
        if (valid_muse_effort(e) && std::find(levels.begin(), levels.end(), e) == levels.end()) levels.push_back(e);
    }
    return levels;
}

// v1 worker_types.offered: the plain type's effort: medium where the model offers it, else the catalog's default for
// it where offered, else its first level, else "" (a model with no levels names no effort, as v1).
std::string muse_child_default(const MuseChildModel& m) {
    const std::vector<std::string> levels = muse_child_efforts(m);
    if (levels.empty()) return "";
    if (std::find(levels.begin(), levels.end(), "medium") != levels.end()) return "medium";
    if (!m.default_effort.empty() && std::find(levels.begin(), levels.end(), m.default_effort) != levels.end())
        return m.default_effort;
    return levels.front();
}

std::string render_muse_subagent_md(std::string_view name, std::string_view model,
                                    std::string_view effort, std::string_view desc) {
    std::string out = "---\n";
    out += "name: " + std::string(name) + "\n";
    out += "description: " + std::string(desc) + "\n";
    out += "model: " + std::string(model) + "\n";
    // v1 muse_account._agent_definition: no effort line for a model with no levels; Muse then runs its default.
    if (!effort.empty()) out += "effort: " + std::string(effort) + "\n";
    out += "---\n";
    out += "Complete the delegated task using only the effective capabilities supplied for this agent. "
           "Return a concise result to the parent.\n\n";
    out += std::string(kMuseChildToolsNote) + "\n";
    return out;
}
} // namespace

std::map<std::string, std::pair<std::string, std::string>> muse_typed_role_models(
    const std::vector<MuseChildModel>& models) {
    // v1 worker_types.worker_types: the -effort variants first, then the plain type; each goes to the first
    // claimant, and the three roles keep their names.
    std::map<std::string, std::pair<std::string, std::string>> out;
    std::set<std::string> taken{"general-purpose", "spark", "wonder"};
    for (const auto& m : models) {
        if (!valid_muse_model_id(m.id)) continue;
        const std::string base = muse_model_slug(m.id);
        const MuseChildModel staged{m.id, m.efforts, m.default_effort};
        for (const auto& e : muse_child_efforts(staged)) {
            const std::string name = base + "-" + e;
            if (valid_muse_type_name(name) && taken.insert(name).second) out.emplace(name, std::make_pair(m.id, e));
        }
        const std::string plain = muse_child_default(staged);
        if (valid_muse_type_name(base) && taken.insert(base).second) out.emplace(base, std::make_pair(m.id, plain));
    }
    return out;
}

std::string muse_subagent_instructions(const std::optional<std::vector<MuseChildModel>>& child_models) {
    // v1 muse_account.subagent_instructions: the types by model and effort the account's catalog offers, in v1's
    // words, so the names listed match the room's staged definitions.
    std::string typed;
    if (child_models) {
        std::vector<std::pair<std::string, std::vector<std::string>>> rows;
        std::set<std::string> seen;
        for (const auto& m : *child_models) {
            if (!valid_muse_model_id(m.id) || !seen.insert(m.id).second) continue;
            std::vector<std::string> non_medium;
            for (const auto& e : muse_child_efforts(m)) {
                if (e != "medium") non_medium.push_back(e);
            }
            rows.emplace_back(muse_model_slug(m.id), std::move(non_medium));
        }
        if (!rows.empty()) {
            typed = " Or name a model as the agent type, at medium: ";
            for (std::size_t i = 0; i < rows.size(); ++i) typed += (i == 0 ? "" : ", ") + rows[i].first;
            std::vector<std::string> efforts;
            for (const auto& row : rows) {
                for (const auto& e : row.second) {
                    if (std::find(efforts.begin(), efforts.end(), e) == efforts.end()) efforts.push_back(e);
                }
            }
            if (efforts.empty()) {
                typed += ".";
            } else {
                typed += "; add -<effort> (";
                for (std::size_t i = 0; i < efforts.size(); ++i) typed += (i == 0 ? "" : ", ") + efforts[i];
                typed += ") for another effort the model offers.";
            }
        }
    }
    return "\nYou can start sub-agents with subagent_spawn (default general-purpose or spark: muse-spark-1.3, medium"
           " effort; wonder: muse-wonder-1.0, medium): each has your nexus tools and no others." +
           typed + std::string(" ") + std::string(kChildChoice) +
           " They keep running after your reply ends, and when they finish nexus gives you their results in a new turn. "
           "A sub-agent does not see these instructions, and Muse tells it its shell is disabled: "
           "begin every subagent_spawn objective with this note, word for word, then the task:\n" +
           std::string(kMuseChildToolsNote);
}

Status write_grok_room(std::string_view account_home, bool include_project_tools) {
    if (account_home.empty()) return Status::refused("Grok account_home must not be empty");
#if !defined(_WIN32)
    int home_fd = -1;
    Status st = open_or_mkdir_chain(std::string(account_home), {}, home_fd);
    if (!st.is_ok()) return st;
    struct stat hst{};
    if (::fstat(home_fd, &hst) != 0 || (hst.st_mode & 0022u) != 0) {
        ::close(home_fd);
        return Status::refused("Grok account_home has unsafe group/world write bits");
    }
    ::close(home_fd);
    int room_fd = -1;
    st = open_or_mkdir_chain(std::string(account_home), {"room"}, room_fd);
    if (!st.is_ok()) return st;
    const char* profile_name = include_project_tools ? "nexus-bus-agent.md" : "nexus-agent.md";
    st = write_private_file_at(room_fd, profile_name, render_grok_agent_md(include_project_tools));
    ::close(room_fd);
    if (!st.is_ok()) return st;

    int tmp_fd = -1;
    st = open_or_mkdir_chain(std::string(account_home), {".grok", "tmp"}, tmp_fd);
    if (!st.is_ok()) return st;
    ::close(tmp_fd);
    int ag_fd = -1;
    st = open_or_mkdir_chain(std::string(account_home), {".grok", "agents"}, ag_fd);
    if (!st.is_ok()) return st;
    st = write_private_file_at(ag_fd, "nexus-worker.md", render_grok_worker_md());
    ::close(ag_fd);
    return st;
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path home{std::string(account_home)};   // braces: with parentheses this declares a function
    fs::create_directories(home / "room", ec);
    fs::create_directories(home / ".grok" / "tmp", ec);
    const char* profile_name = include_project_tools ? "nexus-bus-agent.md" : "nexus-agent.md";
    Status st = write_win32_file(home / "room", profile_name, render_grok_agent_md(include_project_tools));
    if (!st.is_ok()) return st;
    return write_win32_file(home / ".grok" / "agents", "nexus-worker.md", render_grok_worker_md());
#endif
}

Status write_muse_room(std::string_view account_home, bool include_project_tools,
                       const std::optional<std::vector<MuseChildModel>>& child_models) {
    if (account_home.empty()) return Status::refused("Muse account_home must not be empty");
    struct Def { const char* name; const char* model; const char* effort; const char* desc; };
    static constexpr Def kDefs[] = {
        {"general-purpose", "muse-spark-1.3", "medium",
         "General-purpose sub-agent with the session's nexus tools, running muse-spark-1.3 at medium effort."},
        {"spark", "muse-spark-1.3", "medium",
         "Sub-agent with the session's nexus tools, running muse-spark-1.3 at medium effort."},
        {"wonder", "muse-wonder-1.0", "medium",
         "Sub-agent with the session's nexus tools, running muse-wonder-1.0 at medium effort."},
    };
    // The per-model definitions (v1 muse_account.subagent_agents with worker_types): the plain type at the
    // model's default (medium where offered) and one per effort it offers. A name the roles take, or two models
    // share, goes to the first (v1 taken/setdefault); an unsafe one is never written.
    struct Extra {
        std::string name;
        std::string model;
        std::string effort;
        std::string desc;
    };
    std::vector<Extra> extras;
    std::set<std::string> taken;
    for (const auto& d : kDefs) taken.insert(d.name);
    auto stage = [&](const std::string& name, const std::string& model, const std::string& effort) {
        if (!valid_muse_type_name(name) || !taken.insert(name).second) return;
        extras.push_back({name, model, effort, "Sub-agent with the session's nexus tools, running " + model +
                                                   (effort.empty() ? "." : " at " + effort + " effort.")});
    };
    if (child_models) {
        for (const auto& m : *child_models) {
            if (!valid_muse_model_id(m.id)) continue;
            const std::string base = muse_model_slug(m.id);
            // v1 worker_types: the -effort variants first, then the plain type; each goes to the first claimant.
            for (const auto& e : muse_child_efforts(m)) stage(base + "-" + e, m.id, e);
            stage(base, m.id, muse_child_default(m));
        }
    }
#if !defined(_WIN32)
    int room_fd = -1;
    Status st = open_or_mkdir_chain(std::string(account_home), {"room"}, room_fd);
    if (!st.is_ok()) return st;
    struct stat rst{};
    if (::fstat(room_fd, &rst) != 0 || (rst.st_mode & 0077u) != 0) {
        ::close(room_fd);
        return Status::refused("Muse room directory must be owner-only 0700");
    }
    ::close(room_fd);

    if (include_project_tools) {
        int ag_fd = -1;
        st = open_or_mkdir_chain(std::string(account_home), {"room", ".agents", "agents"}, ag_fd);
        if (!st.is_ok()) return st;
        struct stat ast{};
        if (::fstat(ag_fd, &ast) != 0 || (ast.st_mode & 0077u) != 0) {
            ::close(ag_fd);
            return Status::refused("Muse .agents/agents directory must be owner-only 0700");
        }
        for (const auto& d : kDefs) {
            st = write_private_file_at(ag_fd, std::string(d.name) + ".md",
                                       render_muse_subagent_md(d.name, d.model, d.effort, d.desc));
            if (!st.is_ok()) {
                ::close(ag_fd);
                return st;
            }
        }
        std::set<std::string> keep;
        for (const auto& d : kDefs) keep.insert(std::string(d.name) + ".md");
        for (const auto& e : extras) {
            st = write_private_file_at(ag_fd, e.name + ".md",
                                       render_muse_subagent_md(e.name, e.model, e.effort, e.desc));
            if (!st.is_ok()) {
                ::close(ag_fd);
                return st;
            }
            keep.insert(e.name + ".md");
        }
        // The room is the driver's own (v1 _sync_room_agents): with the catalog read, a definition of a model or
        // effort no longer offered is removed; with none, what is there is kept.
        if (child_models) {
            // fdopendir takes the descriptor: closedir closes it; on failure it stays open.
            DIR* dir = ::fdopendir(ag_fd);
            if (!dir) {
                ::close(ag_fd);
                return Status::failed("cannot read the Muse .agents/agents directory");
            }
            while (dirent* entry = ::readdir(dir)) {
                const std::string fn(entry->d_name);
                if (fn.size() <= 3 || fn.compare(fn.size() - 3, 3, ".md") != 0) continue;
                if (!valid_muse_type_name(fn.substr(0, fn.size() - 3))) continue;
                if (keep.count(fn) == 0) (void)::unlinkat(::dirfd(dir), fn.c_str(), 0);
            }
            ::closedir(dir);
        } else {
            ::close(ag_fd);
        }
    } else {
        int fd = ::open(std::string(account_home).c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (fd >= 0) {
            for (const char* p : {"room", ".agents", "agents"}) {
                const int nfd = ::openat(fd, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
                ::close(fd);
                fd = nfd;
                if (fd < 0) break;
                struct stat pst{};
                if (::fstat(fd, &pst) != 0 || pst.st_uid != ::getuid() || (pst.st_mode & 0077u) != 0) {
                    ::close(fd);
                    return Status::refused("Muse room path has unsafe ownership or permissions");
                }
            }
            if (fd >= 0) {
                for (const auto& d : kDefs) {
                    const std::string fn = std::string(d.name) + ".md";
                    (void)::unlinkat(fd, fn.c_str(), 0);
                }
                if (child_models) {
                    // The catalog was read: every definition here is the driver's own (v1 removes all of them).
                    for (const auto& e : extras) (void)::unlinkat(fd, (e.name + ".md").c_str(), 0);
                    DIR* dir = ::fdopendir(fd);
                    if (dir) {
                        while (dirent* entry = ::readdir(dir)) {
                            const std::string fn(entry->d_name);
                            if (fn.size() <= 3 || fn.compare(fn.size() - 3, 3, ".md") != 0) continue;
                            if (!valid_muse_type_name(fn.substr(0, fn.size() - 3))) continue;
                            (void)::unlinkat(::dirfd(dir), fn.c_str(), 0);
                        }
                        ::closedir(dir);
                    } else {
                        ::close(fd);
                    }
                } else {
                    ::close(fd);
                }
            }
        }
    }
    return Status::ok();
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path room = fs::path(std::string(account_home)) / "room";
    fs::create_directories(room, ec);
    if (ec) return Status::failed("cannot make Muse room directory: " + ec.message());
    const fs::path ag_dir = room / ".agents" / "agents";
    if (include_project_tools) {
        for (const auto& d : kDefs) {
            Status st = write_win32_file(ag_dir, std::string(d.name) + ".md",
                                         render_muse_subagent_md(d.name, d.model, d.effort, d.desc));
            if (!st.is_ok()) return st;
        }
        std::set<std::string> keep;
        for (const auto& d : kDefs) keep.insert(std::string(d.name) + ".md");
        for (const auto& e : extras) {
            Status st = write_win32_file(ag_dir, e.name + ".md",
                                         render_muse_subagent_md(e.name, e.model, e.effort, e.desc));
            if (!st.is_ok()) return st;
            keep.insert(e.name + ".md");
        }
        if (child_models) {
            for (const auto& entry : fs::directory_iterator(ag_dir, ec)) {
                const std::string fn = entry.path().filename().string();
                if (fn.size() <= 3 || fn.compare(fn.size() - 3, 3, ".md") != 0) continue;
                if (!valid_muse_type_name(fn.substr(0, fn.size() - 3))) continue;
                if (keep.count(fn) == 0) fs::remove(entry.path(), ec);
            }
        }
    } else {
        for (const auto& d : kDefs) {
            fs::remove(ag_dir / (std::string(d.name) + ".md"), ec);
        }
        if (child_models) {
            for (const auto& e : extras) fs::remove(ag_dir / (e.name + ".md"), ec);
            for (const auto& entry : fs::directory_iterator(ag_dir, ec)) {
                const std::string fn = entry.path().filename().string();
                if (fn.size() <= 3 || fn.compare(fn.size() - 3, 3, ".md") != 0) continue;
                if (!valid_muse_type_name(fn.substr(0, fn.size() - 3))) continue;
                fs::remove(entry.path(), ec);
            }
        }
    }
    return Status::ok();
#endif
}


std::vector<std::string> settle_muse_session_subagents(std::string_view account_home, std::string_view session_id,
                                                       const std::function<bool()>& give_up, MuseResumeRead* seen) {
    std::vector<std::string> closed_ids;
    bool gave_up = false;
    auto stop = [&]() -> bool {
        if (!gave_up && give_up && give_up()) gave_up = true;
        return gave_up;
    };
    auto is_uuid_lower = [](std::string_view s) -> bool {
        if (s.size() != 36) return false;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (i == 8 || i == 13 || i == 18 || i == 23) {
                if (s[i] != '-') return false;
            } else {
                const char c = s[i];
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            }
        }
        return true;
    };
    auto is_ndigits = [](std::string_view s, std::size_t n) -> bool {
        if (s.size() != n) return false;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
        }
        return true;
    };
    if (account_home.empty() || !is_uuid_lower(session_id)) return closed_ids;
    const std::string sid_str(session_id);

    auto build_settle_append = [&](const std::string& content) -> std::string {
        std::map<std::string, std::string> state;
        std::vector<std::string> order;
        std::uint64_t last_seq = 0;
        std::uint64_t last_ts = 0;
        bool parse_err = false;
        std::size_t pos = 0;
        MuseResumeReader resume_reader;
        while (pos < content.size()) {
            const std::size_t nl = content.find('\n', pos);
            const std::string_view raw_line = (nl == std::string::npos)
                                                  ? std::string_view(content).substr(pos)
                                                  : std::string_view(content).substr(pos, nl - pos);
            pos = (nl == std::string::npos) ? content.size() : (nl + 1);
            // A line is parsed in one go, so its length is bounded too (4 MiB); past it nothing is settled.
            if (stop() || raw_line.size() > (4u << 20)) return {};
            const std::string trimmed = trim_copy(raw_line);
            if (trimmed.empty()) continue;
            JsonValue obj;
            if (!parse_json(trimmed, obj).is_ok()) {
                parse_err = true;
                break;
            }
            if (!obj.is_object()) continue;  // passed over, as in v1 (muse_account.py settle_session_subagents)
            if (seen) resume_reader.take(obj);
            if (auto sq = obj.get_u64("sequence"); sq && *sq > last_seq) last_seq = *sq;
            if (auto ts = obj.get_u64("recorded_at"); ts && *ts > last_ts) last_ts = *ts;
            const std::string pt = obj.get_str("payload_type").value_or("");
            const JsonValue* payload = obj.get("payload");
            const JsonValue* rec = (payload && payload->is_object()) ? payload->get("record") : nullptr;
            if (!rec || !rec->is_object()) continue;
            const std::string child = rec->get_str("subagent_id").value_or("");
            if (child.empty()) continue;
            // Each child once: a record before the first that sets its state (resume_context_recorded) adds it
            // again otherwise, and it would be closed twice (v1 #2149).
            if (std::find(order.begin(), order.end(), child) == order.end()) order.push_back(child);
            if (pt == "subagent.control.spawn_accepted" || pt == "subagent.control.attempt_admitted") {
                state[child] = "accepted";
            } else if (pt == "subagent.control.status_updated") {
                const std::string cs = rec->get_str("control_status").value_or("");
                if (!cs.empty()) state[child] = cs;
            } else if (pt == "subagent.control.recovery_available") {
                state[child] = "recoveryPending";
            } else if (pt == "subagent.control.result_ready") {
                state[child] = "resultReady";
            }
        }
        if (!parse_err) {
            if (seen) *seen = resume_reader.done();
            for (const auto& cid : order) {
                const std::string& st = state[cid];
                if (st != "resultReady" && st != "closed") closed_ids.push_back(cid);
            }
        }
        if (closed_ids.empty()) return {};
        const auto now_sys_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        std::uint64_t now_us = std::max(now_sys_us, last_ts);
        std::string append_buf;
        for (std::size_t idx = 0; idx < closed_ids.size(); ++idx) {
            if (stop()) {
                closed_ids.clear();
                return {};
            }
            ++last_seq;
            ++now_us;
            char id_hex[37]{};
            std::snprintf(id_hex, sizeof(id_hex), "%08llx-%04llx-7000-8000-%012llx",
                          static_cast<unsigned long long>((now_us >> 16) & 0xFFFFFFFFULL),
                          static_cast<unsigned long long>(now_us & 0xFFFFULL),
                          static_cast<unsigned long long>(last_seq));
            JsonValue::Object stream_o;
            stream_o["kind"] = "session";
            stream_o["id"] = sid_str;
            JsonValue::Object rec_o;
            rec_o["kind"] = "status_updated";
            rec_o["subagent_id"] = closed_ids[idx];
            rec_o["control_status"] = "closed";
            JsonValue::Object pay_o;
            pay_o["kind"] = "subagent_control";
            pay_o["record"] = JsonValue(std::move(rec_o));
            JsonValue::Object ev_o;
            ev_o["schema_version"] = JsonValue(std::uint64_t{1});
            ev_o["id"] = std::string(id_hex);
            ev_o["stream"] = JsonValue(std::move(stream_o));
            ev_o["sequence"] = JsonValue(last_seq);
            ev_o["recorded_at"] = JsonValue(now_us);
            ev_o["record_type"] = "event";
            ev_o["durability"] = "durable";
            ev_o["causation_id"] = JsonValue(nullptr);
            ev_o["payload_type"] = "subagent.control.status_updated";
            ev_o["payload_schema_version"] = JsonValue(std::uint64_t{1});
            ev_o["payload"] = JsonValue(std::move(pay_o));
            append_buf += JsonValue(std::move(ev_o)).dump();
            append_buf.push_back('\n');
        }
        return append_buf;
    };

#if !defined(_WIN32)
    auto open_owned_sub = [](int parent_fd, const char* name) -> int {
        const int fd = (parent_fd < 0)
                           ? ::open(name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
                           : ::openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) return -1;
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) {
            ::close(fd);
            return -1;
        }
        return fd;
    };

    int cur_fd = open_owned_sub(-1, std::string(account_home).c_str());
    if (cur_fd < 0) return closed_ids;
    for (const char* p : {".local", "share", "muse", "sessions"}) {
        const int nxt = open_owned_sub(cur_fd, p);
        ::close(cur_fd);
        cur_fd = nxt;
        if (cur_fd < 0) return closed_ids;
    }

    auto list_matching = [&](int dfd, std::size_t digits) -> std::vector<std::string> {
        std::vector<std::string> out;
        const int dup_fd = ::fcntl(dfd, F_DUPFD_CLOEXEC, 0);
        if (dup_fd < 0) return out;
        DIR* dp = ::fdopendir(dup_fd);
        if (!dp) { ::close(dup_fd); return out; }
        while (struct dirent* de = ::readdir(dp)) {
            if (stop()) break;
            const std::string nm(de->d_name);
            if (is_ndigits(nm, digits)) out.push_back(nm);
        }
        ::closedir(dp);
        std::sort(out.begin(), out.end());
        return out;
    };

    int session_fd = -1;
    for (const auto& yr : list_matching(cur_fd, 4)) {
        if (stop()) break;
        const int yfd = open_owned_sub(cur_fd, yr.c_str());
        if (yfd < 0) continue;
        for (const auto& mo : list_matching(yfd, 2)) {
            if (stop()) break;
            const int mfd = open_owned_sub(yfd, mo.c_str());
            if (mfd < 0) continue;
            for (const auto& dy : list_matching(mfd, 2)) {
                if (stop()) break;
                const int dfd = open_owned_sub(mfd, dy.c_str());
                if (dfd < 0) continue;
                session_fd = open_owned_sub(dfd, sid_str.c_str());
                ::close(dfd);
                if (session_fd >= 0) break;
            }
            ::close(mfd);
            if (session_fd >= 0) break;
        }
        ::close(yfd);
        if (session_fd >= 0) break;
    }
    ::close(cur_fd);
    if (session_fd < 0) return closed_ids;
    if (stop()) { ::close(session_fd); return closed_ids; }

    const int lock_fd = ::openat(session_fd, ".session.lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (lock_fd < 0) { ::close(session_fd); return closed_ids; }
    struct stat lkst{};
    if (::fstat(lock_fd, &lkst) != 0 || !S_ISREG(lkst.st_mode) || lkst.st_uid != ::getuid() ||
        ::flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(lock_fd); ::close(session_fd); return closed_ids;
    }

    const int log_fd = ::openat(session_fd, "session.jsonl", O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (log_fd < 0) {
        (void)::flock(lock_fd, LOCK_UN); ::close(lock_fd); ::close(session_fd); return closed_ids;
    }
    struct stat lgst{};
    char tail_ch = '\0';
    if (::fstat(log_fd, &lgst) != 0 || !S_ISREG(lgst.st_mode) || lgst.st_uid != ::getuid() ||
        lgst.st_size <= 0 || lgst.st_size > (32 * 1024 * 1024) ||
        ::pread(log_fd, &tail_ch, 1, lgst.st_size - 1) != 1 || tail_ch != '\n') {
        ::close(log_fd); (void)::flock(lock_fd, LOCK_UN); ::close(lock_fd); ::close(session_fd);
        return closed_ids;
    }

    std::string content(static_cast<std::size_t>(lgst.st_size), '\0');
    std::size_t rd_off = 0;
    while (rd_off < content.size() && !stop()) {
        const ssize_t nr = ::pread(log_fd, content.data() + rd_off, content.size() - rd_off,
                                   static_cast<off_t>(rd_off));
        if (nr <= 0) break;
        rd_off += static_cast<std::size_t>(nr);
    }
    if (rd_off == content.size()) {
        const std::string append_buf = build_settle_append(content);
        if (!append_buf.empty()) {
            (void)::lseek(log_fd, 0, SEEK_END);
            std::size_t wr_off = 0;
            while (wr_off < append_buf.size()) {
                const ssize_t nw = ::write(log_fd, append_buf.data() + wr_off, append_buf.size() - wr_off);
                if (nw <= 0) break;
                wr_off += static_cast<std::size_t>(nw);
            }
            (void)::fsync(log_fd);
            (void)::fsync(session_fd);
        }
    }
    ::close(log_fd);
    (void)::flock(lock_fd, LOCK_UN);
    ::close(lock_fd);
    ::close(session_fd);
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path cur = fs::path(std::string(account_home));
    if (fs::is_symlink(cur, ec) || ec || !fs::is_directory(cur, ec) || ec) return closed_ids;
    for (const char* p : {".local", "share", "muse", "sessions"}) {
        cur /= p;
        if (fs::is_symlink(cur, ec) || ec || !fs::is_directory(cur, ec) || ec) return closed_ids;
    }
    auto list_win_digits = [&](const fs::path& dir, std::size_t digits) -> std::vector<std::string> {
        std::vector<std::string> out;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (fs::is_symlink(e.path(), ec) || ec || !fs::is_directory(e.path(), ec) || ec) continue;
            const std::string nm = e.path().filename().string();
            if (is_ndigits(nm, digits)) out.push_back(nm);
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    fs::path session_dir;
    for (const auto& yr : list_win_digits(cur, 4)) {
        for (const auto& mo : list_win_digits(cur / yr, 2)) {
            for (const auto& dy : list_win_digits(cur / yr / mo, 2)) {
                const fs::path cand = cur / yr / mo / dy / sid_str;
                if (!fs::is_symlink(cand, ec) && !ec && fs::is_directory(cand, ec) && !ec) {
                    session_dir = cand;
                    break;
                }
            }
            if (!session_dir.empty()) break;
        }
        if (!session_dir.empty()) break;
    }
    if (session_dir.empty()) return closed_ids;
    const fs::path log_p = session_dir / "session.jsonl";
    if (fs::is_symlink(log_p, ec) || ec || !fs::is_regular_file(log_p, ec) || ec) return closed_ids;
    const std::uintmax_t fsz = fs::file_size(log_p, ec);
    if (ec || fsz == 0 || fsz > 32u * 1024u * 1024u) return closed_ids;
    std::string content;
    {
        std::ifstream in(log_p, std::ios::binary);
        if (!in.is_open()) return closed_ids;
        content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    if (content.empty() || content.back() != '\n') return closed_ids;
    const std::string append_buf = build_settle_append(content);
    if (!append_buf.empty()) {
        std::ofstream out(log_p, std::ios::binary | std::ios::app);
        if (out.is_open()) {
            out.write(append_buf.data(), static_cast<std::streamsize>(append_buf.size()));
            out.flush();
        }
    }
#endif
    return closed_ids;
}

Status wrap_with_wall(Harness harness, const WallOptions& wall, const std::vector<std::string>& inner_argv,
                      std::vector<std::string>& out_argv) {
    out_argv.clear();
    if (inner_argv.empty()) return Status::refused("cannot wrap empty driver argv");
    if (wall.admin && harness != Harness::Antigravity && harness != Harness::Grok) {
        out_argv = inner_argv;
        return Status::ok();
    }
    if (wall.use_linux_wall) {
        if (wall.linux_sandbox_bin.empty()) {
            return Status::refused("Linux sandbox requested but linux_sandbox_bin is empty");
        }
        out_argv.push_back(wall.linux_sandbox_bin);
        if (takes_read_dirs(harness)) {
            for (const auto& r : wall.read_dirs) {
                out_argv.push_back("--read-dir");
                out_argv.push_back(r);
            }
        }
        for (const auto& w : wall.write_dirs) {
            out_argv.push_back("--write");
            out_argv.push_back(w);
        }
        for (const auto& d : wall.deny_write) {
            out_argv.push_back("--deny-write");
            out_argv.push_back(d);
        }
        for (const auto& k : wall.keep_out) {
            out_argv.push_back("--keep-out");
            out_argv.push_back(k);
        }
        for (const auto& port : wall.net_tcp) {
            out_argv.push_back("--net-tcp");
            out_argv.push_back(port);
        }
        if (wall.dial_fd.has_value()) {
            out_argv.push_back("--dial-fd");
            out_argv.push_back(std::to_string(*wall.dial_fd));
        }
        if (wall.child_dial_fd.has_value() && wall.child_dial_fd != wall.dial_fd) {
            out_argv.push_back("--dial-fd");
            out_argv.push_back(std::to_string(*wall.child_dial_fd));
        }
        out_argv.push_back("--");
        out_argv.insert(out_argv.end(), inner_argv.begin(), inner_argv.end());
        return Status::ok();
    }
    out_argv = inner_argv;
    return Status::ok();
}

std::vector<std::string> claude_turn_flags(ClaudePermissionGuard guard) {
    std::vector<std::string> flags = {"--include-partial-messages", "--setting-sources=", "--permission-prompts=none"};
    switch (guard) {
        case ClaudePermissionGuard::none:
            flags.push_back("--permission-mode=dontAsk");
            break;
        case ClaudePermissionGuard::admin_seat:
        case ClaudePermissionGuard::engine_wall:
            flags.push_back("--permission-mode=bypassPermissions");
            flags.push_back("--allow-dangerously-skip-permissions");
            break;
    }
    return flags;
}

bool wraps_command(const std::vector<std::string>& bare, const std::vector<std::string>& wrapped) {
    if (bare.empty() || wrapped.size() <= bare.size() || wrapped.front() == bare.front()) return false;
    return std::equal(bare.begin() + 1, bare.end(), wrapped.end() - static_cast<std::ptrdiff_t>(bare.size() - 1));
}

Status build_launch_spec(const HarnessLaunchOptions& opts, HarnessLaunchSpec& out) {
    if (opts.binary.empty()) return Status::refused("driver binary path is required");
    out = HarnessLaunchSpec{};
    out.harness = opts.harness;
    out.cwd = opts.wall.cwd.empty() ? opts.account_home : opts.wall.cwd;
    out.env = build_process_env(opts.harness, opts.account_home, opts.base_env, opts.wall.admin,
                                opts.claude_token_fd, opts.wall.tmp_dir);
    if (opts.harness != Harness::Mock) add_git_settings_env(out.env, opts.wall.git);

    std::vector<std::string> inner;
    switch (opts.harness) {
        case Harness::Claude: {
            inner = {opts.binary, "--print", "--verbose", "--input-format", "stream-json",
                     "--output-format", "stream-json"};
            if (!opts.resume_session.empty()) {
                inner.push_back("--resume");
                inner.push_back(opts.resume_session);
            }
            if (!opts.model.empty()) {
                inner.push_back("--model");
                inner.push_back(opts.model);
            }
            if (!opts.check && !opts.login) {
                for (auto& a : claude_effort_args(opts.effort)) inner.push_back(std::move(a));
                for (auto& a : claude_memory_settings_args(opts.wall.memory_dir, opts.memory_off)) {
                    inner.push_back(std::move(a));
                }
            }
            if (opts.check) {
                inner.push_back("--version");
                out.argv = std::move(inner);
                return Status::ok();
            }
            if (!opts.login) {
                out.env["CLAUDE_CODE_MAX_CONCURRENT_SUBAGENTS"] =
                    std::to_string(clamp_max_subagents(opts.max_subagents));
                // Prompts are off only behind the wall: see claude_turn_flags (wall_spec.h) for what that rests on.
                const auto turn = claude_turn_flags(opts.wall.admin        ? ClaudePermissionGuard::admin_seat
                                                    : opts.walled_by_engine ? ClaudePermissionGuard::engine_wall
                                                                            : ClaudePermissionGuard::none);
                inner.insert(inner.end(), turn.begin(), turn.end());
                if (opts.include_project_tools && !opts.claude_mcp_config.empty()) {
                    inner.push_back("--mcp-config");
                    inner.push_back(opts.claude_mcp_config);
                }
            }
            return wrap_with_wall(opts.harness, opts.wall, inner, out.argv);
        }
        case Harness::Codex: {
            if (opts.login) {
                inner = {opts.binary, "login", "-c", "forced_login_method=\"chatgpt\"",
                         "-c", "cli_auth_credentials_store=\"file\""};
                out.argv = std::move(inner);
                return Status::ok();
            }
            inner = {opts.binary, "app-server", "--stdio"};
            std::string_view shell_path;
#if !defined(_WIN32)
            if (const auto path = out.env.find("PATH"); path != out.env.end()) shell_path = path->second;
#endif
            const auto ov = codex_config_overrides(opts.wall, opts.model, opts.effort, opts.include_project_tools,
                                                   opts.max_subagents, shell_path);
            inner.insert(inner.end(), ov.begin(), ov.end());
            if (opts.memory_off) {
                for (const std::string_view o : kCodexMemoryOff) {
                    inner.push_back("-c");
                    inner.emplace_back(o);
                }
            }
            return wrap_with_wall(opts.harness, opts.wall, inner, out.argv);
        }
        case Harness::Antigravity: {
            if (opts.account_home.empty()) return Status::refused("Antigravity requires an isolated account_home");
            const std::string data = opts.account_home + "/.gemini";
            std::vector<std::string> tail = {"acp", "--disable-telemetry", "--gemini-dir", data, "--cli_dir_name=."};
            if (opts.login) {
                tail.push_back("--login");
            } else {
                tail.push_back("--agent");
                tail.push_back(opts.include_project_tools ? "nexus-project" : "nexus-dialogue");
                tail.push_back("--sandbox");
            }
            if (opts.wall.use_linux_wall && opts.include_project_tools && !opts.wall.dial_fd.has_value()) {
                return Status::refused("Antigravity project tools on Linux require --dial-fd");
            }
            WallOptions agy_wall = opts.wall;
            if (agy_wall.use_linux_wall) {
                if (std::find(agy_wall.net_tcp.begin(), agy_wall.net_tcp.end(), "ephemeral") ==
                    agy_wall.net_tcp.end()) {
                    agy_wall.net_tcp.push_back("ephemeral");
                }
                inner.push_back(opts.binary);
                inner.insert(inner.end(), tail.begin(), tail.end());
                return wrap_with_wall(opts.harness, agy_wall, inner, out.argv);
            }
            if (agy_wall.use_macos_sandbox) {
                const bool proj = opts.include_project_tools && !opts.wall.mcp_socket.empty();
                std::vector<std::string> cmd = {
                    agy_wall.macos_sandbox_exec,
                    "-D", "ACCOUNT=" + opts.account_home,
                    "-D", "BINARY=" + opts.binary,
                    "-D", "DATA=" + data,
                    "-D", "ROOM=" + (proj && !opts.wall.cwd.empty() ? opts.wall.cwd : opts.account_home + "/room"),
                    "-D", "TMP=" + opts.account_home + "/tmp",
                };
                const bool child_sock =
                    proj && !opts.wall.child_mcp_socket.empty() && opts.wall.child_mcp_socket != opts.wall.mcp_socket;
                if (proj) {
                    cmd.push_back("-D");
                    cmd.push_back("SOCKET=" + opts.wall.mcp_socket);
                    if (child_sock) {
                        cmd.push_back("-D");
                        cmd.push_back("SOCKET_CHILD=" + opts.wall.child_mcp_socket);
                    }
                }
                cmd.push_back("-p");
                cmd.push_back(build_macos_antigravity_profile(proj, child_sock));
                cmd.push_back(opts.binary);
                cmd.insert(cmd.end(), tail.begin(), tail.end());
                out.argv = std::move(cmd);
                return Status::ok();
            }
            inner.push_back(opts.binary);
            inner.insert(inner.end(), tail.begin(), tail.end());
            out.argv = std::move(inner);
            return Status::ok();
        }
        case Harness::Grok: {
            if (opts.account_home.empty()) return Status::refused("Grok requires an isolated account_home");
            if (opts.login) {
                inner = {opts.binary, "login", "--device-auth"};
            } else {
                const std::string profile = opts.account_home + "/room/" +
                                            (opts.include_project_tools ? "nexus-bus-agent.md" : "nexus-agent.md");
                inner = {opts.binary, "agent", "--no-leader", "--agent-profile", profile, "stdio"};
                out.env["GROK_MAX_CONCURRENT_SUBAGENTS"] = std::to_string(clamp_max_subagents(opts.max_subagents));
                // The conversation's agent, by the name of the profile it runs (render_grok_agent_md), as v1's
                // conversation host gives it (drivers/rpc/nexus_rpc/driver.py:1814-1815).
                out.env["GROK_AGENT"] = "nexus-conversation";
                // Row 1.16: memory off is Grok's own cross-session memory off for the whole process; GROK_MEMORY=0
                // wins over its config.toml and its managed setting (drivers/rpc/nexus_rpc/driver.py:1816-1819).
                if (opts.memory_off) out.env["GROK_MEMORY"] = "0";
            }
            return wrap_with_wall(opts.harness, opts.wall, inner, out.argv);
        }
        case Harness::Muse: {
            if (opts.login) {
                out.argv = {opts.binary, "login"};
                return Status::ok();
            }
            inner = {opts.binary, "serve", "--trust-workspace", "--provider", "meta", "--disable-shell",
                     "--disable-write", "--sandbox-network", "restricted", "--disable-request-user-input",
                     "--contributor-mode", "off"};
            if (!opts.include_project_tools) {
                inner.insert(inner.begin() + 5, "--preset");
                inner.insert(inner.begin() + 6, "empty");
                inner.push_back("-c");
                inner.push_back("run.toolset=[]");
            } else {
                JsonValue::Array excl;
                for (const auto& t : muse_excluded_tools()) excl.emplace_back(t);
                inner.push_back("-c");
                inner.push_back("run.subagent_delegation_mode=\"auto\"");
                inner.push_back("-c");
                inner.push_back("run.context_slimming.excluded_tool_names=" + JsonValue(std::move(excl)).dump());
            }
            inner.push_back("-c"); inner.push_back("run.reminder_roster=[]");
            inner.push_back("-c"); inner.push_back("local_session_messaging.enabled=false");
            inner.push_back("-c"); inner.push_back("feature_config.enabled=false");
            inner.push_back("-c"); inner.push_back("telemetry.enabled=false");
            inner.push_back("-c");
            inner.push_back("agents.execution_capacity=" + std::to_string(muse_execution_capacity(opts.max_subagents)));
            return wrap_with_wall(opts.harness, opts.wall, inner, out.argv);
        }
        case Harness::Mock: {
            inner = {opts.binary};
            if (opts.check) inner.push_back("--check");
            return wrap_with_wall(opts.harness, opts.wall, inner, out.argv);
        }
    }
    return Status::refused("unknown harness");
}

} // namespace nexus::app::drivers
