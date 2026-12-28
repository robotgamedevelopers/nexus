// v1.0.80 drivers/claude/src/ssh-identity.ts, ported function by function; each function names its v1 original. The
// regular expressions of v1 are written out as plain scans (no std::regex: a long command line must not cost a deep
// recursion), each with the expression it stands for beside it.
#include "ssh_identity.h"

#include <algorithm>
#include <stdexcept>
#include <cctype>
#include <map>

#include "broker/json.h"

namespace nexus::guards {

namespace {

using Words = std::vector<std::string>;

/** What the analysis knows of the line so far: shell variables (scalars split on blanks, arrays) and exports. */
struct Shell {
    std::string here;
    std::map<std::string, Words> vars;
    std::map<std::string, std::string> exported;
};

/** A reason: its chain of steps, and, when the last is `proxy_command`, the ProxyCommand's own refusal. */
struct Why {
    std::vector<Step> chain;
    std::vector<Frame> inner;
};
using MaybeWhy = std::optional<Why>;
using MaybeFrames = std::optional<std::vector<Frame>>;

struct Ctx {
    const std::string& home;
    const Words& allow;
    const RealPath& realpath;
    int& depth;  // how deep line_refusal is in substitutions, shells and ProxyCommands
    bool comments;  // a comment's words are read (true) or dropped (false): the line is judged both ways
    Nesting& nesting;  // how much it has read in all
};

constexpr int kMaxDepth = kMaxNestingDepth;

Why step(std::string code, std::vector<std::pair<std::string, std::string>> fields = {}) {
    return Why{{Step{std::move(code), std::move(fields)}}, {}};
}

Why prefixed(Step first, Why rest) {
    rest.chain.insert(rest.chain.begin(), std::move(first));
    return rest;
}

std::vector<Frame> refusal(const Words& words, Why why) {
    std::vector<Frame> frames{Frame{words, std::move(why.chain)}};
    frames.insert(frames.end(), why.inner.begin(), why.inner.end());
    return frames;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
bool is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_name_start(char c) { return is_alpha(c) || c == '_'; }
bool is_name_char(char c) { return is_name_start(c) || is_digit(c); }

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool starts_with(const std::string& s, std::string_view p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string& s, std::string_view p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}
bool istarts_with(const std::string& s, std::string_view p) { return starts_with(lower(s), p); }

const std::string* at(const Words& w, size_t i) { return i < w.size() ? &w[i] : nullptr; }
std::string at_or_empty(const Words& w, size_t i) { return i < w.size() ? w[i] : std::string(); }

/** v1: /^[A-Za-z_][A-Za-z0-9_]*$/. */
bool is_name(const std::string& s) {
    if (s.empty() || !is_name_start(s[0])) return false;
    return std::all_of(s.begin(), s.end(), is_name_char);
}

/** v1: /^([A-Za-z_][A-Za-z0-9_]*)=(.*)$/s. */
bool assignment(const std::string& w, std::string& name, std::string& value) {
    if (w.empty() || !is_name_start(w[0])) return false;
    size_t i = 1;
    while (i < w.size() && is_name_char(w[i])) ++i;
    if (i >= w.size() || w[i] != '=') return false;
    name = w.substr(0, i);
    value = w.substr(i + 1);
    return true;
}

/** v1: s.split(/\s+/).filter(Boolean). */
Words split_blanks(const std::string& s) {
    Words out;
    std::string cur;
    for (char c : s) {
        if (is_space(c)) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::string join(const Words& w, std::string_view sep = " ") {
    std::string out;
    for (size_t i = 0; i < w.size(); ++i) {
        if (i > 0) out += sep;
        out += w[i];
    }
    return out;
}

std::string trim(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && is_space(s[b])) ++b;
    while (e > b && is_space(s[e - 1])) --e;
    return s.substr(b, e - b);
}

const std::string kSshValued = "BbcDEeFIiJLlmOoPpQRSWw";
const std::string kScpValued = "cDFiJloPSX";
const std::string kSftpValued = "BbcDFiJloPRSsX";
bool has(const std::string& set, char c) { return set.find(c) != std::string::npos; }

/** v1 optionOf: `-o Key=value`, `-oKey=value`, `-o "Key value"` as [key lowercased, value trimmed]. */
std::pair<std::string, std::string> option_of(const std::string& text) {
    // v1: /^\s*([A-Za-z]+)\s*(?:=\s*|\s+)(.*)$/, whose `.` and `$` stop at a line break.
    size_t i = 0;
    while (i < text.size() && is_space(text[i])) ++i;
    const size_t key0 = i;
    while (i < text.size() && is_alpha(text[i])) ++i;
    const size_t key1 = i;
    size_t j = i;
    while (j < text.size() && is_space(text[j])) ++j;
    size_t value0 = std::string::npos;
    if (key1 > key0) {
        if (j < text.size() && text[j] == '=') {
            value0 = j + 1;
            while (value0 < text.size() && is_space(text[value0])) ++value0;
        } else if (j > key1) {
            value0 = j;
        }
    }
    if (value0 != std::string::npos) {
        const std::string rest = text.substr(value0);
        if (rest.find('\n') == std::string::npos && rest.find('\r') == std::string::npos) {
            return {lower(text.substr(key0, key1 - key0)), trim(rest)};
        }
    }
    return {lower(text), ""};
}

/** An allow-list entry as v1 reads it: `*` within one path segment, the rest literal, the whole of `rel`. */
bool glob_matches(std::string_view pattern, std::string_view rel) {
    size_t p = 0;
    size_t r = 0;
    size_t star = std::string_view::npos;
    size_t star_r = 0;
    while (r < rel.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            star_r = r;
        } else if (p < pattern.size() && pattern[p] == rel[r]) {
            ++p;
            ++r;
        } else if (star != std::string_view::npos && rel[star_r] != '/') {
            p = star + 1;
            r = ++star_r;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

/** v1 keyRefusal: why a key file is not one an AI may offer, or nothing. */
MaybeWhy key_refusal(const std::string& raw, const Shell& sh, const Ctx& ctx) {
    // v1: raw.replace(/^(\$HOME|\$\{HOME\})(?=\/|$)/, '').includes('$')
    std::string rest = raw;
    for (const std::string h : {"$HOME", "${HOME}"}) {
        if (starts_with(raw, h) && (raw.size() == h.size() || raw[h.size()] == '/')) {
            rest = raw.substr(h.size());
            break;
        }
    }
    // ssh's own tokens (%d the home, %u the login, ...) are expanded by ssh, so such a key cannot be proven either.
    if (rest.find('$') != std::string::npos || raw.find('%') != std::string::npos) {
        return step("key_variable", {{"key", raw}});
    }
    const std::string spelled = landing(raw, sh.here, ctx.home, spelled_realpath());
    const std::string real = landing(raw, sh.here, ctx.home, ctx.realpath);
    for (const auto& to : {spelled, real}) {
        if (starts_with(basename_posix(to), "id_")) return step("key_person", {{"key", raw}});
    }
    Words dirs{resolve_posix("/", ctx.home + "/.ssh")};
    if (ctx.realpath) {
        if (const auto h = ctx.realpath(ctx.home)) dirs.push_back(resolve_posix("/", *h + "/.ssh"));
        if (const auto s = ctx.realpath(resolve_posix("/", ctx.home + "/.ssh"))) dirs.push_back(*s);
    }
    for (const auto& to : {spelled, real}) {
        const auto dir = std::find_if(dirs.begin(), dirs.end(), [&](const std::string& d) { return starts_with(to, d + "/"); });
        if (dir == dirs.end()) continue;
        std::string rel = to.substr(dir->size() + 1);
        if (ends_with(rel, ".pub")) rel.resize(rel.size() - 4);
        const bool ok = std::any_of(ctx.allow.begin(), ctx.allow.end(), [&](const std::string& a) { return glob_matches(a, rel); });
        if (!ok) return step("key_not_allowed", {{"key", raw}});
    }
    return std::nullopt;
}

MaybeFrames line_refusal(const std::string& line, Shell& sh, const Ctx& ctx);

/**
 * v1 sshArgvRefusal: why one ssh, scp or sftp argv (words[0] the program) is refused, or nothing when it proves its
 * key. For ssh the first operand (the host) ends the options. `host_follows`: the argv is a command git or rsync runs
 * with the host appended (GIT_SSH_COMMAND, rsync -e).
 */
MaybeWhy ssh_argv_refusal(const Words& words, const Shell& sh, const Ctx& ctx, bool host_follows = false) {
    const std::string program = basename_posix(at_or_empty(words, 0));
    const std::string& valued = program == "scp" ? kScpValued : program == "sftp" ? kSftpValued : kSshValued;
    const bool stop_at_host = program != "scp";
    Words configs;
    Words keys;
    std::optional<std::string> identities_only;
    bool no_connect = false;
    std::optional<std::string> host;
    for (size_t i = 1; i < words.size(); ++i) {
        const std::string w = words[i];
        if (w == "--") {
            if (!host && at(words, i + 1)) host = words[i + 1];
            break;
        }
        if (!starts_with(w, "-") || w == "-") {
            if (stop_at_host) {
                host = w;
                break;
            }
            // scp: an operand with a colon before any slash is a remote one (v1: /^[^/:]+:/).
            const size_t stop = w.find_first_of("/:");
            if (!host && stop != std::string::npos && stop > 0 && w[stop] == ':') host = w;
            continue;
        }
        for (size_t j = 1; j < w.size(); ++j) {
            const char c = w[j];
            if (!has(valued, c)) {
                if (c == 'A') return step("agent_flag");
                // -G prints the configuration and -V the version: neither connects nor offers a key.
                if (program == "ssh" && (c == 'G' || c == 'V')) no_connect = true;
                continue;
            }
            std::optional<std::string> value;
            if (j + 1 < w.size()) {
                value = w.substr(j + 1);
            } else if (const auto* next = at(words, ++i)) {
                value = *next;
            }
            if (!value) break;
            if (c == 'Q' && program == "ssh") no_connect = true;
            if (c == 'F') {
                configs.push_back(*value);
            } else if (c == 'i') {
                keys.push_back(*value);
            } else if (c == 'J') {
                return step("jump_flag");
            } else if (c == 'S' && program != "ssh") {
                return step("program_flag", {{"program", *value}});
            } else if (c == 'o') {
                const auto [key, v] = option_of(*value);
                if (key == "identityfile") {
                    keys.push_back(v);
                } else if (key == "identitiesonly") {
                    if (!identities_only) identities_only = lower(v);
                } else if (key == "forwardagent" && lower(v) != "no" && lower(v) != "false") {
                    return step("agent_option", {{"value", v}});
                } else if (key == "proxyjump") {
                    return step("jump_option");
                } else if (key == "proxycommand") {
                    Shell copy = sh;
                    if (auto inner = line_refusal(v, copy, ctx)) return Why{{Step{"proxy_command", {}}}, std::move(*inner)};
                }
            }
            break;
        }
    }
    // -G and -V print and exit; with no host (or, for scp, no remote operand) nothing connects.
    if (no_connect || (!host && !host_follows)) return std::nullopt;
    const auto other = std::find_if(configs.begin(), configs.end(), [](const std::string& f) { return f != "/dev/null"; });
    if (configs.empty()) return step("reads_ssh_config");
    if (other != configs.end()) return step("reads_config", {{"file", *other}});
    if (keys.empty()) return step("no_key");
    for (const auto& k : keys) {
        if (auto why = key_refusal(k, sh, ctx)) return why;
    }
    if (identities_only != std::optional<std::string>("yes") && identities_only != std::optional<std::string>("true")) {
        return step("no_identities_only");
    }
    return std::nullopt;
}

/** v1 hostIndex: the index of ssh's host among its words (the first operand), or the last index when it has none. */
size_t host_index(const Words& words) {
    for (size_t i = 1; i < words.size(); ++i) {
        const std::string& w = words[i];
        if (w == "--") return i + 1;
        if (!starts_with(w, "-") || w == "-") return i;
        // An option that takes a value, given apart: its value is the next word.
        if (w.size() == 2 && has(kSshValued, w[1])) ++i;
    }
    return words.empty() ? 0 : words.size() - 1;
}

/**
 * v1 expandWord: a word's variables expanded from what the line set. A whole word that is a variable the line does not
 * set is kept as written and named in `unknown`; HOME is kept for landing() to read; a part of a word is expanded where
 * it is known.
 */
constexpr size_t kMaxExpansion = 4u << 20;  // past any command line the system would take

// Variables set from variables multiply: a line whose words pass this is refused as one that cannot be checked
// (judge.cpp), before it fills the server's memory.
void check_expansion(size_t size) {
    if (size > kMaxExpansion) throw std::length_error("expansion");
}

Words expand_word(const std::string& word, const Shell& sh, Words& unknown) {
    // v1: /^\$(?:\{[=~]?([A-Za-z_][A-Za-z0-9_]*)(?:\[[@*]\])?\}|([A-Za-z_][A-Za-z0-9_]*))$/
    std::optional<std::string> whole;
    if (word.size() >= 2 && word[0] == '$') {
        if (word[1] == '{') {
            size_t i = 2;
            if (i < word.size() && (word[i] == '=' || word[i] == '~')) ++i;
            const size_t n0 = i;
            if (i < word.size() && is_name_start(word[i])) {
                while (i < word.size() && is_name_char(word[i])) ++i;
                const std::string name = word.substr(n0, i - n0);
                if (i + 2 < word.size() && word[i] == '[' && (word[i + 1] == '@' || word[i + 1] == '*') && word[i + 2] == ']') {
                    i += 3;
                }
                if (i + 1 == word.size() && word[i] == '}') whole = name;
            }
        } else if (is_name(word.substr(1))) {
            whole = word.substr(1);
        }
    }
    if (whole) {
        if (*whole == "HOME") return {word};
        if (const auto v = sh.vars.find(*whole); v != sh.vars.end()) return v->second;
        if (const auto e = sh.exported.find(*whole); e != sh.exported.end()) return split_blanks(e->second);
        unknown.push_back(word);
        return {word};
    }
    // v1: word.replace(/\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))/g, ...)
    std::string out;
    size_t i = 0;
    while (i < word.size()) {
        check_expansion(out.size());
        if (word[i] == '$' && i + 1 < word.size()) {
            size_t n0 = i + 1;
            size_t n1 = 0;
            size_t end = 0;
            if (word[n0] == '{' && n0 + 1 < word.size() && is_name_start(word[n0 + 1])) {
                size_t k = n0 + 1;
                while (k < word.size() && is_name_char(word[k])) ++k;
                if (k < word.size() && word[k] == '}') {
                    n1 = k;
                    end = k + 1;
                    ++n0;
                }
            } else if (is_name_start(word[n0])) {
                size_t k = n0;
                while (k < word.size() && is_name_char(word[k])) ++k;
                n1 = k;
                end = k;
            }
            if (end > 0) {
                const std::string name = word.substr(n0, n1 - n0);
                const std::string all = word.substr(i, end - i);
                if (name == "HOME") {
                    out += all;
                } else if (const auto v = sh.vars.find(name); v != sh.vars.end()) {
                    out += join(v->second);
                } else if (const auto e = sh.exported.find(name); e != sh.exported.end()) {
                    out += e->second;
                } else {
                    out += all;
                }
                i = end;
                continue;
            }
        }
        out += word[i++];
    }
    return {out};
}

struct Expanded {
    Words argv;
    Words unknown;
};

Expanded expand(const Words& words, const Shell& sh) {
    Expanded e;
    size_t size = 0;
    for (const auto& w : words) {
        const Words more = expand_word(w, sh, e.unknown);
        for (const auto& m : more) size += m.size() + sizeof(m);
        check_expansion(size);
        e.argv.insert(e.argv.end(), more.begin(), more.end());
    }
    return e;
}

/** v1 sshTextRefusal: an ssh command given as text (GIT_SSH_COMMAND, core.sshCommand, rsync -e). */
MaybeWhy ssh_text_refusal(const std::string& text, const std::string& what, const Shell& sh, const Ctx& ctx) {
    const auto simple = simple_commands(text, ctx.comments);
    const auto e = expand(simple.empty() ? Words{} : simple[0].words, sh);
    if (!e.unknown.empty()) return step("text_unset", {{"what", what}, {"text", text}, {"names", join(e.unknown)}});
    if (basename_posix(at_or_empty(e.argv, 0)) != "ssh") return step("text_not_ssh", {{"what", what}, {"text", text}});
    auto why = ssh_argv_refusal(e.argv, sh, ctx, true);
    if (!why) return std::nullopt;
    return prefixed(Step{"text", {{"what", what}}}, std::move(*why));
}

/**
 * v1 splitCommand: a simple command split into its environment assignments and its argv, past keywords and prefixes
 * (shell_words.h command_start, which the kill guard reads commands through too).
 */
void split_command(const Words& words, std::vector<std::pair<std::string, std::string>>& assigns, Words& argv) {
    const size_t i = command_start(words, &assigns);
    argv.assign(words.begin() + static_cast<std::ptrdiff_t>(i), words.end());
}

bool in(const std::string& w, std::initializer_list<const char*> set) {
    return std::any_of(set.begin(), set.end(), [&](const char* s) { return w == s; });
}

enum class Transport { ssh, local, unknown };

/** v1 gitTransport: how git reaches a repository spelling. */
Transport git_transport(const std::string* repo) {
    if (repo == nullptr) return Transport::unknown;
    const std::string& r = *repo;
    for (const char* p : {"ssh://", "git+ssh://", "ssh+git://"}) {
        if (istarts_with(r, p)) return Transport::ssh;
    }
    for (const char* p : {"http://", "https://", "file://", "git://"}) {
        if (istarts_with(r, p)) return Transport::local;
    }
    // A remote helper (v1: /^[a-z][a-z0-9+.-]*::/i).
    if (!r.empty() && is_alpha(r[0])) {
        size_t i = 1;
        while (i < r.size() && (is_alpha(r[i]) || is_digit(r[i]) || r[i] == '+' || r[i] == '.' || r[i] == '-')) ++i;
        if (r.compare(i, 2, "::") == 0) return Transport::local;
    }
    // v1: /^(\/|\.\.?(\/|$)|~|\$HOME|\$\{HOME\})/
    if (starts_with(r, "/") || r == "." || r == ".." || starts_with(r, "./") || starts_with(r, "../") ||
        starts_with(r, "~") || starts_with(r, "$HOME") || starts_with(r, "${HOME}")) {
        return Transport::local;
    }
    // scp-like: a colon before any slash.
    const size_t colon = r.find(':');
    const size_t slash = r.find('/');
    if (colon != std::string::npos && colon > 0 && (slash == std::string::npos || colon < slash)) return Transport::ssh;
    if (slash != std::string::npos || ends_with(r, ".bundle") || ends_with(r, ".git")) return Transport::local;
    return Transport::unknown;
}

using Env = std::map<std::string, std::string>;

std::optional<std::string> get(const Env& env, const std::string& k) {
    const auto it = env.find(k);
    if (it == env.end()) return std::nullopt;
    return it->second;
}

/** v1 gitRefusal. */
MaybeWhy git_refusal(const Words& argv, const Env& env, const Shell& sh, const Ctx& ctx) {
    static const Words kGitGlobalValued{"-C", "-c", "--git-dir", "--work-tree", "--namespace", "--exec-path",
                                       "--config-env"};
    static const Words kGitValued{"--depth", "-b", "--branch", "--origin", "-o", "--upload-pack", "-u", "--template",
                                  "--reference", "--reference-if-able", "--separate-git-dir", "-c", "--config", "--jobs",
                                  "-j", "--shallow-since", "--shallow-exclude", "--receive-pack", "--exec",
                                  "--push-option", "--server-option", "--negotiation-tip",
                                  "--recurse-submodules-default", "--filter", "--deepen", "--repo", "--bundle-uri"};
    auto member = [](const Words& set, const std::string& w) { return std::find(set.begin(), set.end(), w) != set.end(); };
    std::optional<std::string> ssh_command;
    size_t i = 1;
    for (; i < argv.size(); ++i) {
        const std::string& w = argv[i];
        if (!starts_with(w, "-")) break;
        if (member(kGitGlobalValued, w)) {
            const std::string v = at_or_empty(argv, ++i);
            if (w == "-c" && istarts_with(v, "core.sshcommand=")) ssh_command = v.substr(v.find('=') + 1);
            continue;
        }
    }
    const std::string sub = at_or_empty(argv, i);
    const Words rest(argv.begin() + static_cast<std::ptrdiff_t>(std::min(i + 1, argv.size())), argv.end());
    bool net = in(sub, {"push", "fetch", "pull", "clone", "ls-remote", "fetch-pack", "send-pack"});
    if (sub == "archive") net = std::any_of(rest.begin(), rest.end(), [](const std::string& w) { return starts_with(w, "--remote"); });
    if (sub == "remote") net = in(at_or_empty(rest, 0), {"update", "prune", "show"});
    if (sub == "submodule") {
        const auto first = std::find_if(rest.begin(), rest.end(), [](const std::string& w) { return !starts_with(w, "-"); });
        net = first != rest.end() && in(*first, {"update", "sync"});
    }
    if (!net) return std::nullopt;
    Words operands;
    for (size_t k = 0; k < rest.size(); ++k) {
        const std::string& w = rest[k];
        if (w == "--") {
            operands.insert(operands.end(), rest.begin() + static_cast<std::ptrdiff_t>(k + 1), rest.end());
            break;
        }
        if (starts_with(w, "-")) {
            if (member(kGitValued, w)) ++k;
            if (starts_with(w, "--remote=")) operands.insert(operands.begin(), w.substr(9));
            continue;
        }
        operands.push_back(w);
    }
    // The repository is the first operand (the rest are refspecs, HEAD:refs/heads/main, or clone's directory).
    const Transport transport = git_transport(sub == "remote" || sub == "submodule" ? nullptr : at(operands, 0));
    if (transport == Transport::local) return std::nullopt;
    const auto from_env = get(env, "GIT_SSH_COMMAND");
    const auto command = from_env ? from_env : ssh_command;
    const std::string where = transport == Transport::ssh ? "ssh" : "remote";
    if (!command) {
        if (const auto program = get(env, "GIT_SSH")) return step("git_ssh_program", {{"where", where}, {"value", *program}});
        return step("git_no_command", {{"where", where}});
    }
    auto why = ssh_text_refusal(*command, from_env ? "GIT_SSH_COMMAND" : "core.sshCommand", sh, ctx);
    if (!why) return std::nullopt;
    return prefixed(Step{"git_and", {{"where", where}}}, std::move(*why));
}

/** v1 rsyncRefusal. */
MaybeWhy rsync_refusal(const Words& argv, const Env& env, const Shell& sh, const Ctx& ctx) {
    static const std::string kRsyncValued = "efBTM@";
    std::optional<std::string> rsh;
    Words operands;
    for (size_t i = 1; i < argv.size(); ++i) {
        const std::string& w = argv[i];
        if (w == "--") {
            operands.insert(operands.end(), argv.begin() + static_cast<std::ptrdiff_t>(i + 1), argv.end());
            break;
        }
        if (starts_with(w, "--")) {
            if (w == "--rsh") {
                rsh = at(argv, ++i) ? std::optional<std::string>(argv[i]) : std::nullopt;
            } else if (starts_with(w, "--rsh=")) {
                rsh = w.substr(6);
            }
            continue;
        }
        if (starts_with(w, "-") && w != "-") {
            for (size_t j = 1; j < w.size(); ++j) {
                const char c = w[j];
                if (!has(kRsyncValued, c)) continue;
                std::optional<std::string> value;
                if (j + 1 < w.size()) {
                    value = w.substr(j + 1);
                } else if (const auto* next = at(argv, ++i)) {
                    value = *next;
                }
                if (c == 'e') rsh = value;
                break;
            }
            continue;
        }
        operands.push_back(w);
    }
    // A remote over ssh: host:path, not host::module (the daemon) or rsync:// (v1: /^[^/:]+:(?!:)/).
    const bool remote = std::any_of(operands.begin(), operands.end(), [](const std::string& o) {
        if (istarts_with(o, "rsync://")) return false;
        const size_t stop = o.find_first_of("/:");
        return stop != std::string::npos && stop > 0 && o[stop] == ':' && (stop + 1 >= o.size() || o[stop + 1] != ':');
    });
    if (!remote) return std::nullopt;
    const auto command = rsh ? rsh : get(env, "RSYNC_RSH");
    if (!command) return step("rsync_default");
    return ssh_text_refusal(*command, "rsync -e", sh, ctx);
}

/** v1: /ssh|scp|sftp|rsync/i. */
bool names_ssh(const std::string& w) {
    const std::string l = lower(w);
    return l.find("ssh") != std::string::npos || l.find("scp") != std::string::npos ||
           l.find("sftp") != std::string::npos || l.find("rsync") != std::string::npos;
}

/** v1: /^[^\s@/=-][^\s@/=]*@[A-Za-z0-9.[\]:_-]+$/: a login at a host. */
bool is_login_at_host(const std::string& w) {
    const size_t a = w.find('@');
    if (a == std::string::npos || a == 0 || a + 1 >= w.size()) return false;
    if (w[0] == '-') return false;
    for (size_t i = 0; i < a; ++i) {
        if (is_space(w[i]) || w[i] == '/' || w[i] == '=') return false;
    }
    for (size_t i = a + 1; i < w.size(); ++i) {
        const char c = w[i];
        if (!(is_alpha(c) || is_digit(c) || c == '.' || c == '[' || c == ']' || c == ':' || c == '_' || c == '-')) return false;
    }
    return true;
}

/**
 * v1: line.matchAll(/(?:^|[\s;&|])([A-Za-z_][A-Za-z0-9_]*)=\(([^()]*)\)/g): the arrays a line sets, as zsh and bash
 * spell them, S=(ssh -F /dev/null ...).
 */
std::vector<std::pair<std::string, std::string>> arrays_set(const std::string& line) {
    std::vector<std::pair<std::string, std::string>> out;
    size_t p = 0;
    while (p < line.size()) {
        const bool after_sep = p == 0 || is_space(line[p - 1]) || line[p - 1] == ';' || line[p - 1] == '&' || line[p - 1] == '|';
        if (after_sep && is_name_start(line[p])) {
            size_t k = p;
            while (k < line.size() && is_name_char(line[k])) ++k;
            if (k + 1 < line.size() && line[k] == '=' && line[k + 1] == '(') {
                const size_t close = line.find_first_of("()", k + 2);
                if (close != std::string::npos && line[close] == ')') {
                    out.emplace_back(line.substr(p, k - p), line.substr(k + 2, close - (k + 2)));
                    p = close + 1;
                    continue;
                }
            }
        }
        ++p;
    }
    return out;
}

/** v1 lineRefusal: why a shell line is refused under the rule, or nothing. `sh` carries the line's variables. */
MaybeFrames line_refusal(const std::string& line, Shell& sh, const Ctx& ctx) {
    struct Deeper {
        int& depth;
        explicit Deeper(int& d) : depth(d) { ++depth; }
        ~Deeper() { --depth; }
        Deeper(const Deeper&) = delete;
        Deeper& operator=(const Deeper&) = delete;
    } deeper(ctx.depth);
    if (ctx.depth > kMaxDepth || !ctx.nesting.take(line.size())) return std::vector<Frame>{Frame{{line}, {Step{"too_deep", {}}}}};
    for (const auto& [name, body] : arrays_set(ctx.comments ? line : without_comments(line))) {
        const auto simple = simple_commands(body, ctx.comments);
        sh.vars[name] = simple.empty() ? Words{} : simple[0].words;
    }
    for (const auto& simple : simple_commands(line, ctx.comments)) {
        const Words& words = simple.words;
        // A command substitution in backquotes, `ssh ...`, is a line of its own (v1: /`([^`]*)`/g over the words).
        const std::string joined = join(words);
        for (size_t b = joined.find('`'); b != std::string::npos;) {
            const size_t e = joined.find('`', b + 1);
            if (e == std::string::npos) break;
            if (auto why = line_refusal(joined.substr(b + 1, e - b - 1), sh, ctx)) return why;
            b = joined.find('`', e + 1);
        }
        // A command substitution inside a quoted word, "$(ssh ...)", is a line of its own (v1: /\$\((.*)\)/gs).
        for (const auto& w : words) {
            const size_t open = w.find("$(");
            const size_t close = w.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close < open + 2) continue;
            if (auto why = line_refusal(w.substr(open + 2, close - open - 2), sh, ctx)) return why;
        }
        // The lines a here-document runs, `env -S`'s, and the command at each other place its program may start, none of
        // which leaves its state behind.
        const auto aside = [&](const std::string& text) {
            Shell copy = sh;
            return line_refusal(text, copy, ctx);
        };
        for (const auto& script : simple.scripts) {
            if (auto why = aside(script)) return why;
        }
        const std::vector<size_t> starts = command_starts(words);
        for (size_t k = 1; k < starts.size(); ++k) {
            if (auto why = aside(quoted_line(words, starts[k]))) return why;
        }
        if (const auto split = env_split_line(words, *std::max_element(starts.begin(), starts.end()))) {
            if (auto why = aside(*split)) return why;
        }
        std::vector<std::pair<std::string, std::string>> assigns;
        Words raw;
        split_command(words, assigns, raw);
        if (raw.empty()) {
            for (const auto& [k, v] : assigns) {
                if (v.empty() && sh.vars.count(k) != 0) continue;  // the array's own `S=(`, read above
                sh.vars[k] = split_blanks(v);
                if (sh.exported.count(k) != 0) sh.exported[k] = v;
            }
            continue;
        }
        const std::string name0 = basename_posix(raw[0]);
        // `command -v ssh`: a lookup. Only where `command` is the command run.
        bool looked_up = false;
        for (size_t k = 0; k < words.size(); ++k) {
            std::string n;
            std::string v;
            if (assignment(words[k], n, v) || is_keyword(words[k])) continue;
            looked_up = basename_posix(words[k]) == "command" &&
                        (at_or_empty(words, k + 1) == "-v" || at_or_empty(words, k + 1) == "-V");
            break;
        }
        if (looked_up) continue;
        if (name0 == "for" && at_or_empty(raw, 2) == "in") {
            // A loop's variable: its first value stands for them all (hosts, branches).
            const Words first = expand(Words(raw.begin() + 3, raw.begin() + std::min<std::ptrdiff_t>(4, static_cast<std::ptrdiff_t>(raw.size()))), sh).argv;
            const bool plain = !first.empty() &&
                               std::none_of(first.begin(), first.end(), [](const std::string& w) { return w.find('$') != std::string::npos; });
            sh.vars[at_or_empty(raw, 1)] = plain ? first : Words{"value"};
            continue;
        }
        if (name0 == "read") {
            for (size_t k = 1; k < raw.size(); ++k) {
                if (is_name(raw[k])) sh.vars[raw[k]] = Words{"value"};
            }
            continue;
        }
        if (name0 == "export") {
            for (size_t k = 1; k < raw.size(); ++k) {
                std::string n;
                std::string v;
                if (assignment(raw[k], n, v)) {
                    sh.exported[n] = v;
                    sh.vars[n] = split_blanks(v);
                }
            }
            continue;
        }
        if (name0 == "unset") {
            for (size_t k = 1; k < raw.size(); ++k) {
                sh.exported.erase(raw[k]);
                sh.vars.erase(raw[k]);
            }
            continue;
        }
        if (name0 == "cd" || name0 == "pushd") {
            const auto target = std::find_if(raw.begin() + 1, raw.end(), [](const std::string& w) { return !starts_with(w, "-"); });
            sh.here = landing(target == raw.end() ? "~" : *target, sh.here, ctx.home, ctx.realpath);
            continue;
        }
        Env env = sh.exported;
        for (const auto& [k, v] : assigns) env[k] = v;
        if (in(name0, {"sh", "bash", "zsh", "dash", "ksh"})) {
            if (const auto script = script_in_words(raw, 0)) {
                Shell inner{sh.here, {}, env};
                if (auto why = line_refusal(*script, inner, ctx)) return why;
            }
        } else if (name0 == "eval") {
            if (auto why = line_refusal(script_in_words(raw, 0).value_or(""), sh, ctx)) return why;
        }
        // What it reads from its input as a script, with what it has in its environment, and, where this shell puts its
        // variables in the text first, those. (A sourced one has them all.)
        for (const auto& fed : simple.fed) {
            Shell inner{sh.here, fed.expanded || name0 == "." || name0 == "source" ? sh.vars : std::map<std::string, Words>{}, env};
            if (auto why = line_refusal(fed.text, inner, ctx)) return why;
        }
        if (in(name0, {"sh", "bash", "zsh", "dash", "ksh", "eval", ".", "source"})) continue;
        const Expanded e = expand(raw, sh);
        if (std::find(e.unknown.begin(), e.unknown.end(), raw[0]) != e.unknown.end()) {
            // The program is a variable the line does not set: refused only when it reads as an ssh, by its name or by
            // a first operand that is a login at a host (user@host).
            if (names_ssh(raw[0]) || is_login_at_host(at_or_empty(raw, 1))) {
                return refusal(raw, step("program_unset", {{"program", raw[0]}}));
            }
            continue;
        }
        const std::string name = basename_posix(at_or_empty(e.argv, 0));
        Words blind = e.unknown;
        if (name == "ssh" || name == "autossh") {
            const size_t host_at = host_index(raw);
            blind.clear();
            for (const auto& u : e.unknown) {
                const size_t first = static_cast<size_t>(std::find(raw.begin(), raw.end(), u) - raw.begin());
                if (first <= host_at) blind.push_back(u);
            }
        }
        MaybeWhy why;
        if (!blind.empty() && in(name, {"ssh", "scp", "sftp", "autossh", "rsync"})) {
            why = step("argument_unset", {{"argument", blind[0]}});
        } else if (in(name, {"ssh", "scp", "sftp", "autossh"})) {
            Words argv = e.argv;
            if (name == "autossh") argv[0] = "ssh";
            why = ssh_argv_refusal(argv, sh, ctx);
        } else if (name == "rsync") {
            why = rsync_refusal(e.argv, env, sh, ctx);
        } else if (name == "git") {
            why = git_refusal(without_redirections(e.argv), env, sh, ctx);
        }
        if (why) return refusal(e.argv, std::move(*why));
    }
    return std::nullopt;
}

void append_json_fields(std::string& out, const Step& s) {
    out += "{\"code\":" + json_quote(s.code);
    for (const auto& [k, v] : s.fields) out += "," + json_quote(k) + ":" + json_quote(v);
    out += "}";
}

std::string json_words(const Words& words) {
    std::string out = "[";
    for (size_t i = 0; i < words.size(); ++i) out += (i > 0 ? "," : "") + json_quote(words[i]);
    return out + "]";
}

}  // namespace

const std::vector<std::string>& default_ssh_allow() {
    static const Words k{"rowan-pq", "rowan", "fleet-recovery", "nexus-git-mas/*", "nexus-git-robot/*",
                         "nexus-ai-login/*", "nova-localhost"};
    return k;
}

bool parse_ssh_allow(const std::string& json_text, std::vector<std::string>& out, std::string& why) {
    using nexus::app::broker::JsonValue;
    JsonValue root;
    std::string parse_why;
    const auto shape = [&]() {
        why = "allow_list_shape";  // its words: scripts/policy/admin_guards.star REASONS
        return false;
    };
    if (!nexus::app::broker::parse_json(json_text, root, parse_why)) return shape();
    const JsonValue* allow = root.is_object() ? root.find("allow") : nullptr;
    if (allow == nullptr || !allow->is_array()) return shape();
    Words list;
    for (const auto& a : allow->array_val) {
        if (!a.is_string() || a.string_val.empty() || a.string_val[0] == '/') return shape();
        for (size_t i = 0; i <= a.string_val.size();) {
            size_t slash = a.string_val.find('/', i);
            if (slash == std::string::npos) slash = a.string_val.size();
            if (a.string_val.compare(i, slash - i, "..") == 0 && slash - i == 2) return shape();
            i = slash + 1;
        }
        list.push_back(a.string_val);
    }
    out = std::move(list);
    return true;
}

std::optional<SshRefusal> ssh_identity_refusal(const std::string& command, const std::string& cwd,
                                               const std::string& home,
                                               const std::function<std::vector<std::string>()>& allow,
                                               const RealPath& realpath) {
    // The names are looked for in the text as written, as v1 does, and with quotes and backslashes taken out.
    std::string l = lower(command);
    std::string unquoted;
    for (const char c : l) {
        if (c != '\'' && c != '"' && c != '\\') unquoted += c;
    }
    l += "\n" + unquoted;
    bool reachable = l.find('$') != std::string::npos;
    for (const char* n : {"ssh", "scp", "sftp", "rsync", "git"}) reachable = reachable || l.find(n) != std::string::npos;
    if (!reachable) return std::nullopt;
    const Words list = allow();
    int depth = 0;
    // The line is judged twice, with its comments' words read and with them dropped, and refused if either refuses:
    // a comment read as words could set what the shell never sets (`# ; export GIT_SSH_COMMAND=...`), and one dropped
    // could hide what an interactive zsh runs.
    for (const bool comments : {true, false}) {
        Nesting nesting;
        const Ctx ctx{home, list, realpath, depth, comments, nesting};
        Shell sh{!cwd.empty() && cwd[0] == '/' ? cwd : home, {}, {}};
        if (auto frames = line_refusal(command, sh, ctx)) return SshRefusal{std::move(*frames), list};
    }
    return std::nullopt;
}

bool is_shell_tool(const std::string& tool_name) {
    // v1: /^(Bash|Monitor)$|shell|exec/i
    const std::string l = lower(tool_name);
    return l == "bash" || l == "monitor" || l.find("shell") != std::string::npos || l.find("exec") != std::string::npos;
}

namespace {
/** The bytes of the UTF-8 character at `at`, or 0 where there is none (JSON holds nothing else). */
size_t utf8_at(const std::string& s, size_t at) {
    const auto b = [&](size_t k) { return at + k < s.size() ? static_cast<unsigned char>(s[at + k]) : 0U; };
    const unsigned c = b(0);
    const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    for (size_t k = 1; k < n; ++k) {
        if ((b(k) & 0xC0) != 0x80) return 0;
    }
    if ((c == 0xE0 && b(1) < 0xA0) || (c == 0xED && b(1) > 0x9F) || (c == 0xF0 && b(1) < 0x90) || (c == 0xF4 && b(1) > 0x8F)) return 0;
    return n;
}
}  // namespace

std::string json_quote(const std::string& s) {
    static const char* kHex = "0123456789abcdef";
    std::string out = "\"";
    for (size_t at = 0; at < s.size(); ++at) {
        const char ch = s[at];
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x80) {
            const size_t n = utf8_at(s, at);
            if (n == 0) {
                out += "\\ufffd";
            } else {
                out.append(s, at, n);
                at += n - 1;
            }
            continue;
        }
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out += kHex[c >> 4];
                    out += kHex[c & 0xF];
                } else {
                    out += ch;
                }
        }
    }
    return out + "\"";
}

std::string to_json(const SshRefusal& refusal) {
    std::string out = "{\"frames\":[";
    for (size_t f = 0; f < refusal.frames.size(); ++f) {
        if (f > 0) out += ",";
        out += "{\"shown\":" + json_words(refusal.frames[f].shown) + ",\"chain\":[";
        for (size_t s = 0; s < refusal.frames[f].chain.size(); ++s) {
            if (s > 0) out += ",";
            append_json_fields(out, refusal.frames[f].chain[s]);
        }
        out += "]}";
    }
    return out + "],\"allow\":" + json_words(refusal.allow) + "}";
}

}  // namespace nexus::guards
