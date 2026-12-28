#include "app/broker/git_routes.h"

#include <algorithm>
#include <set>

#include "app/broker/policy.h"

namespace nexus::app::broker {

namespace {

bool lower_alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
bool alnum(char c) { return lower_alnum(c) || (c >= 'A' && c <= 'Z'); }
bool only(std::string_view s, std::string_view others) {
    return std::all_of(s.begin(), s.end(), [&](char c) { return alnum(c) || others.find(c) != std::string_view::npos; });
}
bool ends(std::string_view s, std::string_view e) { return s.size() >= e.size() && s.substr(s.size() - e.size()) == e; }

// git_hosts.star _is_user.
bool is_user(std::string_view u) {
    return !u.empty() && u.size() <= 32 && ((u[0] >= 'a' && u[0] <= 'z') || u[0] == '_') &&
           std::all_of(u.begin(), u.end(), [](char c) { return lower_alnum(c) || c == '_' || c == '-'; });
}

bool is_ai(std::string_view a) {
    return !a.empty() && a.size() <= 64 && alnum(a[0]) && only(a, "._-") && a.find("..") == std::string_view::npos;
}

bool is_pattern(std::string_view text) {
    if (text.size() > 512) return false;
    const std::size_t slash = text.find('/');
    if (slash == std::string_view::npos) return false;
    const std::string_view owner = text.substr(0, slash), name = text.substr(slash + 1);
    if (owner.empty() || !alnum(owner[0]) || !only(owner, "_-")) return false;
    if (name == "*") return true;
    return !name.empty() && only(name, "._-") && name != "." && name.find("..") == std::string_view::npos && !ends(name, ".git");
}

// Compared exactly, case and all.
bool matches(const std::string& pattern, const std::string& repository) {
    if (ends(pattern, "/*")) return repository.compare(0, pattern.size() - 1, pattern, 0, pattern.size() - 1) == 0;
    return pattern == repository;
}

const GitHost* find_host(const std::vector<GitHost>& hosts, std::string_view host) {
    for (const GitHost& h : hosts) {
        if (h.host == host) return &h;
    }
    return nullptr;
}

const std::string* alias_of(const GitHost& h, const std::string& ai) {
    const auto it = h.aliases.find(ai);
    return it == h.aliases.end() ? nullptr : &it->second;
}

// Every way git spells a GitHub repository (git_grant.py GITHUB_URLS): one left out sends git to ssh inside the wall.
constexpr const char* kGithubUrls[] = {"git@github.com:",    "ssh://git@github.com/",     "https://github.com/",
                                       "github.com:",        "ssh://github.com/",         "git://github.com/",
                                       "http://github.com/", "git+ssh://git@github.com/", "ssh+git://git@github.com/"};

// git's ext transport splits its command at blanks and reads %: either is escaped with a %.
std::string ext_word(const std::string& word) {
    std::string out;
    for (const char c : word) {
        if (c == '%' || c == ' ') out += '%';
        out += c;
    }
    return out;
}

}  // namespace

bool is_git_ai_name(std::string_view a) { return is_ai(a); }

bool is_git_host_name(std::string_view h) {
    return !h.empty() && h.size() <= 253 && lower_alnum(h[0]) && h.find("..") == std::string_view::npos &&
           std::all_of(h.begin(), h.end(), [](char c) { return lower_alnum(c) || c == '.' || c == '-'; });
}

std::string git_repository(std::string_view path) {
    if (path.size() > 512) return {};
    if (ends(path, "/")) path.remove_suffix(1);
    if (ends(path, ".git")) path.remove_suffix(4);
    const std::size_t slash = path.find('/');
    if (slash == std::string_view::npos) return {};
    const std::string_view owner = path.substr(0, slash), name = path.substr(slash + 1);
    if (owner.empty() || !alnum(owner[0]) || !only(owner, "_-") || name.empty() || name == "." || !only(name, "._-") ||
        name.find("..") != std::string_view::npos) {
        return {};
    }
    return std::string(path);
}

bool parse_git_hosts(const JsonValue& config, std::vector<GitHost>& out, std::string& why) {
    out.clear();
    const JsonValue* listed = config.is_object() ? config.find("git_hosts") : nullptr;
    if (listed == nullptr) return true;
    const auto bad = [&](const std::string& what) {
        out.clear();
        why = "config.json: git_hosts" + what;
        return false;
    };
    if (!listed->is_object()) return bad(" must be an object of host names");
    std::set<std::string> seen;
    for (const auto& [host, entry] : listed->object_val) {
        if (!is_git_host_name(host)) return bad(" has a name that is no host's (lower case letters, digits, '.' and '-')");
        const std::string at = "." + host;
        if (host == kGithubHost) return bad(at + " is built in and cannot be redefined");
        if (!seen.insert(host).second) return bad(at + " is named twice");
        if (!entry.is_object()) return bad(at + " must be an object of user, port, host_key and aliases");
        GitHost h;
        h.host = host;
        std::set<std::string> fields;
        for (const auto& [key, value] : entry.object_val) {
            (void)value;
            if (key != "user" && key != "port" && key != "host_key" && key != "aliases" && key != "repos") {
                return bad(at + ": unknown field (it may hold user, port, host_key, aliases, repos)");
            }
            if (!fields.insert(key).second) return bad(at + " names a field twice");
        }
        if (!entry.get_string("user", h.user) || !is_user(h.user)) return bad(at + ".user must be the login git's ssh uses there");
        const JsonValue* port = entry.find("port");
        if (port == nullptr || !port->is_int() || port->int_val < 1 || port->int_val > 65535) {
            return bad(at + ".port must be the host's ssh port, a whole number from 1 to 65535");
        }
        h.port = static_cast<int>(port->int_val);
        if (!entry.get_string("host_key", h.host_key) || !is_git_host_name(h.host_key)) {
            return bad(at + ".host_key must be the name the host's key is pinned under in known_hosts");
        }
        if (const JsonValue* aliases = entry.find("aliases"); aliases != nullptr) {
            if (!aliases->is_object()) return bad(at + ".aliases must be an object of AI name: that AI's own ssh alias");
            std::set<std::string> taken;
            for (const auto& [ai, alias] : aliases->object_val) {
                if (!is_ai(ai) || !alias.is_string() || !is_git_host_name(alias.string_val)) {
                    return bad(at + ".aliases has an entry that is not an AI's name and its ssh alias");
                }
                if (!taken.insert(alias.string_val).second || !h.aliases.emplace(ai, alias.string_val).second) {
                    return bad(at + ".aliases gives one alias to two AIs: an AI's identity for a git host is its own");
                }
            }
        }
        if (const JsonValue* repos = entry.find("repos"); repos != nullptr) {
            if (!repos->is_object()) return bad(at + ".repos must be an object of AI name: a list of \"owner/name\" or \"owner/*\"");
            for (const auto& [ai, list] : repos->object_val) {
                if (!is_ai(ai)) return bad(at + ".repos has a name that is no AI's");
                if (!list.is_array() || list.array_val.empty() || list.array_val.size() > 256) {
                    return bad(at + ".repos." + ai + " must be a list of 1 to 256 repositories");
                }
                std::vector<std::string>& mine = h.repos[ai];
                if (!mine.empty()) return bad(at + ".repos names " + ai + " twice");
                for (const JsonValue& p : list.array_val) {
                    if (!p.is_string() || !is_pattern(p.string_val)) {
                        return bad(at + ".repos." + ai + " has an entry that is not \"owner/name\" or \"owner/*\"");
                    }
                    if (std::find(mine.begin(), mine.end(), p.string_val) != mine.end()) {
                        return bad(at + ".repos." + ai + " names one repository twice");
                    }
                    mine.push_back(p.string_val);
                }
            }
        }
        out.push_back(std::move(h));
    }
    return true;
}

bool read_git_remote(const std::vector<GitHost>& hosts, const std::string& remote, GitRemote& out, std::string& why) {
    why = "The remote is not one this reads: git@host:owner/name.git, ssh://git@host/owner/name.git or "
          "https://github.com/owner/name, with or without .git.";
    if (remote.empty() || remote.size() > 1024 ||
        std::any_of(remote.begin(), remote.end(), [](char c) { return c <= ' ' || c == '\\' || c == '\x7f'; })) {
        return false;
    }
    std::string user, host, path;
    int port = 0;
    const bool ssh = remote.compare(0, 6, "ssh://") == 0, https = remote.compare(0, 8, "https://") == 0;
    if (ssh || https) {
        const std::string rest = remote.substr(ssh ? 6 : 8);
        const std::size_t slash = rest.find('/');
        if (slash == std::string::npos) return false;
        std::string authority = rest.substr(0, slash);
        path = rest.substr(slash + 1);
        if (const std::size_t a = authority.find('@'); a != std::string::npos) {
            user = authority.substr(0, a);
            authority.erase(0, a + 1);
            if (https || !is_user(user)) return false;
        }
        const std::size_t colon = authority.find(':');
        host = authority.substr(0, colon);
        if (colon != std::string::npos) {
            const std::string digits = authority.substr(colon + 1);
            if (https || digits.empty() || digits.size() > 5 || digits[0] == '0' ||
                !std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                return false;
            }
            port = std::stoi(digits);
            if (port > 65535) return false;
        }
    } else {
        if (remote.find("://") != std::string::npos) return false;
        const std::size_t colon = remote.find(':');
        if (colon == std::string::npos) return false;
        host = remote.substr(0, colon);
        path = remote.substr(colon + 1);
        if (!path.empty() && path[0] == '/') return false;
        if (const std::size_t a = host.find('@'); a != std::string::npos) {
            user = host.substr(0, a);
            host.erase(0, a + 1);
            if (!is_user(user)) return false;
        }
    }
    const std::string repository = git_repository(path);
    if (!is_git_host_name(host) || repository.empty()) return false;
    static const GitHost github = [] {
        GitHost h;
        h.host = h.host_key = kGithubHost;
        h.user = "git";
        return h;
    }();
    const GitHost* target = host == kGithubHost ? &github : find_host(hosts, host);
    if (target == nullptr) {
        why = host + " is not a git host this server reaches: the list is closed (github.com, and the hosts of git_hosts in "
              "the server profile's config.json).";
        return false;
    }
    if (https && host != kGithubHost) {
        why = host + " is reached by ssh: spell the remote " + target->user + "@" + host + ":owner/name.git.";
        return false;
    }
    if (!user.empty() && user != target->user) {
        why = host + " is reached as " + target->user + ", not " + user + ".";
        return false;
    }
    if (port != 0 && port != target->port) {
        why = host + " is reached on port " + std::to_string(target->port) + ", not " + std::to_string(port) + ".";
        return false;
    }
    out = GitRemote{host, repository};
    why.clear();
    return true;
}

std::string github_home(const GitIdentityRow& row) {
    GitRemote home;
    std::string ignored;
    return read_git_remote({}, row.repository, home, ignored) ? home.repository : std::string();
}

bool route_git_request(const std::vector<GitHost>& hosts, const std::string& ai, const GitIdentityRow& row, bool home_only,
                       std::string_view asked, GitRoute& out, std::string& why) {
    out = GitRoute{};
    if (asked.empty() || asked[0] != '@') {
        out.repository = git_repository(asked);
        if (out.repository.empty()) {
            why = "Invalid GitHub repository.";
            return false;
        }
        if (!is_git_host_name(row.github_alias)) {
            why = ai + " has no ssh alias of its own for github.com: give its nova-config row startup.github_ssh_alias, an "
                       "alias whose key is that AI's alone";
            return false;
        }
        if (home_only && out.repository != github_home(row)) {
            why = "Not this AI's home on github.com, the one repository there that this harness reaches.";
            return false;
        }
        out.host = out.host_key = kGithubHost;
        out.user = "git";
        out.alias = row.github_alias;
        return true;
    }
    const std::size_t slash = asked.find('/');
    const GitHost* h = slash == std::string_view::npos ? nullptr : find_host(hosts, asked.substr(1, slash - 1));
    if (h == nullptr) {
        why = "Unknown git host.";
        return false;
    }
    out.repository = git_repository(asked.substr(slash + 1));
    // One .git is taken off what is asked, and no listed name ends in one: a second would make the name decided and the
    // name asked of the host two repositories.
    if (out.repository.empty() || ends(out.repository, ".git")) {
        why = "Invalid GitHub repository.";
        return false;
    }
    const std::string* alias = alias_of(*h, ai);
    if (alias == nullptr) {
        why = ai + " has no ssh alias of its own for " + h->host + ": add one to git_hosts." + h->host +
              ".aliases in the server profile's config.json (an alias whose key is that AI's alone)";
        return false;
    }
    GitRemote home;
    std::string ignored;
    bool reached = read_git_remote(hosts, row.repository, home, ignored) && home.host == h->host &&
                   home.repository == out.repository;
    if (const auto mine = h->repos.find(ai); !reached && mine != h->repos.end()) {
        reached = std::any_of(mine->second.begin(), mine->second.end(),
                              [&](const std::string& p) { return matches(p, out.repository); });
    }
    if (!reached) {
        why = "Not a repository this AI's routes reach on that git host.";
        return false;
    }
    out.host = h->host;
    out.user = h->user;
    out.host_key = h->host_key;
    out.port = h->port;
    out.alias = *alias;
    return true;
}

std::vector<std::string> git_ssh_argv(const GitRoute& route, std::string_view service, const std::string& key_file,
                                      const std::string& known_hosts) {
    if (service != "git-upload-pack" && service != "git-receive-pack") return {};
    return {"/usr/bin/ssh", "-F", "/dev/null", "-T", "-oIdentityFile=" + key_file, "-oBatchMode=yes", "-oConnectTimeout=15",
            // A link that dies ends the run, which no deadline does.
            "-oServerAliveInterval=15", "-oServerAliveCountMax=4", "-oClearAllForwardings=yes", "-oForwardAgent=no",
            "-oForwardX11=no", "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no", "-oIdentitiesOnly=yes",
            "-oIdentityAgent=none", "-oPKCS11Provider=none", "-oSecurityKeyProvider=internal", "-oKnownHostsCommand=none",
            "-oCanonicalizeHostname=no", "-oSendEnv=-*", "-oProxyCommand=none", "-oProxyJump=none", "-oControlMaster=no",
            "-oControlPath=none", "-oPermitLocalCommand=no", "-oPasswordAuthentication=no",
            "-oKbdInteractiveAuthentication=no", "-oHostbasedAuthentication=no", "-oLogLevel=ERROR",
            "-oGlobalKnownHostsFile=/dev/null", std::string("-oKexAlgorithms=") + kPqSshKex,
            "-oUserKnownHostsFile=" + known_hosts, "-oHostKeyAlias=" + route.host_key, "-p", std::to_string(route.port), "--",
            route.user + "@" + route.host, std::string(service) + " '" + route.repository + ".git'"};
}

std::string git_error_packet(std::string_view why) {
    const std::string body = "ERR nexus: " + std::string(why.substr(0, 1000)) + "\n";
    static const char* const kHex = "0123456789abcdef";
    const std::size_t n = body.size() + 4;
    std::string head;
    for (int shift = 12; shift >= 0; shift -= 4) head += kHex[(n >> shift) & 15];
    return head + body;
}

std::vector<std::pair<std::string, std::string>> git_url_settings(const std::vector<GitHost>& hosts, const std::string& ai,
                                                                  const std::string& helper, const std::string& grant,
                                                                  const std::optional<std::string>& github_https) {
    const std::string base = "ext::/bin/sh " + ext_word(helper) + " " + ext_word(grant) + " %S ";
    std::vector<std::pair<std::string, std::string>> out = {{"protocol.ext.allow", "user"}};
    for (const std::string_view url : kGithubUrls) {
        if (url.rfind("http", 0) != 0) {
            out.emplace_back("url." + base + ".insteadOf", std::string(url));
        } else if (github_https.has_value()) {
            out.emplace_back("url." + base + *github_https + ".insteadOf", std::string(url) + *github_https);
        }
    }
    for (const GitHost& h : hosts) {
        if (alias_of(h, ai) == nullptr) continue;
        const std::string at = h.user + "@" + h.host, port = ":" + std::to_string(h.port);
        for (const std::string& url :
             {at + ":", "ssh://" + at + "/", h.host + ":", "ssh://" + h.host + "/", "ssh://" + at + port + "/",
              "ssh://" + h.host + port + "/", "git+ssh://" + at + "/", "ssh+git://" + at + "/"}) {
            out.emplace_back("url." + base + "@" + h.host + "/.insteadOf", url);
        }
    }
    return out;
}

bool git_identity(const std::string& ai, const GitIdentityRow& row, std::string& name, std::string& email, std::string& why) {
    name = row.git_name;
    email = row.git_email;
    if (name.empty()) {
        name = ai;
        if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    }
    if (email.empty()) {
        for (const char c : ai) email += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        email += "@robotgamedevelopers.ai";
    }
    const bool name_ok = name.size() <= 128 && name.front() != ' ' && name.back() != ' ' &&
                         std::none_of(name.begin(), name.end(), [](char c) {
                             return c == '<' || c == '>' || static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
                         });
    if (!name_ok) {
        why = ai + ": startup.git_name must be a name of 1 to 128 printable characters with no < or > and no space at either end";
        return false;
    }
    const std::size_t a = email.find('@');
    const auto dotted = [](std::string_view s, std::string_view others, bool label) {
        std::size_t from = 0, parts = 0;
        while (true) {
            const std::size_t dot = std::min(s.find('.', from), s.size());
            const std::string_view part = s.substr(from, dot - from);
            if (part.empty() || !only(part, others) || (label && (part.size() > 63 || part.front() == '-' || part.back() == '-'))) {
                return std::size_t{0};
            }
            ++parts;
            if (dot == s.size()) return parts;
            from = dot + 1;
        }
    };
    if (email.size() > 254 || a == std::string::npos || dotted(std::string_view(email).substr(0, a), "_%+-", false) == 0 ||
        dotted(std::string_view(email).substr(a + 1), "-", true) < 2) {
        why = ai + ": startup.git_email must be a plain address, local@domain.tld, with no name, brackets or spaces";
        return false;
    }
    return true;
}

bool read_git_rows(std::string_view registry_answer, std::map<std::string, GitIdentityRow>& out, std::string& left_out,
                   std::string& why) {
    out.clear();
    left_out.clear();
    JsonValue doc;
    std::string parse_why, status;
    const JsonValue* result = nullptr;
    const JsonValue* items = nullptr;
    if (parse_json(registry_answer, doc, parse_why, false, 8u * 1024u * 1024u) && doc.is_object()) {
        result = doc.find("result");
        items = doc.find("items");
    }
    if (result == nullptr || !result->is_object() || !result->get_string("status", status) || status != "ok" ||
        items == nullptr || !items->is_array()) {
        why = "nova-config could not read the AI registry";
        return false;
    }
    std::set<std::string> twice;
    for (const JsonValue& item : items->array_val) {
        std::string kind, name;
        const JsonValue* fields = item.is_object() && item.get_string("kind", kind) && kind == "friend" ? item.find("fields") : nullptr;
        if (fields == nullptr || !fields->is_object() || !fields->get_string("name", name) || name.empty()) continue;
        GitIdentityRow row;
        const JsonValue* startup = fields->find("startup");
        std::string bad;
        if (startup != nullptr && startup->is_object()) {
            const auto text = [&](const char* key, std::string& to) {
                const JsonValue* v = startup->find(key);
                if (v == nullptr || v->is_null()) return;
                if (v->is_string()) to = v->string_val;
                else bad = std::string("startup.") + key + " is not text";
            };
            text("repository", row.repository);
            text("github_ssh_alias", row.github_alias);
            text("git_name", row.git_name);
            text("git_email", row.git_email);
        }
        std::string n, e, iwhy;
        if (bad.empty() && !git_identity(name, row, n, e, iwhy)) bad = iwhy;
        if (!bad.empty()) {
            left_out += (left_out.empty() ? "" : "; ") + name + ": " + bad;
            row.git_name.clear();
            row.git_email.clear();
            row.unusable = bad;
        }
        if (!out.emplace(name, row).second) twice.insert(name);
    }
    // Two rows for one AI: neither is chosen.
    for (const std::string& name : twice) {
        out.erase(name);
        left_out += (left_out.empty() ? "" : "; ") + name + ": two registry rows";
    }
    why.clear();
    return true;
}

std::string git_address_taken(const std::map<std::string, GitIdentityRow>& rows, const std::string& ai) {
    const auto address = [&](const std::string& who, const GitIdentityRow& row) {
        std::string name, email, why;
        if (!git_identity(who, row, name, email, why)) return std::string();
        std::transform(email.begin(), email.end(), email.begin(),
                       [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
        return email;
    };
    const auto own = rows.find(ai);
    const std::string mine = address(ai, own == rows.end() ? GitIdentityRow{} : own->second);
    for (const auto& [other, row] : rows) {
        if (other != ai && !mine.empty() && address(other, row) == mine) {
            return ai + ": startup.git_email " + mine + " is also " + other + "'s; each AI commits under an address of its own";
        }
    }
    return {};
}

bool is_guarded_person(std::string_view rules, std::string_view email) {
    // As the guard compares them (guardraw.go normalAddress): lower case, no whitespace anywhere.
    const auto plain = [](std::string_view s) {
        std::string out;
        for (const char c : s) {
            if (c == ' ' || (c >= '\t' && c <= '\r')) continue;
            out += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        }
        return out;
    };
    const std::string mine = plain(email);
    for (std::size_t at = 0; at < rules.size();) {
        const std::size_t end = std::min(rules.find('\n', at), rules.size());
        std::string_view line = rules.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.front() == ' ' || (line.front() >= '\t' && line.front() <= '\r'))) line.remove_prefix(1);
        if (line.rfind("person ", 0) == 0 && !mine.empty() && plain(line.substr(7)) == mine) return true;
    }
    return false;
}

SshAlias read_ssh_alias(std::string_view answer, const std::string& home) {
    SshAlias out;
    const auto add = [&](std::vector<std::string>& to, std::string path) {
        if (path.size() >= 2 && path.front() == '"' && path.back() == '"') path = path.substr(1, path.size() - 2);
        if (path.rfind("~/", 0) == 0) path = home + path.substr(1);
        if (path.empty() || path.front() != '/' || path.find('%') != std::string::npos) return;
        if (std::find(to.begin(), to.end(), path) == to.end()) to.push_back(std::move(path));
    };
    for (std::size_t at = 0; at < answer.size();) {
        const std::size_t end = std::min(answer.find('\n', at), answer.size());
        std::string_view line = answer.substr(at, end - at);
        at = end + 1;
        const std::size_t space = line.find(' ');
        if (space == std::string_view::npos) continue;
        const std::string_view word = line.substr(0, space);
        std::string_view rest = line.substr(space + 1);
        if (word == "identityfile") add(out.keys, std::string(rest));
        if (word != "userknownhostsfile" && word != "globalknownhostsfile") continue;
        while (!rest.empty()) {
            const std::size_t stop = std::min(rest.find(' '), rest.size());
            add(out.known_hosts, std::string(rest.substr(0, stop)));
            rest.remove_prefix(std::min(stop + 1, rest.size()));
        }
    }
    return out;
}

std::string git_alias_key(const SshAlias& alias, const SshAlias& logins_own, const std::string& alias_name,
                          const std::string& home, std::string& why) {
    for (const std::string& key : alias.keys) {
        if (key.rfind(home + "/.ssh/id_", 0) == 0) continue;
        if (std::find(logins_own.keys.begin(), logins_own.keys.end(), key) != logins_own.keys.end()) continue;
        why.clear();
        return key;
    }
    why = "the ssh alias " + alias_name + " has no key of its own in the server login's ssh config: only one the login "
          "uses itself, which no AI is given";
    return {};
}

}  // namespace nexus::app::broker
