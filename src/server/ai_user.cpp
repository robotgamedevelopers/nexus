#include "server/ai_user.h"

#include <algorithm>
#include <set>
#include <sstream>

#include "server/home.h"

namespace nexus::server::aiuser {

namespace {

std::string trimmed(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

std::string parentOf(const std::string& p) {
    const auto slash = p.rfind('/');
    if (slash == std::string::npos || slash == 0) return "/";
    return p.substr(0, slash);
}

std::string baseOf(const std::string& p) {
    const auto slash = p.rfind('/');
    return slash == std::string::npos ? p : p.substr(slash + 1);
}

std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(d[c >> 4]);
        out.push_back(d[c & 15]);
    }
    return out;
}

bool unhex(const std::string& s, std::string* out) {
    if (s.size() % 2 != 0) return false;
    auto v = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    out->clear();
    out->reserve(s.size() / 2);
    for (std::size_t i = 0; i < s.size(); i += 2) {
        const int a = v(s[i]), b = v(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out->push_back(static_cast<char>(a * 16 + b));
    }
    return true;
}

std::vector<std::string> fields(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream in(line);
    for (std::string f; in >> f;) out.push_back(f);
    return out;
}

// The ACL entry the person keeps on an AI user's folders: full control, inherited by everything made inside.

} // namespace

bool under(const std::string& path, const std::string& dir) {
    const std::string d = trimmed(dir);
    if (d.empty()) return false;
    if (d == "/") return !path.empty() && path[0] == '/';
    return path == d || (path.size() > d.size() && path.compare(0, d.size(), d) == 0 && path[d.size()] == '/');
}

std::string runtimeRoot(const std::string& person, bool macos) {
    if (!accounts::isUnixUser(person)) return {};
    return (macos ? std::string("/Users/Shared/nexus-") : std::string("/var/lib/nexus-")) + person;
}

std::string runtimeProgram(const std::string& root) { return root + "/bin/nexus"; }

std::string bundleOf(const std::string& program) {
    const std::string marker = ".app/Contents/MacOS/";
    const std::size_t at = program.rfind(marker);
    if (at == std::string::npos || at == 0 || program[0] != '/' ||
            program.find('/', at + marker.size()) != std::string::npos || at + marker.size() == program.size()) {
        return {};
    }
    return program.substr(0, at + 4);
}

std::string runtimeRootOf(const std::string& program) {
    auto parent = [](const std::string& p) {
        const auto slash = p.rfind('/');
        return slash == std::string::npos || slash == 0 ? std::string("/") : p.substr(0, slash);
    };
    const std::string bundle = bundleOf(program);
    return bundle.empty() ? parent(parent(program)) : parent(bundle);
}

std::vector<std::string> launchArgv(const std::string& root, const std::string& user) {
    // -n: never a password prompt (a rule missing fails at once, with sudo's reason); -C 5: descriptors 3 and 4
    // reach the launcher (the rule's closefrom_override allows it); --: nothing after is sudo's.
    return {kSudo, "-n", "-C", "5", "-u", user, "--", runtimeProgram(root), "server", kLaunchVerb, user};
}

const std::vector<std::string>& allowedEnvNames() {
    static const std::vector<std::string> names{"NEXUS_WALL_READ", "NEXUS_WALL_WRITE", "NEXUS_WALL_DENY",
        "NEXUS_TOOL_ANSWER", "LANG", "LC_ALL", "LC_CTYPE", "TERM", "TZ"};
    return names;
}

bool allowedEnvName(const std::string& name) {
    const auto& names = allowedEnvNames();
    return std::find(names.begin(), names.end(), name) != names.end();
}

std::vector<std::string> allowedEnv(const std::vector<std::string>& env, std::vector<std::string>* dropped) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const std::string& kv : env) {
        const auto eq = kv.find('=');
        const std::string name = eq == std::string::npos ? kv : kv.substr(0, eq);
        if (eq != std::string::npos && allowedEnvName(name) && seen.insert(name).second) {
            out.push_back(kv);
        } else if (dropped != nullptr) {
            dropped->push_back(name);
        }
    }
    return out;
}

std::vector<std::string> loginFiles(const std::string& provider) {
    if (provider == "codex") return {".codex/auth.json"};
    if (provider == "grok") return {".grok/auth.json"};
    if (provider == "muse") return {".config/muse/auth.json"};
    // agy with AGY_CLI_FORCE_FILE_TOKEN_STORAGE (account_runtime.py), its keychain denied by its sandbox profile
    // (antigravity_account.py): the Google grant is this file, which it checks is its own user's.
    if (provider == "antigravity") return {".gemini/antigravity-cli/antigravity-oauth-token"};
    return {};
}

std::string providerRefusal(const std::string& provider) {
    if (!loginFiles(provider).empty()) return {};
    if (provider == "claude") {
        return "the claude harness takes its login from the server's own files and the server's renewer; it runs as "
               "the person until that login is handed over at launch (docs/ai-users.md)";
    }
    return "nexus does not know where the " + provider + " harness keeps its login, so it cannot hand it over";
}

bool dataFlag(const std::string& flag) {
    return flag == "--cwd" || flag == "--memory-dir" || flag == "--read-dir" || flag == "--write-dir" ||
           flag == "--keep-out" || flag == "--project-root" || flag == "--account" || flag == "--account-email" ||
           flag == "--resume" || flag == "--model" || flag == "--effort";
}

std::string unitOf(const std::string& path, const std::string& home, const Look& look) {
    if (look.isDirectory(path)) return path;
    std::string dir = parentOf(path);
    for (std::string at = dir; under(at, home) && trimmed(at) != trimmed(home); at = parentOf(at)) {
        if (look.exists(at + "/pyvenv.cfg") || look.exists(at + "/package.json")) return at;
    }
    if (baseOf(dir) == "bin" && trimmed(parentOf(dir)) != trimmed(home)) return parentOf(dir);
    return dir;
}

std::string unitRefusal(const std::string& unit, const std::string& home) {
    const std::string h = trimmed(home);
    if (trimmed(unit) == h || !under(unit, h)) return unit + " is not a program's directory under " + h;
    for (const char* secret : {"/.nexus/server/accounts", "/.nexus/server/harness", "/.nexus/server/harness-keep",
                               "/.nexus/server/nexus-config", "/.nexus/server/store", "/.nexus/client", "/.ssh",
                               "/.config/nova-secrets", "/.gnupg", "/Library/Keychains"}) {
        const std::string s = h + secret;
        if (under(unit, s) || under(s, unit)) {
            return unit + " holds or is inside " + s + ", where logins and keys live: nexus never publishes it";
        }
    }
    for (const char* top : {"/.nexus", "/.nexus/server", "/.config", "/Library"}) {
        if (trimmed(unit) == h + top) return unit + " is too wide to publish: name the program's own directory";
    }
    return {};
}

std::string mirrorOf(const std::string& root, const std::string& path) { return root + "/mirror" + path; }

// The places in the server's directory that hold programs only, by name (never "anything under ~/.nexus/server"): the
// installed builds (current is a link into them), the vendor CLIs nexus fetched (harness-binaries), and the policy's
// runtime (its python and the grok binary). A unit is a directory inside one of them, never one of them whole.
bool serverProgramDir(const std::string& unit, const std::string& home) {
    for (const char* sub : {"builds", "current", "harness-binaries", "policy-runtime"}) {
        const std::string place = trimmed(home) + "/.nexus/server/" + sub;
        if (under(unit, place) && trimmed(unit) != place) return true;
    }
    return false;
}

Rewrite rewriteArgv(const std::vector<std::string>& argv, const std::string& home, const std::string& root,
                    const Look& look) {
    Rewrite r;
    const std::string h = trimmed(home);
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        const bool data = i > 0 && dataFlag(argv[i - 1]);
        if (a.empty() || a[0] != '/' || !under(a, h)) {
            r.argv.push_back(a);
            continue;
        }
        if (data) {
            r.refusals.push_back(argv[i - 1] + " " + a + " is under " + h + ", which the AI's user cannot enter: "
                                 "move it out first (`nexus-server ai-user plan` says how)");
            r.argv.push_back(a);
            continue;
        }
        const std::string real = look.resolved(a);
        const std::string target = under(real, h) ? real : a;
        if (!under(real, h)) {   // a link out of the home: the place it names is reachable as it is
            r.argv.push_back(real);
            continue;
        }
        const std::string unit = unitOf(target, h, look);
        if (const std::string why = unitRefusal(unit, h); !why.empty()) {
            r.refusals.push_back(why);
            r.argv.push_back(a);
            continue;
        }
        // Only what nexus knows to be a program's (its server's own places, a venv, a package) or its profile (the
        // policy and the roster, no logins): a path of anything else under the home is refused, never published
        // for every AI user to read.
        const bool known = serverProgramDir(unit, h) || look.exists(unit + "/pyvenv.cfg") ||
                           look.exists(unit + "/package.json") || look.exists(unit + "/policy.star");
        if (!known) {
            r.refusals.push_back(a + " is under " + h + " in " + unit + ", which is not a program's directory nexus "
                                 "publishes (a venv, a package, nexus's own, or a profile): put it in one of those");
            r.argv.push_back(a);
            continue;
        }
        if (std::find(r.units.begin(), r.units.end(), unit) == r.units.end()) r.units.push_back(unit);
        r.argv.push_back(mirrorOf(root, target));
    }
    return r;
}

std::string encodeSpec(const Spec& s) {
    std::string out = "nexus-ai-launch 1\n";
    out += "user " + hex(s.user) + "\n";
    for (const std::string& a : s.argv) out += "arg " + hex(a) + "\n";
    for (const std::string& e : s.env) out += "env " + hex(e) + "\n";
    out += "cwd " + hex(s.cwd) + "\n";
    out += "provider " + hex(s.provider) + "\n";
    out += "account " + hex(s.account) + "\n";
    for (const LoginFile& l : s.logins) out += "login " + hex(l.rel) + " " + hex(l.content) + "\n";
    return out + "end\n";
}

bool decodeSpec(const std::string& text, Spec* spec, std::string* why) {
    *spec = {};
    if (text.size() > kMaxSpec * 2 + 4096) {
        *why = "the launch is larger than nexus ever sends";
        return false;
    }
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line) || line != "nexus-ai-launch 1") {
        *why = "the launch does not start with its version line";
        return false;
    }
    bool ended = false;
    while (std::getline(in, line)) {
        if (line == "end") {
            ended = true;
            break;
        }
        const auto f = fields(line);
        std::string a, b;
        if (f.size() == 2 && unhex(f[1], &a)) {
            if (f[0] == "user") spec->user = a;
            else if (f[0] == "arg") spec->argv.push_back(a);
            else if (f[0] == "env") spec->env.push_back(a);
            else if (f[0] == "cwd") spec->cwd = a;
            else if (f[0] == "provider") spec->provider = a;
            else if (f[0] == "account") spec->account = a;
            else {
                *why = "the launch has a line nexus does not write: " + f[0];
                return false;
            }
        } else if (f.size() == 3 && f[0] == "login" && unhex(f[1], &a) && unhex(f[2], &b)) {
            spec->logins.push_back(LoginFile{a, b});
        } else if (f.size() == 1 && (f[0] == "cwd" || f[0] == "provider" || f[0] == "account" || f[0] == "user")) {
            // an empty value
        } else if (f.size() == 2 && f[0] == "login") {
            *why = "a login line without its content";
            return false;
        } else {
            *why = "a line of the launch does not read";
            return false;
        }
    }
    if (!ended) {
        *why = "the launch was cut before its end line";
        return false;
    }
    return true;
}

std::vector<std::string> specRefusals(const Spec& s, const std::string& user, const std::string& root) {
    std::vector<std::string> out;
    if (s.user != user) out.push_back("the launch is for " + s.user + ", and this launcher runs as " + user);
    if (s.argv.empty()) {
        out.push_back("the launch names no program");
    } else if (!under(s.argv[0], root) || s.argv[0].find("/../") != std::string::npos ||
               s.argv[0].find("/./") != std::string::npos) {
        out.push_back("the launch's program " + s.argv[0] + " is not under " + root +
                      ", the only place an AI user's driver is started from");
    }
    for (const std::string& kv : s.env) {
        const auto eq = kv.find('=');
        const std::string name = eq == std::string::npos ? kv : kv.substr(0, eq);
        if (eq == std::string::npos || !allowedEnvName(name)) {
            out.push_back("the launch sets " + name + ", which is not on the launch's list of variables");
        }
    }
    if (s.cwd.empty() || s.cwd[0] != '/') out.push_back("the launch's directory is not an absolute path");
    if (const std::string why = providerRefusal(s.provider); !why.empty()) out.push_back(why);
    if (!accounts::isName(s.account)) out.push_back("the launch's account \"" + s.account + "\" is not a name");
    const auto files = loginFiles(s.provider);
    for (const LoginFile& l : s.logins) {
        if (l.rel != kReceipt && std::find(files.begin(), files.end(), l.rel) == files.end()) {
            out.push_back("the launch carries " + l.rel + ", which is not a " + s.provider + " login file");
        }
        if (l.content.size() > kMaxLogin) out.push_back("the launch's " + l.rel + " is larger than a login");
    }
    return out;
}

std::string backLine(const std::string& rel, const std::string& content) {
    return "back " + hex(rel) + " " + hex(content) + "\n";
}
std::string okLine(const std::string& rel, const std::string& st) { return "ok " + hex(rel) + " " + hex(st) + "\n"; }
std::string noLine(const std::string& rel, const std::string& why) { return "no " + hex(rel) + " " + hex(why) + "\n"; }

bool parseLine(const std::string& line, Line* out) {
    const auto f = fields(line);
    if (f.size() != 3 || (f[0] != "back" && f[0] != "ok" && f[0] != "no")) return false;
    out->kind = f[0];
    return unhex(f[1], &out->rel) && unhex(f[2], &out->value);
}

std::string stamp(const std::string& content) {
    std::uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : content) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    static const char* d = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i, h >>= 4) out[static_cast<std::size_t>(i)] = d[h & 15];
    return out;
}

bool takeAway(const std::string& fileStamp, const std::string& ackedStamp) {
    return !ackedStamp.empty() && fileStamp == ackedStamp;
}

Seed seedDecision(const std::string& storeStamp, const std::string* left, const std::string* seededStamp) {
    if (left != nullptr && seededStamp != nullptr && storeStamp == *seededStamp && stamp(*left) != *seededStamp) {
        return Seed::Keep;
    }
    return Seed::Take;
}

std::vector<std::string> aiFolders(const accounts::Registry& registry, const std::string& ai, const std::string& home,
                                   const std::string& machine) {
    std::vector<std::string> out;
    const accounts::AI* a = registry.aiNamed(ai);
    if (a == nullptr) return out;
    auto add = [&](const std::string& d) {
        if (!d.empty() && std::find(out.begin(), out.end(), d) == out.end()) out.push_back(d);
    };
    for (const accounts::Instance& in : a->instances)
        if (sameMachine(in.machine, machine)) add(in.dir);
    if (registry.memoryOn(ai)) add(aiMemoryDir(home, &registry, ai));
    add(a->cairns);
    return out;
}

namespace {

// Why root must never walk `d` as one of ai's folders (empty: it may): it is, holds or sits inside a place that is
// not the AI's alone. Another AI's folder (on this machine), the runtime root, the system's places, the Users/Shared
// directory every user writes, a volume's root (or what holds one) and the person's home are each refused whether the
// folder is one of them, holds one, or (but for a volume's root, under which AI folders live) sits inside one.
std::string placeRefusal(const std::string& d, const accounts::Registry& registry, const std::string& ai,
                         const std::string& person, const std::string& home, const std::string& machine, bool macos,
                         bool reading) {
    const std::string f = trimmed(d);
    auto overlaps = [&](const std::string& place) { return under(f, place) || under(place, f); };
    if (f == "/" || f.empty()) return d + " is the root of the file system";
    if (f == "/Volumes" || (under(f, "/Volumes") && f.find('/', 9) == std::string::npos)) {
        return d + " is a volume's root (or holds every volume)";
    }
    if (under(home, f)) return d + " holds the home of " + person + ", " + home;
    for (const char* sys : {"/opt", "/usr", "/Library", "/Applications", "/System", "/private", "/Users/Shared", "/bin",
                            "/sbin", "/etc", "/var", "/tmp", "/dev", "/cores"}) {
        if (overlaps(sys)) return d + " is, holds or sits inside " + std::string(sys) + ", a place of the system's";
    }
    if (const std::string root = runtimeRoot(person, macos); !root.empty() && overlaps(root)) {
        return d + " is, holds or sits inside the runtime root " + root;
    }
    if (!reading) {
        for (const accounts::AI& other : registry.ais) {
            if (other.name == ai) continue;
            for (const std::string& o : aiFolders(registry, other.name, home, machine))
                if (overlaps(trimmed(o))) return d + " is, holds or sits inside " + other.name + "'s folder " + o;
        }
    }
    return {};
}

void refuseBusy(const Busy& busy, const std::string& ai, std::vector<std::string>* refusals) {
    if (busy.signInWaiting) {
        refusals->push_back("a sign-in is waiting: finish it or cancel it in the window, then run this again");
    }
    for (const std::string& w : busy.working) {
        refusals->push_back(ai + " is at work (" + w + "): wait for the turn to end, or stop it, then run this again");
    }
}

} // namespace

SwitchPlan planSwitch(const accounts::Registry& before, const std::string& ai, const std::string& user,
                      const std::string& person, const std::string& home, const std::string& machine,
                      const std::string& memoryTo, const Busy& busy, const SwitchLook& look, bool macos) {
    SwitchPlan p;
    p.ai = ai;
    p.user = user;
    p.person = person;
    p.after = before;
    const accounts::AI* a = before.aiNamed(ai);
    if (a == nullptr) {
        p.refusals.push_back("ais.json has no AI named " + ai);
        return p;
    }
    if (a->admin) {
        p.refusals.push_back(ai + " is the admin AI, which runs as the person who runs nexus (" + person + ")");
    }
    if (!macos) {
        p.refusals.push_back("the switch-over is built for macOS only so far (its folder walk sets macOS ACLs by "
                             "descriptor: docs/ai-users.md)");
    }
    if (!accounts::isUnixUser(user)) {
        p.refusals.push_back("\"" + user + "\" is not a Unix user name (1 to 31 lowercase letters, digits, '_' or '-', "
                             "starting with a letter or '_', not root)");
    } else if (user == person) {
        p.refusals.push_back(user + " is the person who runs nexus: to run " + ai + " as the person, `nexus-server "
                             "ai-user back " + ai + "`");
    } else {
        if (!look.userExists(user)) {
            p.refusals.push_back("there is no user " + user + " on this machine: make it first (docs/ai-users.md, "
                                 "\"The users\")");
        } else if (!look.inGroup(user, kGroup)) {
            p.refusals.push_back(user + " is not in the group " + std::string(kGroup) + ", which the published "
                                 "runtime is readable by (docs/ai-users.md, \"The users\")");
        }
        if (!look.inGroup(person, kGroup)) {
            p.refusals.push_back(person + " is not in the group " + std::string(kGroup) + ", so the runtime nexus "
                                 "publishes cannot be given to it (docs/ai-users.md, \"The users\")");
        }
        for (const accounts::AI& other : before.ais)
            if (other.name != ai && other.unixUser == user)
                p.refusals.push_back(user + " is " + other.name + "'s user already: each AI has a user of its own");
    }
    if (a->unixUser == user && !user.empty()) {
        p.refusals.push_back(ai + " runs as " + user + " already: nothing to do");
    }
    for (const std::string& acc : a->accounts) {
        const accounts::Account* account = before.account(acc);
        if (account == nullptr) continue;
        if (const std::string why = providerRefusal(account->provider); !why.empty()) {
            p.refusals.push_back(ai + "'s account " + acc + ": " + why);
        }
        // One login in two users' hands would be renewed in both, spending it twice, and either could write the
        // other's login over: an account serves AIs of one user only.
        for (const accounts::AI& other : before.ais) {
            if (other.name == ai || other.unixUser == user) continue;
            if (std::find(other.accounts.begin(), other.accounts.end(), acc) != other.accounts.end()) {
                p.refusals.push_back(ai + "'s account " + acc + " is also " + other.name + "'s, which runs as " +
                                     (other.unixUser.empty() ? person : other.unixUser) + ": give " + ai +
                                     " an account of its own first");
            }
        }
    }
    refuseBusy(busy, ai, &p.refusals);

    // The folders: every one outside the person's home, reachable by the user.
    accounts::AI* next = p.after.aiNamed(ai);
    for (const std::string& d : aiFolders(before, ai, home, machine)) {
        const bool memory = before.memoryOn(ai) && d == aiMemoryDir(home, &before, ai);
        if (under(d, home)) {
            if (memory && !memoryTo.empty()) {
                if (!memoryTo.empty() && memoryTo[0] != '/') {
                    p.refusals.push_back("--memory " + memoryTo + " is not an absolute directory");
                } else if (under(memoryTo, home)) {
                    p.refusals.push_back("--memory " + memoryTo + " is under " + home + ", which " + user +
                                         " cannot enter: name a directory outside it");
                } else if (const std::string why = placeRefusal(memoryTo, before, ai, person, home, machine, macos,
                                                                false); !why.empty()) {
                    p.refusals.push_back("--memory " + why);
                } else if (look.exists(memoryTo)) {
                    p.refusals.push_back("--memory " + memoryTo + " is there already: name a new directory (nothing "
                                         "is ever copied over one)");
                } else {
                    p.copyMemoryFrom = d;
                    p.copyMemoryTo = memoryTo;
                    p.folders.push_back(memoryTo);
                    next->memory = memoryTo;
                }
                continue;
            }
            p.refusals.push_back(std::string(memory ? "the memory of " : "the folder of ") + ai + ", " + d +
                                 ", is under " + home + ", which " + user + " cannot enter: " +
                                 (memory ? "give --memory <a new directory outside it> to copy it there"
                                         : "move it out first (docs/one-home.md), then run this again"));
            continue;
        }
        if (const std::string why = placeRefusal(d, before, ai, person, home, machine, macos, false); !why.empty()) {
            p.refusals.push_back(why + ": root never walks it as " + ai + "'s folder; give " + ai + " a folder of its own");
            continue;
        }
        if (!look.isDirectory(d)) {
            p.refusals.push_back(d + ", a folder of " + ai + ", is not a directory on this machine");
            continue;
        }
        if (!look.reachable(d, user)) {
            p.refusals.push_back(user + " cannot pass through a directory above " + d + ": give that directory "
                                 "o+x, or the group " + std::string(kGroup) + " g+x");
        }
        if (const std::string linked = look.hardLinked ? look.hardLinked(d) : std::string(); !linked.empty()) {
            p.refusals.push_back(linked + ", in " + d + ", is a hard link (a name of a file elsewhere too, as a "
                                 "package cache's): the switch never changes such a file, so " + user + " could not "
                                 "write it; copy it in place of the link (uv: UV_LINK_MODE=copy), then run this again");
        }
        p.folders.push_back(d);
    }
    for (const std::string& old : a->oldHomes) {
        if (!under(old, home) && look.isDirectory(old)) p.reads.push_back(old);
    }
    for (const std::string& d : p.reads)
        if (const std::string why = placeRefusal(d, before, ai, person, home, machine, macos, true); !why.empty())
            p.refusals.push_back(why + ": root never walks it as an old home of " + ai + "'s; take it out of "
                                 "\"old_homes\"");
    if (!p.refusals.empty()) return p;

    next->unixUser = user;
    const std::string group = user;   // each AI user's private group, gid = uid
    if (!p.copyMemoryFrom.empty()) {
        p.commands.push_back({"/bin/cp", "-pR", p.copyMemoryFrom, p.copyMemoryTo});
        p.steps.push_back("copy " + ai + "'s memory " + p.copyMemoryFrom + " to " + p.copyMemoryTo +
                          " (the old one stays as it is) and point ais.json's \"memory\" at it");
    }
    for (const std::string& d : p.folders) {
        // Object by object: the person's ACL first, then the owner, then nothing for others (the other AI users are
        // others, and a folder left 0755 would stay theirs to read).
        p.commands.push_back(treeArgv(look.program, TreeOp::Give, user, person, group, d));
        p.steps.push_back("make " + d + " " + user + "'s, with " + person + " keeping full control (an ACL), and "
                          "nothing for others (by descriptor, never through a link; a file with more than one name, "
                          "or not " + person + "'s, is left as it is)");
    }
    for (const std::string& d : p.reads) {
        p.commands.push_back(treeArgv(look.program, TreeOp::Read, user, person, group, d));
        p.steps.push_back("let " + user + " read the old home " + d + " (never write it)");
    }
    p.steps.insert(p.steps.begin(), "hold " + ai + " in the running server: its idle drivers retired and every process "
                   "they started ended, none started again until this ends (refused while it is at work)");
    p.steps.push_back("set " + ai + "'s \"unix_user\" to \"" + user + "\" in ais.json and apply it");
    p.steps.push_back("let " + ai + " go: its next turn starts as " + user);
    // Every process of the user ended too, until none is left: the user may have an ssh login of its own (its key
    // in its home) that could change its folders' names as root walks them. The walk is safe against that anyway
    // (it follows no name), and this keeps what the walk sees what the person meant.
    p.steps.insert(p.steps.begin() + 1, "end every process running as " + user + ", until none is left");
    p.stages.push_back({SwitchPlan::Stage::Kind::Hold, {}});
    p.stages.push_back({SwitchPlan::Stage::Kind::EndUser, {kSudo, "-n", "/usr/bin/pkill", "-KILL", "-u", user}});
    for (const auto& c : p.commands) p.stages.push_back({SwitchPlan::Stage::Kind::Run, c});
    p.stages.push_back({SwitchPlan::Stage::Kind::Apply, {}});
    p.stages.push_back({SwitchPlan::Stage::Kind::Release, {}});
    return p;
}

SwitchPlan planBack(const accounts::Registry& before, const std::string& ai, const std::string& person,
                    const std::string& personGroup, const std::string& home, const std::string& machine,
                    const Busy& busy, const SwitchLook& look, bool macos, const std::string& finishUser) {
    SwitchPlan p;
    p.ai = ai;
    p.person = person;
    p.back = true;
    p.after = before;
    const accounts::AI* a = before.aiNamed(ai);
    if (a == nullptr) {
        p.refusals.push_back("ais.json has no AI named " + ai);
        return p;
    }
    if (a->unixUser.empty() && finishUser.empty()) {
        p.refusals.push_back(ai + " runs as " + person + " already: nothing to do (a back that stopped half way is "
                             "finished with `nexus-server ai-user back " + ai + " --finish <user>`)");
        return p;
    }
    if (!a->unixUser.empty() && !finishUser.empty() && finishUser != a->unixUser) {
        p.refusals.push_back(ai + " runs as " + a->unixUser + ", not " + finishUser);
        return p;
    }
    p.user = a->unixUser.empty() ? finishUser : a->unixUser;
    if (!accounts::isUnixUser(p.user) || p.user == person) {
        p.refusals.push_back("\"" + p.user + "\" is not an AI's Unix user name");
        return p;
    }
    if (!macos) {
        p.refusals.push_back("the switch-over is built for macOS only so far (its folder walk sets macOS ACLs by "
                             "descriptor: docs/ai-users.md)");
    }
    refuseBusy(busy, ai, &p.refusals);
    for (const std::string& d : aiFolders(before, ai, home, machine))
        if (look.isDirectory(d)) p.folders.push_back(d);
    for (const std::string& old : a->oldHomes)
        if (!under(old, home) && look.isDirectory(old)) p.reads.push_back(old);
    for (const std::string& d : p.folders)
        if (const std::string why = placeRefusal(d, before, ai, person, home, machine, macos, false); !why.empty())
            p.refusals.push_back(why + ": root never walks it as " + ai + "'s folder; take it back by hand");
    for (const std::string& d : p.reads)
        if (const std::string why = placeRefusal(d, before, ai, person, home, machine, macos, true); !why.empty())
            p.refusals.push_back(why + ": root never walks it as an old home of " + ai + "'s");
    if (!p.refusals.empty()) return p;
    p.after.aiNamed(ai)->unixUser.clear();
    p.steps.push_back("hold " + ai + " in the running server: its idle drivers retired and every process they started "
                      "ended, none started again until this ends (refused while it is at work)");
    // Every process of the user ended before its folders are taken, again until none is left. An ssh login of the
    // user's (its key is in its home) could still begin during the walk and swap names in its folders; the walk is
    // safe against that, as it changes nothing by name and follows no link.
    const std::vector<std::string> end = {kSudo, "-n", "/usr/bin/pkill", "-KILL", "-u", p.user};
    p.steps.push_back("end every process running as " + p.user + ", until none is left");
    for (const std::string& d : p.folders) {
        p.commands.push_back(treeArgv(look.program, TreeOp::Take, p.user, person, personGroup, d));
        p.steps.push_back("make " + d + " " + person + "'s again, its ACLs taken off (by descriptor, never through a "
                          "link; a file with more than one name is left as it is)");
    }
    for (const std::string& d : p.reads) {
        p.commands.push_back(treeArgv(look.program, TreeOp::Unread, p.user, person, personGroup, d));
        p.steps.push_back("take back " + p.user + "'s reading of the old home " + d);
    }
    // ais.json first, before the folders: a back the hold's lapse stops half way leaves an AI that runs as the
    // person, who has the ACL on what is not taken yet and owns what is (TurnCanWrite); --finish completes it.
    p.steps.insert(p.steps.begin() + 2, "take \"unix_user\" out of " + ai + "'s entry in ais.json and apply it");
    p.steps.push_back("let " + ai + " go: its next turn starts as " + person);
    p.stages.push_back({SwitchPlan::Stage::Kind::Hold, {}});
    p.stages.push_back({SwitchPlan::Stage::Kind::EndUser, end});
    p.stages.push_back({SwitchPlan::Stage::Kind::Apply, {}});
    for (const auto& c : p.commands) p.stages.push_back({SwitchPlan::Stage::Kind::Run, c});
    p.stages.push_back({SwitchPlan::Stage::Kind::Release, {}});
    return p;
}

const char* treeOpName(TreeOp op) {
    switch (op) {
        case TreeOp::Give: return "give";
        case TreeOp::Take: return "take";
        case TreeOp::Read: return "read";
        case TreeOp::Unread: return "unread";
    }
    return "";
}

std::vector<std::string> treeArgv(const std::string& program, TreeOp op, const std::string& user,
                                  const std::string& person, const std::string& group, const std::string& dir) {
    std::vector<std::string> c = {kSudo, "-n", program, "server", kTreeVerb, treeOpName(op), user, person};
    if (op == TreeOp::Take) c.push_back(group);
    c.push_back(dir);
    return c;
}

std::string sudoersText(const std::string& person, const std::string& root, const std::vector<std::string>& users) {
    const std::string program = runtimeProgram(root);
    std::string out =
        "# nexus: the nexus server, running as " + person + ", starts each AI's harness as that AI's own Unix user\n"
        "# (docs/ai-users.md). One command per user, with its whole argv fixed: no shell, no other program, no\n"
        "# environment passed through (env_reset, no SETENV), descriptors 3 and 4 kept (closefrom_override, for\n"
        "# `sudo -C 5`), no pseudo-terminal. Install as /etc/sudoers.d/nexus-ai, owner root, mode 0440, after\n"
        "# `visudo -cf` passes. Generated by `nexus-server ai-user sudoers`.\n";
    std::string alias = "Cmnd_Alias NEXUS_AI_LAUNCH = ";
    for (std::size_t i = 0; i < users.size(); ++i) {
        alias += (i == 0 ? "" : ", \\\n    ") + program + " server " + kLaunchVerb + " " + users[i];
    }
    out += alias + "\n";
    out += "Defaults!NEXUS_AI_LAUNCH env_reset, closefrom_override, !use_pty, !log_output, !lecture\n";
    for (const std::string& u : users) {
        out += person + " ALL = (" + u + ") NOPASSWD: " + program + " server " + kLaunchVerb + " " + u + "\n";
    }
    return out;
}

} // namespace nexus::server::aiuser
