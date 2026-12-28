// v1.0.80 drivers/claude/src/nexus-kill.ts, ported function by function; each function names its v1 original.
#include "nexus_kill.h"

#include <regex.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <stdexcept>

#include "shell_words.h"
#include "ssh_identity.h"

namespace nexus::guards {

namespace {

using Words = std::vector<std::string>;
using Selects = std::function<bool(const ProcRow&)>;

bool starts_with(const std::string& s, std::string_view p) { return s.compare(0, p.size(), p) == 0; }

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string at_or_empty(const Words& w, size_t i) { return i < w.size() ? w[i] : std::string(); }

constexpr size_t kMaxPatternBuilt = 4096;
constexpr size_t kMaxPatternProduct = 1u << 20;

/**
 * A bound on what a C library builds for a pattern that needs no reading of it: its length times every repeat in it,
 * wherever that stands ({n,m} as m, {n,} as n + 1, + as 2), brackets and escapes included. It can only be too high, so
 * pattern_built below, which reads the pattern, may be wrong about one without letting it past this. False too for a
 * backslash before 1 to 9: a back-reference's matching has no bound.
 */
bool pattern_product_fits(const std::string& p) {
    size_t product = std::max<size_t>(p.size(), 1);
    for (size_t i = 0; i < p.size(); ++i) {
        size_t times = 1;
        if (p[i] == '\\' && i + 1 < p.size() && p[i + 1] >= '1' && p[i + 1] <= '9') return false;
        if (p[i] == '+') times = 2;
        if (p[i] == '{') {
            size_t n = 0;
            for (size_t j = i + 1; j < p.size() && (std::isdigit(static_cast<unsigned char>(p[j])) || p[j] == ','); ++j) {
                if (p[j] == ',') {
                    times = std::max(times, n + 1);
                    n = 0;
                } else {
                    n = std::min(n * 10 + static_cast<size_t>(p[j] - '0'), kMaxPatternProduct);
                }
                times = std::max(times, n);
            }
        }
        if (product > kMaxPatternProduct / times) return false;
        product *= times;
    }
    return true;
}

/**
 * About how many nodes a C library builds for a POSIX extended expression: what stands side by side adds, and a repeat
 * multiplies the one atom or group before it ({n,m} by m, {n,} by n + 1, + by 2). It stops growing just past
 * kMaxPatternBuilt; a back-reference, whose matching has no bound, counts as past it.
 */
size_t pattern_built(const std::string& p) {
    constexpr size_t kPast = kMaxPatternBuilt + 1;
    std::vector<size_t> sums{0};  // one per open group, the whole expression's first
    size_t last = 0;              // the atom or group a repeat would take, already in its group's sum
    const auto put = [&](size_t n) {
        last = std::min(n, kPast);
        sums.back() = std::min(sums.back() + last, kPast);
    };
    const auto repeat = [&](size_t times) {
        sums.back() -= std::min(last, sums.back());
        put(last * std::min(std::max<size_t>(times, 1), kPast));
    };
    for (size_t i = 0; i < p.size(); ++i) {
        const char c = p[i];
        if (c == '\\' && i + 1 < p.size()) {
            if (p[++i] >= '1' && p[i] <= '9') return kPast;
            put(1);
        } else if (c == '[') {
            size_t k = i + 1;
            if (k < p.size() && p[k] == '^') ++k;
            if (k < p.size() && p[k] == ']') ++k;
            while (k < p.size() && p[k] != ']') {
                // [:alpha:], [.x.] and [=x=] are one item of the bracket: their ] does not end it.
                size_t end = std::string::npos;
                if (p[k] == '[' && k + 1 < p.size() && (p[k + 1] == ':' || p[k + 1] == '.' || p[k + 1] == '=')) {
                    end = p.find(std::string{p[k + 1], ']'}, k + 2);
                }
                k = end == std::string::npos ? k + 1 : end + 2;
            }
            i = k;
            put(1);
        } else if (c == '(') {
            sums.push_back(0);
            last = 0;
        } else if (c == ')' && sums.size() > 1) {
            const size_t group = sums.back() + 1;
            sums.pop_back();
            put(group);
        } else if (c == '+') {
            repeat(2);
        } else if (c == '{') {
            size_t n = 0;
            size_t most = 0;
            bool open = false;
            size_t k = i + 1;
            for (; k < p.size() && (std::isdigit(static_cast<unsigned char>(p[k])) || p[k] == ','); ++k) {
                open = p[k] == ',';
                n = open ? 0 : std::min(n * 10 + static_cast<size_t>(p[k] - '0'), kPast);
                most = std::max(most, n);
            }
            repeat(open ? most + 1 : most);
            if (k < p.size() && p[k] == '}') i = k;
        } else if (c != '*' && c != '?') {
            put(1);
        }
    }
    size_t all = 0;
    for (const size_t s : sums) all = std::min(all + s, kPast);
    return all;
}

/**
 * v1 regexOf: a pattern as pkill and killall read it, a POSIX extended regular expression (v1 used JavaScript's, the
 * nearest it had). A pattern that does not compile is taken as text, which errs toward refusing, as in v1.
 */
std::function<bool(const std::string&)> regex_of(const std::string& pattern, bool ignore_case) {
    // regcomp copies what a {n} repeats and recurses into each (, in this process: a pattern past these is no name of a
    // process, and the call is refused as one that cannot be checked (judge.cpp).
    if (pattern.size() > 1024 || std::count(pattern.begin(), pattern.end(), '(') > 64 ||
        !pattern_product_fits(pattern) || pattern_built(pattern) > kMaxPatternBuilt) {
        throw std::length_error("kill pattern");
    }
    auto raw = std::make_unique<regex_t>();
    const int flags = REG_EXTENDED | REG_NOSUB | (ignore_case ? REG_ICASE : 0);
    if (regcomp(raw.get(), pattern.c_str(), flags) == 0) {
        // Compiled: freed with regfree. One that did not compile holds nothing to free.
        auto re = std::shared_ptr<regex_t>(raw.release(), [](regex_t* r) {
            regfree(r);
            delete r;
        });
        return [re](const std::string& s) { return regexec(re.get(), s.c_str(), 0, nullptr, 0) == 0; };
    }
    const std::string p = ignore_case ? lower(pattern) : pattern;
    return [p, ignore_case](const std::string& s) { return (ignore_case ? lower(s) : s).find(p) != std::string::npos; };
}

/** v1 kPkillValued: pkill's options that take a value (macOS and procps); their value is not the pattern. */
bool pkill_valued(const std::string& w) {
    static const Words k{"-F", "-G", "-g", "-J", "-M", "-N", "-P", "-s", "-t", "-U", "-u", "-c", "--signal",
                         "--pidfile", "--group", "--pgroup", "--parent", "--session", "--terminal", "--euid", "--uid",
                         "--ns", "--nslist"};
    return std::find(k.begin(), k.end(), w) != k.end();
}

/** v1: /^-[0-9]+$/ or /^-[A-Z][A-Z0-9]*$/, a signal such as -9 or -TERM. */
bool is_signal_word(const std::string& w) {
    if (w.size() < 2 || w[0] != '-') return false;
    if (std::all_of(w.begin() + 1, w.end(), [](char c) { return c >= '0' && c <= '9'; })) return true;
    if (!(w[1] >= 'A' && w[1] <= 'Z')) return false;
    return std::all_of(w.begin() + 2, w.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); });
}

/** v1 pkillSelects (also pgrep's, for a kill it feeds). */
std::optional<Selects> pkill_selects(const Words& words) {
    bool full = false;
    bool ignore_case = false;
    bool exact = false;
    Words patterns;
    for (size_t i = 1; i < words.size(); ++i) {
        const std::string& w = words[i];
        if (patterns.empty() && starts_with(w, "-") && w != "-") {
            if (w == "--") {
                patterns.insert(patterns.end(), words.begin() + static_cast<std::ptrdiff_t>(i + 1), words.end());
                break;
            }
            if (pkill_valued(w)) {
                ++i;
                continue;
            }
            if (starts_with(w, "--")) {
                full = full || w == "--full";
                ignore_case = ignore_case || w == "--ignore-case";
                exact = exact || w == "--exact";
                continue;
            }
            // A cluster such as -fi, or a signal such as -9 or -TERM.
            if (is_signal_word(w)) continue;
            for (size_t j = 1; j < w.size(); ++j) {
                if (w[j] == 'f') full = true;
                else if (w[j] == 'i') ignore_case = true;
                else if (w[j] == 'x') exact = true;
            }
            continue;
        }
        patterns.push_back(w);
    }
    if (patterns.empty()) return std::nullopt;
    std::vector<std::function<bool(const std::string&)>> tests;
    for (const auto& p : patterns) tests.push_back(regex_of(exact ? "^(" + p + ")$" : p, ignore_case));
    return Selects([tests, full](const ProcRow& r) {
        return std::any_of(tests.begin(), tests.end(), [&](const auto& t) { return t(full ? r.args : r.name); });
    });
}

/** v1 killallSelects. */
std::optional<Selects> killall_selects(const Words& words) {
    bool regex = false;
    bool ignore_case = false;
    Words names;
    for (size_t i = 1; i < words.size(); ++i) {
        const std::string& w = words[i];
        if (names.empty() && starts_with(w, "-") && w != "-") {
            if (w == "--") {
                names.insert(names.end(), words.begin() + static_cast<std::ptrdiff_t>(i + 1), words.end());
                break;
            }
            if (w == "-u" || w == "-t" || w == "-c") {
                ++i;
                continue;
            }
            if (w == "-m" || w == "-r" || w == "--regexp") regex = true;
            if (w == "-I" || w == "--ignore-case") ignore_case = true;
            continue;
        }
        names.push_back(w);
    }
    if (names.empty()) return std::nullopt;
    std::vector<std::function<bool(const std::string&)>> tests;
    for (const auto& n : names) {
        if (regex) {
            tests.push_back(regex_of(n, ignore_case));
        } else {
            tests.push_back([n, ignore_case](const std::string& s) { return ignore_case ? lower(s) == lower(n) : s == n; });
        }
    }
    return Selects([tests](const ProcRow& r) {
        return std::any_of(tests.begin(), tests.end(), [&](const auto& t) { return t(r.name); });
    });
}

/** v1: /^-?[0-9]+$/. */
bool is_pid_word(const std::string& w) {
    const size_t d = !w.empty() && w[0] == '-' ? 1 : 0;
    return w.size() > d && std::all_of(w.begin() + static_cast<std::ptrdiff_t>(d), w.end(), [](char c) { return c >= '0' && c <= '9'; });
}

/**
 * v1 killSelects: `kill`'s first word that starts with a dash is the signal (-9, -TERM, -s TERM), the rest are pids, a
 * negative one a process group; `kill -TERM -1` selects every process this login may signal. A pid is taken as itself
 * and as the leader of its group.
 */
std::optional<Selects> kill_selects(const Words& words) {
    size_t i = 1;
    const std::string first = at_or_empty(words, 1);
    if (first == "-l" || first == "-L") return std::nullopt;
    if (first == "-s" || first == "-n") {
        i = 3;
    } else if (words.size() > 1 && first != "--" && starts_with(first, "-")) {
        i = 2;
    }
    if (at_or_empty(words, i) == "--" && i < words.size()) ++i;
    std::vector<std::int64_t> pids;
    for (size_t k = i; k < words.size(); ++k) {
        if (!is_pid_word(words[k])) continue;
        // The number the word spells, leading zeros dropped (kill reads -0000000000000000001 as -1, as v1's Number()).
        const bool negative = words[k][0] == '-';
        std::string digits = words[k].substr(negative ? 1 : 0);
        digits.erase(0, std::min(digits.find_first_not_of('0'), digits.size() - 1));
        // A number too long to be a pid names no process (v1's Number() of such a word matches none either).
        if (digits.size() > 18) continue;
        const std::int64_t n = std::stoll(digits);
        pids.push_back(negative ? -n : n);
    }
    if (std::find(pids.begin(), pids.end(), -1) != pids.end()) return Selects([](const ProcRow&) { return true; });
    if (pids.empty()) return std::nullopt;
    return Selects([pids](const ProcRow& r) {
        return std::find(pids.begin(), pids.end(), r.pid) != pids.end() ||
               std::find(pids.begin(), pids.end(), -r.pid) != pids.end();
    });
}

/**
 * v1 commandWords: the words from the program on, past assignments, keywords and the prefixes that run the next word
 * (shell_words.h command_start, as the ssh guard reads them). `via_xargs`: one of the prefixes is
 * xargs, whose input adds to the words.
 */
Words command_words(const Words& words, bool* via_xargs = nullptr) {
    const size_t i = command_start(words, nullptr, via_xargs);
    return Words(words.begin() + static_cast<std::ptrdiff_t>(i), words.end());
}

std::optional<Selects> selects_of(const Words& rest) {
    const std::string name = basename_posix(at_or_empty(rest, 0));
    if (name == "pkill") return pkill_selects(rest);
    if (name == "killall") return killall_selects(rest);
    if (name == "kill") return kill_selects(rest);
    return std::nullopt;
}

/**
 * The simple commands of a line and of every command substitution in it, `...` and "$(...)" inside a word (an
 * unquoted $( is split by the tokenizer already). So a kill fed by a pgrep in
 * backquotes, or in a quoted "$(pgrep -f p)", is judged as the kill it is.
 */
void commands_of(const std::string& text, int depth, int max_depth, bool comments, Nesting& nesting, bool& too_deep,
                 std::vector<SimpleCommand>& out) {
    if (too_deep || !nesting.take(text.size())) {
        too_deep = true;
        return;
    }
    // A line inside it. Past the bound, one still to read is refused whole.
    const auto inner = [&](const std::string& line) {
        if (depth >= max_depth) too_deep = true;
        else if (!too_deep) commands_of(line, depth + 1, max_depth, comments, nesting, too_deep, out);
    };
    for (auto& s : simple_commands(text, comments)) {
        // A here-document's lines, `sh -c`'s, eval's and `env -S`'s, and its substitutions.
        for (const auto& script : s.scripts) inner(script);
        for (const auto& fed : s.fed) inner(fed.text);
        const std::vector<size_t> starts = command_starts(s.words);
        for (size_t k = 0; k < starts.size() && !too_deep; ++k) {
            if (const auto script = script_in_words(s.words, starts[k])) inner(*script);
            // Each other place its program may start is a command of its own.
            if (k > 0) inner(quoted_line(s.words, starts[k]));
        }
        if (const auto split = env_split_line(s.words, *std::max_element(starts.begin(), starts.end()))) inner(*split);
        std::string joined;
        for (const auto& w : s.words) joined += (joined.empty() ? "" : " ") + w;
        for (size_t b = joined.find('`'); b != std::string::npos;) {
            const size_t e = joined.find('`', b + 1);
            if (e == std::string::npos) break;
            inner(joined.substr(b + 1, e - b - 1));
            b = joined.find('`', e + 1);
        }
        for (const auto& w : s.words) {
            const size_t open = w.find("$(");
            const size_t close = w.rfind(')');
            if (open != std::string::npos && close != std::string::npos && close >= open + 2) {
                inner(w.substr(open + 2, close - open - 2));
            }
        }
        if (too_deep) return;
        out.push_back(std::move(s));
    }
}

}  // namespace

std::set<std::int64_t> nexus_own_pids(const std::vector<ProcRow>& table, std::int64_t server, std::int64_t harness) {
    std::map<std::int64_t, std::vector<std::int64_t>> children;
    for (const auto& r : table) children[r.ppid].push_back(r.pid);
    const auto kids = [&](std::int64_t p) {
        const auto it = children.find(p);
        return it == children.end() ? std::vector<std::int64_t>{} : it->second;
    };
    // The harness's own children and below are the AI's: they are left out.
    std::set<std::int64_t> mine;
    std::vector<std::int64_t> stack = kids(harness);
    while (!stack.empty()) {
        const std::int64_t p = stack.back();
        stack.pop_back();
        if (!mine.insert(p).second) continue;
        const auto more = kids(p);
        stack.insert(stack.end(), more.begin(), more.end());
    }
    std::set<std::int64_t> own{server};
    // `core run`, the supervisor above `core app server` (core/supervisor/cli_main.cpp), is nexus's too: with it go the
    // server and every AI. No other parent is (v1 left its own supervisor out, which started the server again), nor
    // anything above it.
    const auto row = [&](std::int64_t pid) {
        return std::find_if(table.begin(), table.end(), [&](const ProcRow& r) { return r.pid == pid; });
    };
    if (const auto me = row(server); me != table.end() && me->ppid > 1 && me->args.find(" app server ") != std::string::npos) {
        const auto up = row(me->ppid);
        if (up != table.end() && up->name == me->name && (up->args + " ").find(" run ") != std::string::npos) own.insert(up->pid);
    }
    stack = kids(server);
    while (!stack.empty()) {
        const std::int64_t p = stack.back();
        stack.pop_back();
        if (own.count(p) != 0 || mine.count(p) != 0) continue;
        own.insert(p);
        const auto more = kids(p);
        stack.insert(stack.end(), more.begin(), more.end());
    }
    return own;
}

std::optional<KillRefusal> nexus_kill_refusal(const std::string& command,
                                              const std::function<std::vector<ProcRow>()>& table,
                                              std::int64_t server, std::int64_t harness, int max_depth) {
    std::vector<SimpleCommand> simple;
    bool too_deep = false;
    // The commands of the line with its comments' words read and with them dropped: a kill either reading finds is
    // judged (the ssh guard judges both readings too).
    for (const bool comments : {true, false}) {
        Nesting nesting;
        commands_of(command, 0, max_depth, comments, nesting, too_deep, simple);
    }
    if (too_deep) return KillRefusal{{command}, {}, true};
    // A kill fed by pgrep (`kill $(pgrep -f p)`, `pgrep -f p | xargs kill`): the pgrep selects what the kill ends. A
    // kill with a substitution or under xargs is fed whatever pids it also names.
    const bool fed = std::any_of(simple.begin(), simple.end(), [](const SimpleCommand& s) {
        bool via_xargs = false;
        const Words rest = command_words(s.words, &via_xargs);
        if (basename_posix(at_or_empty(rest, 0)) != "kill") return false;
        const bool substituted = std::any_of(rest.begin(), rest.end(), [](const std::string& w) {
            return w == "$" || w.find('`') != std::string::npos || w.find("$(") != std::string::npos;
        });
        return via_xargs || substituted || !kill_selects(rest).has_value();
    });
    std::vector<std::pair<Words, Selects>> kills;
    for (const auto& s : simple) {
        const Words rest = command_words(s.words);
        const auto selects = fed && basename_posix(at_or_empty(rest, 0)) == "pgrep" ? pkill_selects(rest) : selects_of(rest);
        if (selects) kills.emplace_back(s.words, *selects);
    }
    if (kills.empty()) return std::nullopt;
    const std::vector<ProcRow> rows = table();
    const auto own = nexus_own_pids(rows, server, harness);
    for (const auto& [words, selects] : kills) {
        KillRefusal refusal{words, {}};
        for (const auto& r : rows) {
            if (own.count(r.pid) != 0 && selects(r)) refusal.hits.push_back(r);
        }
        if (!refusal.hits.empty()) return refusal;
    }
    return std::nullopt;
}

std::string to_json(const KillRefusal& refusal) {
    std::string out = refusal.too_deep ? "{\"too_deep\":true,\"shown\":[" : "{\"shown\":[";
    for (size_t i = 0; i < refusal.shown.size(); ++i) out += (i > 0 ? "," : "") + json_quote(refusal.shown[i]);
    // How many, and the first few with the start of their command lines, all the words name (HITS_SHOWN,
    // HIT_ARGS_MAX in scripts/policy/admin_guards.star): the rest of nexus's processes stay out of the answer.
    out += "],\"count\":" + std::to_string(refusal.hits.size()) + ",\"hits\":[";
    for (size_t i = 0; i < std::min<size_t>(refusal.hits.size(), 3); ++i) {
        out += (i > 0 ? "," : "") + std::string("{\"pid\":") + std::to_string(refusal.hits[i].pid) +
               ",\"args\":" + json_quote(refusal.hits[i].args.substr(0, 320)) + "}";
    }
    return out + "]}";
}

}  // namespace nexus::guards
