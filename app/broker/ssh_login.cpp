// nexus application, layer A7: nexus_ssh action login (ssh_login.h).
#include "app/broker/ssh_login.h"

#include "app/broker/confined_io.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstring>
#include <string_view>
#include <set>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pwd.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

bool lower_or_digit(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
bool alnum(char c) { return lower_or_digit(c) || (c >= 'A' && c <= 'Z'); }

// v1 LOGIN_NAME: [a-z0-9][a-z0-9-]{0,62}
bool is_login_name(std::string_view s) {
    if (s.empty() || s.size() > 63 || !lower_or_digit(s[0])) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return lower_or_digit(c) || c == '-'; });
}

// v1 is_git_host: [a-z0-9][a-z0-9.-]{0,252}, no "..": never an option, never two spellings of one name.
bool is_login_host(std::string_view s) {
    if (s.empty() || s.size() > 253 || !lower_or_digit(s[0]) || s.find("..") != std::string_view::npos) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return lower_or_digit(c) || c == '.' || c == '-'; });
}

// v1 _is_git_user: [a-z_][a-z0-9_-]{0,31}
bool is_login_user(std::string_view s) {
    if (s.empty() || s.size() > 32 || !((s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return lower_or_digit(c) || c == '_' || c == '-'; });
}

// v1 _GIT_AI / LOGIN_AI: [A-Za-z0-9][A-Za-z0-9._-]{0,63}, no "..": it is a file name in a key path.
bool is_login_ai(std::string_view s) {
    if (s.empty() || s.size() > 64 || !alnum(s[0]) || s.find("..") != std::string_view::npos) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return alnum(c) || c == '.' || c == '_' || c == '-'; });
}

// v1 LOGIN_WORD: --[a-z][a-z0-9-]*  or  [A-Za-z0-9][A-Za-z0-9._:/@=+,-]*
bool is_login_word(std::string_view w) {
    if (w.size() >= 3 && w[0] == '-' && w[1] == '-') {
        if (!(w[2] >= 'a' && w[2] <= 'z')) return false;
        return std::all_of(w.begin() + 2, w.end(), [](char c) { return lower_or_digit(c) || c == '-'; });
    }
    if (w.empty() || !alnum(w[0])) return false;
    return std::all_of(w.begin(), w.end(), [](char c) {
        return alnum(c) || std::string_view("._:/@=+,-").find(c) != std::string_view::npos;
    });
}

std::vector<std::string_view> split_on(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    for (;;) {
        const std::size_t at = s.find(sep, start);
        if (at == std::string_view::npos) {
            out.push_back(s.substr(start));
            return out;
        }
        out.push_back(s.substr(start, at - start));
        start = at + 1;
    }
}

BrokerInfraResult login_refusal(const CallerContext& caller, const std::string& target, std::string why) {
    return BrokerInfraResult{false, true, std::move(why), "ssh.login", target, "login", caller.access_domain(), {}};
}

}  // namespace

bool parse_ssh_logins(const JsonValue& config, std::string_view server_login, std::vector<SshLoginEntry>& out,
                      std::string& why) {
    out.clear();
    const JsonValue* listed = config.is_object() ? config.find("ssh_logins") : nullptr;
    if (listed == nullptr) return true;
    if (!listed->is_object()) {
        why = "config.json: ssh_logins must be an object of login names";
        return false;
    }
    std::set<std::string> reserved = {"root", "nova"};
    if (!server_login.empty()) reserved.insert(std::string(server_login));
    static const std::set<std::string_view> fields = {"host", "host_key", "user", "port", "enabled", "ais"};
    std::set<std::string> seen;
    std::vector<SshLoginEntry> entries;
    for (const auto& [name, entry] : listed->object_val) {
        const std::string place = "config.json: ssh_logins." + name;
        if (!is_login_name(name)) {
            why = "config.json: ssh_logins: '" + name + "' is not a name (lower case letters, digits and '-')";
            return false;
        }
        if (!seen.insert(name).second) {
            why = place + " is given twice";
            return false;
        }
        if (!entry.is_object()) {
            why = place + " must be an object of host, host_key, user, port, enabled and ais";
            return false;
        }
        for (const auto& kv : entry.object_val) {
            if (fields.count(kv.first) == 0) {
                why = place + ": unknown field '" + kv.first + "' (it may hold ais, enabled, host, host_key, port, user)";
                return false;
            }
        }
        SshLoginEntry e;
        e.name = name;
        if (!entry.get_string("host", e.host) || !is_login_host(e.host)) {
            why = place + ".host must be the machine's ssh name (lower case letters, digits, '.' and '-')";
            return false;
        }
        if (!entry.get_string("host_key", e.host_key) || !is_login_host(e.host_key)) {
            why = place + ".host_key must be the name the machine's key is pinned under in known_hosts";
            return false;
        }
        if (!entry.get_string("user", e.user) || !is_login_user(e.user)) {
            why = place + ".user must be the deploy login there (as \"web-deploy\")";
            return false;
        }
        if (reserved.count(e.user) != 0) {
            why = place + ".user '" + e.user + "' is never a deploy login: root, nova and the server's own login are "
                  "not reached this way";
            return false;
        }
        if (const JsonValue* port = entry.find("port")) {
            if (!port->is_int() || port->int_val < 1 || port->int_val > 65535) {
                why = place + ".port must be the machine's ssh port, a whole number from 1 to 65535";
                return false;
            }
            e.port = static_cast<int>(port->int_val);
        }
        if (const JsonValue* enabled = entry.find("enabled")) {
            if (!enabled->is_bool()) {
                why = place + ".enabled must be true or false";
                return false;
            }
            e.enabled = enabled->bool_val;
        }
        if (const JsonValue* ais = entry.find("ais")) {
            std::set<std::string> once;
            bool ok = ais->is_array();
            if (ok) {
                for (const auto& ai : ais->array_val) {
                    if (!ai.is_string() || !is_login_ai(ai.string_val) || !once.insert(ai.string_val).second) {
                        ok = false;
                        break;
                    }
                    e.ais.push_back(ai.string_val);
                }
            }
            if (!ok) {
                why = place + ".ais must be a list of AI names, each once";
                return false;
            }
        }
        entries.push_back(std::move(e));
    }
    std::sort(entries.begin(), entries.end(),
              [](const SshLoginEntry& a, const SshLoginEntry& b) { return a.name < b.name; });
    out = std::move(entries);
    return true;
}

std::vector<SshLoginEntry> own_ssh_logins(const std::vector<SshLoginEntry>& entries, const CallerContext& caller) {
    std::vector<SshLoginEntry> mine;
    // v1 gives routes only to a walled AI's driver (nexus_policy.py: `if walled: ssh_login_flags(...)`); the admin
    // runs its own ssh, and has none.
    if (caller.is_admin || !is_login_ai(caller.ai_name)) return mine;
    for (const auto& e : entries) {
        if (e.enabled && std::find(e.ais.begin(), e.ais.end(), caller.ai_name) != e.ais.end()) mine.push_back(e);
    }
    return mine;
}

SshLoginFiles ssh_login_files(const std::string& home, const std::string& ai) {
    return SshLoginFiles{home + "/.ssh/nexus-git-mas/" + ai, home + "/.ssh/known_hosts"};
}

bool ssh_login_command_ok(std::string_view command, std::string& why) {
    if (command.empty()) {
        why = "Give command: the deploy gate's verb and its arguments, as one line (as \"sites\").";
        return false;
    }
    if (command.size() > kSshLoginCommandMost) {
        why = "The command is " + std::to_string(command.size()) + " characters; a deploy command is at most " +
              std::to_string(kSshLoginCommandMost) + ".";
        return false;
    }
    const std::vector<std::string_view> words = split_on(command, ' ');
    for (const auto w : words) {
        if (!is_login_word(w)) {
            why = "The command is words one space apart, each a bare long flag (as --staging) or a letter or digit "
                  "followed by letters, digits and ._:/@=+,- : no newline, no control or non-ASCII character, no "
                  "quotes, no shell syntax, no short option, no flag with a value and no absolute path. The gate "
                  "takes only its own verbs.";
            return false;
        }
    }
    for (const auto w : words) {
        for (const auto part : split_on(w, '/')) {
            if (part == "..") {
                why = "The command has a '..' path segment; a deploy command names no path outside its own.";
                return false;
            }
        }
    }
    return true;
}

bool ssh_login_route(const std::string& host, const std::string& login, const std::vector<SshLoginEntry>& mine,
                     SshLoginEntry& out, std::string& why) {
    for (const auto& r : mine) {
        if ((host == r.name || host == r.host) && login == r.user) {
            out = r;
            return true;
        }
    }
    std::string names;
    for (const auto& r : mine) names += (names.empty() ? "" : ", ") + ("login " + r.user + " on host " + r.name);
    why = "No deploy login " + login + "@" + host + " is routed for you. Yours: " + (names.empty() ? "none" : names) +
          ". The server's list (ssh_logins in the server profile's config.json) gives each AI its own.";
    return false;
}

std::string ssh_login_check_files(const SshLoginFiles& files) {
#if defined(_WIN32)
    (void)files;
    return "deploy logins are not served on Windows";
#else
    const std::pair<const char*, const std::string*> both[] = {{"key", &files.key},
                                                               {"known_hosts", &files.known_hosts}};
    for (const auto& [what, path] : both) {
        struct stat st {};
        char real[PATH_MAX];
        if (::lstat(path->c_str(), &st) != 0 || ::realpath(path->c_str(), real) == nullptr) {
            return std::string("its ") + what + " " + *path + " is not there";
        }
        if (*path != real || !S_ISREG(st.st_mode) || st.st_uid != ::getuid()) {
            return std::string("its ") + what + " " + *path + " is not a file of this login's own (no link)";
        }
        if (std::string_view(what) == "key" && (st.st_mode & 077) != 0) {
            return "its key " + *path + " is readable by others than this login";
        }
    }
    return {};
#endif
}

std::vector<std::string> ssh_login_argv(const SshLoginEntry& route, const SshLoginFiles& files,
                                        const std::string& command) {
    // v1 LOGIN_SSH_OPTIONS, in its order, then (v2) the post-quantum key exchange every nexus ssh uses (kPqSshKex).
    std::vector<std::string> argv = {"/usr/bin/ssh", "-F", "/dev/null", "-T", "-i", files.key,
                                     "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes",
                                     "-oForwardAgent=no", "-oForwardX11=no", "-oStrictHostKeyChecking=yes",
                                     "-oUpdateHostKeys=no", "-oIdentitiesOnly=yes", "-oIdentityAgent=none",
                                     "-oPKCS11Provider=none", "-oSecurityKeyProvider=internal",
                                     "-oKnownHostsCommand=none", "-oCanonicalizeHostname=no", "-oSendEnv=-*",
                                     "-oProxyCommand=none", "-oProxyJump=none", "-oControlMaster=no",
                                     "-oControlPath=none", "-oPermitLocalCommand=no", "-oPasswordAuthentication=no",
                                     "-oKbdInteractiveAuthentication=no", "-oHostbasedAuthentication=no",
                                     "-oLogLevel=ERROR", "-oGlobalKnownHostsFile=/dev/null",
                                     std::string("-oKexAlgorithms=") + kPqSshKex,
                                     "-oUserKnownHostsFile=" + files.known_hosts,
                                     "-oHostKeyAlias=" + route.host_key, "-p", std::to_string(route.port), "--",
                                     route.user + "@" + route.host, command};
    return argv;
}

bool ssh_login_reaches_here(const std::string& host) {
#if defined(_WIN32)
    (void)host;
    return true;  // never reached: ssh_login_check_files refuses first on Windows
#else
    auto lower_stripped = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        while (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    };
    const std::string target = lower_stripped(host);
    char name[256] = {};
    std::string own;
    if (::gethostname(name, sizeof name - 1) == 0) {
        own = lower_stripped(name);
        own = own.substr(0, own.find('.'));
    }
    if (target == "localhost" || (!own.empty() && (target == own || target == own + ".local"))) return true;
    const std::string first = target.substr(0, target.find('.'));
    auto ends_with = [&](std::string_view suffix) {
        return target.size() >= suffix.size() && target.compare(target.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if ((first == "localhost" || (!own.empty() && first == own)) &&
        (ends_with(".ts.net") || ends_with(".local") || ends_with(".localdomain"))) {
        return true;
    }
    struct addrinfo hints {};
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    if (::getaddrinfo(target.c_str(), "22", &hints, &res) != 0 || res == nullptr) return false;
    bool here = false;
    for (struct addrinfo* a = res; a != nullptr && !here; a = a->ai_next) {
        if (a->ai_family == AF_INET) {
            const auto* sin = reinterpret_cast<const struct sockaddr_in*>(a->ai_addr);
            const std::uint32_t ip = ntohl(sin->sin_addr.s_addr);
            if ((ip >> 24) == 127 || ip == 0 || (ip >> 16) == 0xA9FE) here = true;
        } else if (a->ai_family == AF_INET6) {
            const auto* sin6 = reinterpret_cast<const struct sockaddr_in6*>(a->ai_addr);
            const struct in6_addr& ip = sin6->sin6_addr;
            if (IN6_IS_ADDR_LOOPBACK(&ip) || IN6_IS_ADDR_UNSPECIFIED(&ip) || IN6_IS_ADDR_LINKLOCAL(&ip)) here = true;
            if (IN6_IS_ADDR_V4MAPPED(&ip)) {
                const std::uint8_t* b = ip.s6_addr + 12;
                if (b[0] == 127 || (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0) || (b[0] == 169 && b[1] == 254)) {
                    here = true;
                }
            }
        } else {
            continue;
        }
        if (here) break;
        // An address this machine holds: it can bind it.
        const int fd = ::socket(a->ai_family, SOCK_DGRAM, 0);
        if (fd < 0) continue;
        struct sockaddr_storage probe {};
        std::memcpy(&probe, a->ai_addr, a->ai_addrlen);
        if (a->ai_family == AF_INET) reinterpret_cast<struct sockaddr_in*>(&probe)->sin_port = 0;
        else reinterpret_cast<struct sockaddr_in6*>(&probe)->sin6_port = 0;
        if (::bind(fd, reinterpret_cast<struct sockaddr*>(&probe), a->ai_addrlen) == 0) here = true;
        ::close(fd);
    }
    ::freeaddrinfo(res);
    return here;
#endif
}

std::string ssh_login_server_home() {
#if defined(_WIN32)
    return {};
#else
    const struct passwd* pw = ::getpwuid(::getuid());
    if (pw == nullptr || pw->pw_dir == nullptr) return {};
    char real[PATH_MAX];
    return ::realpath(pw->pw_dir, real) != nullptr ? std::string(real) : std::string();
#endif
}

std::string ssh_login_server_login() {
#if defined(_WIN32)
    return {};
#else
    const struct passwd* pw = ::getpwuid(::getuid());
    return pw != nullptr && pw->pw_name != nullptr ? std::string(pw->pw_name) : std::string();
#endif
}

BrokerInfraResult handle_ssh_login(const CallerContext& caller, const JsonValue& args, const PolicyEvaluator& policy,
                                   const BrokerDirectory& dir, ProcessRunner& runner) {
    std::string target = "-";
    if (!args.is_object()) return login_refusal(caller, target, "arguments must be a JSON object");
    static const std::set<std::string_view> fields = {"action", "host", "login", "command", "path", "timeoutSeconds"};
    std::vector<std::string> extra;
    for (const auto& kv : args.object_val) {
        if (fields.count(kv.first) == 0) extra.push_back(kv.first);
    }
    if (!extra.empty()) {
        std::sort(extra.begin(), extra.end());
        std::string list;
        for (const auto& e : extra) list += (list.empty() ? "" : ", ") + e;
        return login_refusal(caller, target,
                             "action login takes host, login, command, path and timeoutSeconds; not " + list + ".");
    }
    // No default deadline (v1 LOGIN_SECONDS None, served.deadline): with none given the call runs until the gate
    // answers. The AI's own is any whole number from 1, held as the most an int holds (v1's FOREVER).
    int seconds = INT_MAX;
    if (const JsonValue* tv = args.find("timeoutSeconds")) {
        if (!tv->is_int() || tv->int_val < 1) {
            return login_refusal(caller, target,
                                 "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there "
                                 "is no upper limit). It was " + dump_json(*tv) + ".");
        }
        seconds = tv->int_val > INT_MAX ? INT_MAX : static_cast<int>(tv->int_val);
    }
    std::string host, login, command;
    args.get_string("host", host);
    args.get_string("login", login);
    args.get_string("command", command);

    const PolicyDecision dec = policy.evaluate(PolicyQuery{caller, "nexus_ssh", "login", host, true, args});
    if (!dec.allowed) {
        return BrokerInfraResult{false, true, dec.reason, dec.capability, target, "login", dec.domain, {}};
    }

    SshLoginEntry route;
    std::string why;
    if (!ssh_login_route(host, login, own_ssh_logins(dir.ssh_logins, caller), route, why)) {
        return login_refusal(caller, target, why);
    }
    target = route.user + "@" + route.name;
    if (!ssh_login_command_ok(command, why)) return login_refusal(caller, target, why);
    const std::string server_login = ssh_login_server_login();
    if (route.user == "root" || route.user == "nova" || (!server_login.empty() && route.user == server_login)) {
        return login_refusal(caller, target, "The login " + route.user + " is never a deploy login: root, nova and "
                                             "the server's own login are not reached this way.");
    }
    const std::string home = dir.ssh_login_home.empty() ? ssh_login_server_home() : dir.ssh_login_home;
    if (home.empty()) return login_refusal(caller, target, "This server has no home for deploy logins.");
    const SshLoginFiles files = ssh_login_files(home, caller.ai_name);
    if (const std::string bad = ssh_login_check_files(files); !bad.empty()) {
        return login_refusal(caller, target, "The deploy login " + target + " is not set up for you: " + bad + ".");
    }
    const bool here = dir.ssh_login_host_is_here ? dir.ssh_login_host_is_here(route.host)
                                                 : ssh_login_reaches_here(route.host);
    if (here) {
        return login_refusal(caller, target, "The deploy login " + target + " is on this machine: a deploy login is "
                                             "always another machine's.");
    }

    // Standard input: a file in the caller's own places, reached from the root's handle and read once (never opened
    // again by its path), refused unread over kSshLoginStdinMost.
    std::string stdin_bytes;
    if (const JsonValue* pv = args.find("path")) {
        const std::string not_yours = "That is not a file you can send: name a file in your work directory by a path "
                                      "with no link, '.' or '..' in it, outside any .git.";
        if (!pv->is_string() || pv->string_val.empty() || pv->string_val.find('\0') != std::string::npos) {
            return login_refusal(caller, target, not_yours);
        }
        SshCopyLocalTarget local;
        if (!validate_ssh_copy_local_path(pv->string_val, true, ssh_copy_roots_for(dir, caller), local, why,
                                          ssh_copy_fence_for(dir, caller))) {
            return login_refusal(caller, target, not_yours);
        }
        bool too_large = false;
        if (!confined_read_bytes(local.root, local.rel, kSshLoginStdinMost, stdin_bytes, too_large, why)) {
            return login_refusal(caller, target,
                                 too_large ? "The file for standard input is over 512 MiB, the most a deploy login "
                                             "takes."
                                           : not_yours);
        }
    }

    CommandSpec spec;
    spec.program = "/usr/bin/ssh";
    spec.argv = ssh_login_argv(route, files, command);
    spec.env = {"PATH=/usr/bin:/bin"};
    spec.cwd = "/";
    const CommandOutput out = runner.run(spec, seconds, stdin_bytes);
    if (!out.spawn_error.empty()) {
        return BrokerInfraResult{false, false, "SSH ERROR: " + out.spawn_error, dec.capability, target, "login",
                                 dec.domain, {}};
    }
    if (out.timed_out) {
        return login_refusal(caller, target,
                             "Timed out after " + std::to_string(seconds) + " s (the limit), killed: nexus_ssh login "
                             "was stopped when its timeoutSeconds ran out. Run it again with a higher timeoutSeconds "
                             "(any length; there is no upper limit).");
    }
    std::string output = out.stdout_text;
    if (!out.stderr_text.empty()) {
        if (!output.empty() && output.back() != '\n') output.push_back('\n');
        output += out.stderr_text;
    }
    const bool cut = output.size() > kSshLoginReplyMost;
    if (cut) output.resize(kSshLoginReplyMost);
    return BrokerInfraResult{out.exit_code == 0, false,
                             "Exit " + std::to_string(out.exit_code) + "\n" + output +
                                 (cut ? "\n[output truncated]" : ""),
                             dec.capability, target, "login", dec.domain, {}};
}

}  // namespace nexus::app::broker
