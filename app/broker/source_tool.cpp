// nexus_source. Grep is a Thompson NFA: repeats are loops, epsilon closure is a visited set,
// and one visit budget covers the whole scan. Nothing here sleeps or reads a clock.
#include "app/broker/missing_tools.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::broker {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kReadDefault = 400;
constexpr std::size_t kReadMax = 2000;
constexpr std::size_t kOutputMax = 1u << 20;
constexpr int kGrepMatches = 200;
constexpr int kGrepLine = 300;
constexpr std::size_t kGrepFileMax = 4u << 20;
constexpr std::size_t kSniff = 8192;
// One visit per state per input byte of the largest file we scan, with room for a modest pattern.
constexpr std::uint64_t kStepBudget = (std::uint64_t(4) << 20) * 64;
constexpr const char* kStart = "docs/the-code-that-runs-you.md";

BrokerInfraResult ok_text(std::string text) {
    BrokerInfraResult r;
    r.ok = true;
    r.text = std::move(text);
    r.action = "source";
    return r;
}
BrokerInfraResult err_text(std::string text) {
    BrokerInfraResult r;
    r.ok = false;
    r.refused = true;
    r.text = std::move(text);
    r.action = "source";
    return r;
}

std::string word_of(const JsonValue& v) {
    if (v.is_string()) return v.string_val;
    if (v.is_int()) return std::to_string(v.int_val);
    if (v.is_bool()) return v.bool_val ? "True" : "False";
    if (v.is_null()) return "None";
    return "";
}

bool next_cp(std::string_view s, std::size_t& i, char32_t& cp) {
    if (i >= s.size()) return false;
    const auto u = static_cast<unsigned char>(s[i]);
    auto bad = [&] {
        cp = 0xFFFD;
        ++i;
        return true;
    };
    if (u < 0x80) {
        cp = u;
        ++i;
        return true;
    }
    int need = u < 0xE0 ? 1 : u < 0xF0 ? 2 : u < 0xF8 ? 3 : -1;
    if (need < 0 || i + static_cast<std::size_t>(need) >= s.size()) return bad();
    char32_t v = u & (need == 1 ? 0x1F : need == 2 ? 0x0F : 0x07);
    for (int n = 1; n <= need; ++n) {
        unsigned char c = static_cast<unsigned char>(s[i + static_cast<std::size_t>(n)]);
        if ((c & 0xC0) != 0x80) return bad();
        v = (v << 6) | (c & 0x3F);
    }
    i += static_cast<std::size_t>(need) + 1;
    cp = v;
    return true;
}

std::vector<char32_t> decode(std::string_view s) {
    std::vector<char32_t> out;
    std::size_t i = 0;
    char32_t cp = 0;
    while (next_cp(s, i, cp)) out.push_back(cp);
    return out;
}

std::string encode_cps(const std::vector<char32_t>& cps, std::size_t n) {
    std::string o;
    for (std::size_t i = 0; i < n && i < cps.size(); ++i) {
        char32_t c = cps[i];
        if (c < 0x80) o.push_back(static_cast<char>(c));
        else if (c < 0x800) {
            o.push_back(static_cast<char>(0xC0 | (c >> 6)));
            o.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            o.push_back(static_cast<char>(0xE0 | (c >> 12)));
            o.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            o.push_back(static_cast<char>(0xF0 | (c >> 18)));
            o.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            o.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return o;
}

std::string show_line(const std::vector<char32_t>& cps) {
    if (static_cast<int>(cps.size()) <= kGrepLine) return encode_cps(cps, cps.size());
    return encode_cps(cps, static_cast<std::size_t>(kGrepLine)) + "\u2026";
}

struct State {
    enum Op { Split, Char, Any, Cls, Bol, Eol, Bound, Match } op = Match;
    char32_t c = 0;
    bool neg = false;
    bool yes = true;
    std::vector<std::pair<char32_t, char32_t>> ranges;
    int out = -1;
    int out2 = -1;
};

struct Patch {
    int state = -1;
    int slot = 0;
};

struct Frag {
    int start = -1;
    std::vector<Patch> outs;
};

struct Prog {
    std::vector<State> states;
    int start = 0;
    std::string error;
};

void patch_to(std::vector<State>& st, const std::vector<Patch>& ps, int target) {
    for (const Patch& p : ps) {
        if (p.state < 0 || p.state >= static_cast<int>(st.size())) continue;
        if (p.slot == 0) st[static_cast<std::size_t>(p.state)].out = target;
        else st[static_cast<std::size_t>(p.state)].out2 = target;
    }
}

int add_state(std::vector<State>& st, State s) {
    st.push_back(std::move(s));
    return static_cast<int>(st.size()) - 1;
}

bool in_ranges(const std::vector<std::pair<char32_t, char32_t>>& ranges, bool neg, char32_t c) {
    bool hit = false;
    for (const auto& rg : ranges)
        if (c >= rg.first && c <= rg.second) hit = true;
    return neg ? !hit : hit;
}

struct Node {
    enum Kind { Empty, Lit, Any, Cls, Bol, Eol, Bound, Cat, Alt, Rep } k = Empty;
    char32_t lit = 0;
    bool neg = false;
    bool yes = true;
    int rmin = 0;
    int rmax = -1;
    std::vector<std::pair<char32_t, char32_t>> ranges;
    std::unique_ptr<Node> a, b;
};

Frag compile_node(const Node* n, std::vector<State>& st);

Frag compile_node(const Node* n, std::vector<State>& st) {
    if (n == nullptr || n->k == Node::Empty) return {};
    switch (n->k) {
    case Node::Empty: return {};
    case Node::Lit:
    case Node::Any:
    case Node::Cls:
    case Node::Bol:
    case Node::Eol:
    case Node::Bound: {
        State s;
        if (n->k == Node::Lit) { s.op = State::Char; s.c = n->lit; }
        else if (n->k == Node::Any) s.op = State::Any;
        else if (n->k == Node::Cls) { s.op = State::Cls; s.neg = n->neg; s.ranges = n->ranges; }
        else if (n->k == Node::Bol) s.op = State::Bol;
        else if (n->k == Node::Eol) s.op = State::Eol;
        else { s.op = State::Bound; s.yes = n->yes; }
        const int id = add_state(st, std::move(s));
        return {id, {{id, 0}}};
    }
    case Node::Cat: {
        Frag a = compile_node(n->a.get(), st);
        Frag b = compile_node(n->b.get(), st);
        if (a.start < 0) return b;
        if (b.start < 0) return a;
        patch_to(st, a.outs, b.start);
        return {a.start, std::move(b.outs)};
    }
    case Node::Alt: {
        Frag a = compile_node(n->a.get(), st);
        Frag b = compile_node(n->b.get(), st);
        State sp;
        sp.op = State::Split;
        const int id = add_state(st, sp);
        std::vector<Patch> outs;
        if (a.start < 0) outs.push_back({id, 0});
        else {
            st[static_cast<std::size_t>(id)].out = a.start;
            outs.insert(outs.end(), a.outs.begin(), a.outs.end());
        }
        if (b.start < 0) outs.push_back({id, 1});
        else {
            st[static_cast<std::size_t>(id)].out2 = b.start;
            outs.insert(outs.end(), b.outs.begin(), b.outs.end());
        }
        return {id, std::move(outs)};
    }
    case Node::Rep: {
        Frag body = compile_node(n->a.get(), st);
        if (n->rmin == 0 && n->rmax == 1) {
            if (body.start < 0) return {};
            State sp;
            sp.op = State::Split;
            const int id = add_state(st, sp);
            st[static_cast<std::size_t>(id)].out = body.start;
            auto outs = body.outs;
            outs.push_back({id, 1});
            return {id, std::move(outs)};
        }
        if (n->rmin == 0) {
            if (body.start < 0) return {};
            State sp;
            sp.op = State::Split;
            const int id = add_state(st, sp);
            st[static_cast<std::size_t>(id)].out = body.start;
            patch_to(st, body.outs, id);
            return {id, {{id, 1}}};
        }
        if (body.start < 0) return {};
        State sp;
        sp.op = State::Split;
        const int id = add_state(st, sp);
        st[static_cast<std::size_t>(id)].out = body.start;
        patch_to(st, body.outs, id);
        return {body.start, {{id, 1}}};
    }
    }
    return {};
}

struct Parser {
    std::string pat;
    std::size_t i = 0;
    std::string error;
    bool fail(const std::string& e) {
        error = e;
        return false;
    }
    bool parse(std::unique_ptr<Node>& out) {
        if (!parse_alt(out)) return false;
        if (i != pat.size()) {
            if (error.empty()) error = "bad pattern at position " + std::to_string(i);
            return false;
        }
        return true;
    }
    bool parse_alt(std::unique_ptr<Node>& out) {
        if (!parse_concat(out)) return false;
        while (i < pat.size() && pat[i] == '|') {
            ++i;
            std::unique_ptr<Node> r;
            if (!parse_concat(r)) return false;
            auto n = std::make_unique<Node>();
            n->k = Node::Alt;
            n->a = std::move(out);
            n->b = std::move(r);
            out = std::move(n);
        }
        return true;
    }
    bool parse_concat(std::unique_ptr<Node>& out) {
        out = std::make_unique<Node>();
        out->k = Node::Empty;
        while (i < pat.size() && pat[i] != '|' && pat[i] != ')') {
            std::unique_ptr<Node> atom;
            if (!parse_repeat(atom)) return false;
            if (out->k == Node::Empty) out = std::move(atom);
            else {
                auto n = std::make_unique<Node>();
                n->k = Node::Cat;
                n->a = std::move(out);
                n->b = std::move(atom);
                out = std::move(n);
            }
        }
        return true;
    }
    bool parse_repeat(std::unique_ptr<Node>& out) {
        if (!parse_atom(out)) return false;
        if (i >= pat.size()) return true;
        int rmin = 0, rmax = 0;
        bool rep = true;
        if (pat[i] == '*') { rmin = 0; rmax = -1; }
        else if (pat[i] == '+') { rmin = 1; rmax = -1; }
        else if (pat[i] == '?') { rmin = 0; rmax = 1; }
        else if (pat[i] == '{') return fail("brace repeats {m,n} are not supported");
        else rep = false;
        if (!rep) return true;
        ++i;
        if (i < pat.size() && (pat[i] == '*' || pat[i] == '+' || pat[i] == '?' || pat[i] == '{'))
            return fail("nothing to repeat at position " + std::to_string(i));
        auto n = std::make_unique<Node>();
        n->k = Node::Rep;
        n->rmin = rmin;
        n->rmax = rmax;
        n->a = std::move(out);
        out = std::move(n);
        return true;
    }
    bool parse_escape_cp(char32_t& cp, bool& special, char& kind) {
        special = false;
        kind = 0;
        if (i + 1 >= pat.size()) return fail("bad escape at position " + std::to_string(i));
        const char e = pat[++i];
        ++i;
        if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S' || e == 'b' || e == 'B') {
            special = true;
            kind = e;
            return true;
        }
        if (e == 'n') cp = '\n';
        else if (e == 't') cp = '\t';
        else if (e == 'r') cp = '\r';
        else if (e == 'f') cp = '\f';
        else if (e == 'v') cp = '\v';
        else if (e == 'a') cp = '\a';
        else cp = static_cast<unsigned char>(e);
        return true;
    }
    void add_predef(std::vector<std::pair<char32_t, char32_t>>& ranges, char kind) {
        if (kind == 'd' || kind == 'D') ranges.push_back({U'0', U'9'});
        else if (kind == 'w' || kind == 'W') {
            ranges.push_back({U'0', U'9'});
            ranges.push_back({U'A', U'Z'});
            ranges.push_back({U'a', U'z'});
            ranges.push_back({U'_', U'_'});
        } else {
            ranges.push_back({U' ', U' '});
            ranges.push_back({U'\t', U'\t'});
            ranges.push_back({U'\n', U'\n'});
            ranges.push_back({U'\r', U'\r'});
            ranges.push_back({U'\f', U'\f'});
            ranges.push_back({U'\v', U'\v'});
        }
    }
    bool parse_atom(std::unique_ptr<Node>& out) {
        if (i >= pat.size()) return fail("bad pattern at position " + std::to_string(i));
        const char c = pat[i];
        if (c == '*' || c == '+' || c == '?' || c == '{') return fail("nothing to repeat at position " + std::to_string(i));
        if (c == ')') return fail("bad pattern at position " + std::to_string(i));
        if (c == '(') {
            const std::size_t at = i;
            ++i;
            if (i < pat.size() && pat[i] == '?') {
                if (i + 1 < pat.size() && pat[i + 1] == ':') i += 2;
                else return fail("unsupported (? group at position " + std::to_string(at));
            }
            if (!parse_alt(out)) return false;
            if (i >= pat.size() || pat[i] != ')')
                return fail("missing ), unterminated subpattern at position " + std::to_string(at));
            ++i;
            return true;
        }
        out = std::make_unique<Node>();
        if (c == '^') { out->k = Node::Bol; ++i; return true; }
        if (c == '$') { out->k = Node::Eol; ++i; return true; }
        if (c == '.') { out->k = Node::Any; ++i; return true; }
        if (c == '[') return parse_class(out);
        if (c == '\\') {
            char32_t cp = 0;
            bool special = false;
            char kind = 0;
            if (!parse_escape_cp(cp, special, kind)) return false;
            if (!special) {
                out->k = Node::Lit;
                out->lit = cp;
                return true;
            }
            if (kind == 'b' || kind == 'B') {
                out->k = Node::Bound;
                out->yes = kind == 'b';
                return true;
            }
            out->k = Node::Cls;
            out->neg = kind == 'D' || kind == 'W' || kind == 'S';
            add_predef(out->ranges, kind);
            return true;
        }
        out->k = Node::Lit;
        const std::size_t save = i;
        char32_t cp = 0;
        if (!next_cp(pat, i, cp)) return fail("bad pattern at position " + std::to_string(save));
        out->lit = cp;
        return true;
    }
    bool parse_class(std::unique_ptr<Node>& out) {
        const std::size_t at = i++;
        out->k = Node::Cls;
        if (i < pat.size() && pat[i] == '^') { out->neg = true; ++i; }
        if (i >= pat.size()) return fail("unterminated character set at position " + std::to_string(at));
        bool any = false;
        while (i < pat.size() && pat[i] != ']') {
            char32_t a = 0;
            if (pat[i] == '\\') {
                char32_t cp = 0;
                bool special = false;
                char kind = 0;
                if (!parse_escape_cp(cp, special, kind)) return false;
                if (special && (kind == 'b' || kind == 'B')) {
                    a = 0x08;
                } else if (special && (kind == 'D' || kind == 'W' || kind == 'S')) {
                    return fail("unsupported class escape at position " + std::to_string(at));
                } else if (special) {
                    add_predef(out->ranges, kind);
                    any = true;
                    continue;
                } else a = cp;
            } else {
                const std::size_t save = i;
                if (!next_cp(pat, i, a)) return fail("unterminated character set at position " + std::to_string(save));
            }
            if (i < pat.size() && pat[i] == '-' && i + 1 < pat.size() && pat[i + 1] != ']' &&
                !(a == '-' && out->ranges.empty())) {
                ++i;
                char32_t b = 0;
                if (pat[i] == '\\') {
                    char32_t cp = 0;
                    bool special = false;
                    char kind = 0;
                    if (!parse_escape_cp(cp, special, kind)) return false;
                    if (special) return fail("unsupported class escape at position " + std::to_string(at));
                    b = cp;
                } else {
                    const std::size_t save = i;
                    if (!next_cp(pat, i, b)) return fail("unterminated character set at position " + std::to_string(save));
                }
                if (b < a) std::swap(a, b);
                out->ranges.push_back({a, b});
            } else {
                out->ranges.push_back({a, a});
            }
            any = true;
        }
        if (i >= pat.size() || pat[i] != ']') return fail("unterminated character set at position " + std::to_string(at));
        ++i;
        if (!any) return fail("unterminated character set at position " + std::to_string(at));
        return true;
    }
};

bool compile_pat(const std::string& pat, Prog& prog) {
    Parser p;
    p.pat = pat;
    std::unique_ptr<Node> n;
    if (!p.parse(n)) {
        prog.error = p.error.empty() ? "bad pattern" : p.error;
        return false;
    }
    auto dot = std::make_unique<Node>();
    dot->k = Node::Any;
    auto star = std::make_unique<Node>();
    star->k = Node::Rep;
    star->rmin = 0;
    star->rmax = -1;
    star->a = std::move(dot);
    auto rooted = std::make_unique<Node>();
    rooted->k = Node::Cat;
    rooted->a = std::move(star);
    rooted->b = std::move(n);
    prog.states.clear();
    Frag f = compile_node(rooted.get(), prog.states);
    State m;
    m.op = State::Match;
    const int match = add_state(prog.states, m);
    if (f.start < 0) prog.start = match;
    else {
        patch_to(prog.states, f.outs, match);
        prog.start = f.start;
    }
    return true;
}

bool is_word(char32_t c) {
    return (c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') || c == U'_';
}

bool at_boundary(const std::vector<char32_t>& s, std::size_t i) {
    const bool left = i > 0 && is_word(s[i - 1]);
    const bool right = i < s.size() && is_word(s[i]);
    return left != right;
}

enum class Hit { No, Yes, Budget };

Hit search_line(const Prog& prog, const std::vector<char32_t>& line, std::uint64_t& steps) {
    if (prog.states.empty()) return Hit::No;
    std::vector<int> seen(prog.states.size(), 0);
    int gen = 0;
    std::vector<int> active;
    auto bump = [&]() {
        if (++gen == 0x7fffffff) {
            std::fill(seen.begin(), seen.end(), 0);
            gen = 1;
        }
    };
    auto add = [&](int seed, std::size_t pos) {
        std::vector<int> stack;
        if (seed >= 0) stack.push_back(seed);
        while (!stack.empty()) {
            const int id = stack.back();
            stack.pop_back();
            if (id < 0 || id >= static_cast<int>(prog.states.size())) continue;
            if (seen[static_cast<std::size_t>(id)] == gen) continue;
            seen[static_cast<std::size_t>(id)] = gen;
            if (++steps > kStepBudget) return false;
            const State& n = prog.states[static_cast<std::size_t>(id)];
            switch (n.op) {
            case State::Split:
                stack.push_back(n.out);
                stack.push_back(n.out2);
                break;
            case State::Bol:
                if (pos == 0) stack.push_back(n.out);
                break;
            case State::Eol:
                if (pos == line.size()) stack.push_back(n.out);
                break;
            case State::Bound:
                if (at_boundary(line, pos) == n.yes) stack.push_back(n.out);
                break;
            case State::Match:
            case State::Char:
            case State::Any:
            case State::Cls:
                active.push_back(id);
                break;
            }
        }
        return true;
    };
    auto close = [&](const std::vector<int>& seeds, std::size_t pos) {
        active.clear();
        bump();
        for (int s : seeds)
            if (!add(s, pos)) return false;
        return steps <= kStepBudget;
    };
    auto matched = [&]() {
        for (int id : active)
            if (prog.states[static_cast<std::size_t>(id)].op == State::Match) return true;
        return false;
    };
    if (!close({prog.start}, 0)) return Hit::Budget;
    if (matched()) return Hit::Yes;
    for (std::size_t pos = 0; pos < line.size(); ++pos) {
        std::vector<int> nxt;
        const char32_t ch = line[pos];
        for (int id : active) {
            if (++steps > kStepBudget) return Hit::Budget;
            const State& n = prog.states[static_cast<std::size_t>(id)];
            bool ok = false;
            if (n.op == State::Any) ok = true;
            else if (n.op == State::Char) ok = n.c == ch;
            else if (n.op == State::Cls) ok = in_ranges(n.ranges, n.neg, ch);
            if (ok && n.out >= 0) nxt.push_back(n.out);
        }
        if (!close(nxt, pos + 1)) return Hit::Budget;
        if (matched()) return Hit::Yes;
    }
    return Hit::No;
}

std::string budget_text() {
    return "grep stopped after " + std::to_string(kStepBudget) + " steps; narrow the pattern or the path.";
}

std::optional<fs::path> real_of(const fs::path& path) {
    std::error_code ec;
    fs::path c = fs::canonical(path, ec);
    if (ec) return std::nullopt;
    return c;
}

bool is_fifo_path(const fs::path& path) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (!ec && fs::is_fifo(st)) return true;
    const fs::file_status followed = fs::status(path, ec);
    return !ec && fs::is_fifo(followed);
}

std::string read_file(const fs::path& path, std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot open";
        return {};
    }
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) err = "cannot read";
    return data;
}

bool binary_head(const std::string& data) {
    const std::size_t n = std::min(data.size(), kSniff);
    const auto at = data.find('\0');
    return at != std::string::npos && at < n;
}

std::vector<std::string> split_lines(const std::string& data) {
    std::string text;
    std::size_t i = 0;
    char32_t cp = 0;
    while (i < data.size()) {
        std::size_t before = i;
        next_cp(data, i, cp);
        if (cp == 0xFFFD && i == before + 1) text += "\xEF\xBF\xBD";
        else text.append(data, before, i - before);
    }
    std::vector<std::string> parts;
    std::string piece;
    for (char ch : text) {
        if (ch == '\n') { parts.push_back(piece); piece.clear(); }
        else piece.push_back(ch);
    }
    parts.push_back(piece);
    if (!parts.empty() && parts.back().empty()) parts.pop_back();
    for (auto& line : parts) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
    }
    return parts;
}

bool under_root(const fs::path& root, const fs::path& real, std::string& rel) {
    if (real == root) {
        rel.clear();
        return true;
    }
    const fs::path relative = real.lexically_relative(root);
    if (relative.empty()) return false;
    for (const fs::path& part : relative) {
        if (part == "..") return false;
    }
    rel = relative.generic_string();
    return true;
}

bool resolve(const fs::path& root, const std::string& path, fs::path& real, std::string& rel, std::string& err) {
    if (!path.empty() && (path[0] == '/' || path[0] == '\\')) {
        err = "Refused: \"" + path + "\" is an absolute path; give a path relative to the repository root.";
        return false;
    }
    std::string seg;
    for (std::size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/' || path[i] == '\\') {
            if (seg == "..") {
                err = "Refused: \"" + path + "\" holds \"..\"; give a path inside the source, relative to the repository root.";
                return false;
            }
            seg.clear();
        } else seg.push_back(path[i]);
    }
    const fs::path joined = path.empty() ? root : root / path;
    auto got = real_of(joined);
    if (!got) {
        err = "\"" + path + "\" is not in the source; list its directory to see what is.";
        return false;
    }
    real = *got;
    if (!under_root(root, real, rel)) {
        err = "Refused: \"" + path + "\" leads outside the source.";
        return false;
    }
    return true;
}

std::string about_text(const fs::path& root, const std::string& build, const std::string& version, std::string& err) {
    const fs::path facts_path = root / "NEXUS-SOURCE";
    std::error_code ec;
    if (!fs::is_regular_file(facts_path, ec)) {
        err = "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.";
        return {};
    }
    std::string io;
    std::string data = read_file(facts_path, io);
    if (!io.empty() && data.empty()) {
        err = "The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.";
        return {};
    }
    std::map<std::string, std::string> told;
    std::string line;
    for (std::size_t i = 0; i <= data.size(); ++i) {
        if (i == data.size() || data[i] == '\n') {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            std::size_t b = 0;
            while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
            line = line.substr(b);
            auto sp = line.find(' ');
            std::string key = sp == std::string::npos ? line : line.substr(0, sp);
            std::string value = sp == std::string::npos ? "" : line.substr(sp + 1);
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(value.begin());
            if ((key == "commit" || key == "changes" || key == "version" || key == "files") && !told.count(key))
                told[key] = value;
            line.clear();
        } else line.push_back(data[i]);
    }
    auto pick = [&](const char* k) {
        auto it = told.find(k);
        return it == told.end() || it->second.empty() ? std::string("unknown") : it->second;
    };
    const std::string ver = !version.empty() ? version : pick("version");
    return "build: " + (build.empty() ? "unknown" : build) + "\nversion: " + ver + "\ncommit: " + pick("commit") +
           "\nchanges: " + pick("changes") + "\nfiles: " + pick("files") + "\nStart at " + kStart;
}

bool byte_less(const std::string& a, const std::string& b) {
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]), cb = static_cast<unsigned char>(b[i]);
        if (ca != cb) return ca < cb;
    }
    return a.size() < b.size();
}

void list_names(const fs::path& real, std::vector<std::string>& names) {
    std::error_code ec;
    for (fs::directory_iterator it(real, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (ec) break;
        names.push_back(it->path().filename().string());
    }
    std::sort(names.begin(), names.end(), byte_less);
}

bool is_dir_nofollow(const fs::path& path) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    return !ec && fs::is_directory(st);
}

std::string do_list(const fs::path& real, const std::string& rel, std::string& err) {
    if (is_fifo_path(real)) {
        err = "\"" + rel + "\" is a fifo; it is not read.";
        return {};
    }
    if (!is_dir_nofollow(real)) {
        err = "\"" + rel + "\" is a file; read it with action read.";
        return {};
    }
    std::vector<std::string> names;
    list_names(real, names);
    if (names.empty()) return "(empty directory)";
    std::string out;
    std::size_t size = 0;
    for (const auto& name : names) {
        const bool dir = is_dir_nofollow(real / name);
        const std::string shown = name + (dir ? "/" : "");
        size += shown.size() + 1;
        if (size > kOutputMax) {
            if (!out.empty()) out.push_back('\n');
            out += "(cut at 1 MiB; list a directory below this one)";
            break;
        }
        if (!out.empty()) out.push_back('\n');
        out += shown;
    }
    return out;
}

std::string do_read(const fs::path& real, const std::string& rel, const std::string& path, int offset, int limit,
                    std::string& err) {
    if (path.empty()) {
        err = "read needs a path to a file, relative to the repository root.";
        return {};
    }
    if (limit > static_cast<int>(kReadMax)) {
        err = "limit is at most 2000 lines.";
        return {};
    }
    if (is_fifo_path(real)) {
        err = "\"" + rel + "\" is a fifo; it is not read.";
        return {};
    }
    if (is_dir_nofollow(real)) {
        err = "\"" + rel + "\" is a directory; list it with action list.";
        return {};
    }
    std::error_code ec;
    if (!fs::is_regular_file(real, ec)) {
        err = "\"" + rel + "\" is not a regular file.";
        return {};
    }
    std::string io;
    std::string data = read_file(real, io);
    if (!io.empty()) {
        err = "The source could not be read: " + io + ".";
        return {};
    }
    if (binary_head(data)) {
        err = "\"" + rel + "\" is binary; only text files are read.";
        return {};
    }
    auto lines = split_lines(data);
    if (lines.empty()) return "(empty file)";
    if (offset > static_cast<int>(lines.size())) {
        err = "\"" + rel + "\" has " + std::to_string(lines.size()) + " lines; offset " + std::to_string(offset) +
              " is past its end.";
        return {};
    }
    std::string out;
    std::size_t size = 0;
    int last = offset - 1;
    const int end = std::min(offset + limit - 1, static_cast<int>(lines.size()));
    for (int n = offset; n <= end; ++n) {
        char rowbuf[32];
        std::snprintf(rowbuf, sizeof rowbuf, "%6d\t", n);
        std::string row = std::string(rowbuf) + lines[static_cast<std::size_t>(n - 1)];
        size += row.size() + 1;
        if (size > kOutputMax - 100) break;
        if (!out.empty()) out.push_back('\n');
        out += row;
        last = n;
    }
    if (out.empty()) {
        err = "Line " + std::to_string(offset) + " of \"" + rel + "\" is longer than 1 MiB; grep for what you need in it.";
        return {};
    }
    if (last < static_cast<int>(lines.size())) {
        out += "\n(lines " + std::to_string(offset) + "-" + std::to_string(last) + " of " + std::to_string(lines.size()) +
               "; read on with offset " + std::to_string(last + 1) + ")";
    }
    return out;
}

void walk_files(const fs::path& real, const std::string& rel, std::vector<std::pair<std::string, std::string>>& out) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(real, ec);
    if (ec || fs::is_symlink(st) || fs::is_fifo(st)) return;
    if (fs::is_directory(st)) {
        std::vector<std::string> names;
        list_names(real, names);
        for (const auto& name : names) {
            const fs::path child = real / name;
            const fs::file_status cst = fs::symlink_status(child, ec);
            if (ec) { ec.clear(); continue; }
            if (fs::is_symlink(cst) || fs::is_fifo(cst)) continue;
            const std::string child_rel = rel.empty() ? name : rel + "/" + name;
            if (fs::is_directory(cst)) walk_files(child, child_rel, out);
            else if (fs::is_regular_file(cst)) out.emplace_back(child.string(), child_rel);
        }
        return;
    }
    if (fs::is_regular_file(st)) out.emplace_back(real.string(), rel);
}

std::string do_grep(const Prog& prog, const fs::path& real, const std::string& rel, std::string& err) {
    if (is_fifo_path(real)) {
        err = "\"" + rel + "\" is a fifo; it is not read.";
        return {};
    }
    std::vector<std::pair<std::string, std::string>> files;
    walk_files(real, rel, files);
    std::vector<std::string> out;
    int skipped = 0;
    bool more = false;
    std::uint64_t steps = 0;
    for (const auto& file : files) {
        std::error_code ec;
        const fs::path fp(file.first);
        if (is_fifo_path(fp) || !fs::is_regular_file(fp, ec)) { ++skipped; continue; }
        const auto sz = fs::file_size(fp, ec);
        if (ec || sz > kGrepFileMax) { ++skipped; continue; }
        std::string io;
        std::string data = read_file(fp, io);
        if (!io.empty()) { ++skipped; continue; }
        if (binary_head(data)) { ++skipped; continue; }
        auto lines = split_lines(data);
        for (std::size_t n = 0; n < lines.size(); ++n) {
            Hit h = search_line(prog, decode(lines[n]), steps);
            if (h == Hit::Budget) {
                err = budget_text();
                return {};
            }
            if (h == Hit::Yes) {
                if (static_cast<int>(out.size()) == kGrepMatches) { more = true; break; }
                out.push_back(file.second + ":" + std::to_string(n + 1) + ": " + show_line(decode(lines[n])));
            }
        }
        if (more) {
            out.push_back("(stopped at 200 matches; narrow the pattern or the path)");
            break;
        }
    }
    if (out.empty()) out.push_back("No matches.");
    if (skipped) {
        out.push_back(std::string("(") + std::to_string(skipped) + (skipped == 1 ? " file" : " files") +
                      " skipped: over 4 MiB, or binary)");
    }
    std::string text;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) text.push_back('\n');
        text += out[i];
    }
    return text;
}

bool whole_number(const JsonValue* v, int& out) {
    if (v == nullptr) return false;
    if (!v->is_int() || v->int_val < 1 || v->int_val > 1000000000) return false;
    out = static_cast<int>(v->int_val);
    return true;
}

}  // namespace

BrokerInfraResult PortedTools::source_call(const JsonValue& args) const {
    if (source_dir_.empty()) return err_text("This server has no source folder for the build that is running you.");
    if (!args.is_object()) return err_text("Supply an action: about, list, read or grep.");
    auto root = real_of(fs::path(source_dir_));
    if (!root)
        return err_text("The source folder of the build serving you is gone; the server may have moved on to another build.");
    const JsonValue* action_v = args.find("action");
    const std::string action = action_v == nullptr ? "" : word_of(*action_v);
    std::string path;
    if (const JsonValue* pth = args.find("path")) {
        if (pth->is_string()) path = pth->string_val;
        else if (pth->is_null() || (pth->is_int() && pth->int_val == 0)) path.clear();
        else return err_text("path is text, relative to the repository root.");
    }
    std::string err;
    if (action == "about") {
        std::string text = about_text(*root, source_build_, source_version_, err);
        return err.empty() ? ok_text(std::move(text)) : err_text(err);
    }
    if (action == "list" || action == "read" || action == "grep") {
        if (action == "grep") {
            const JsonValue* pat = args.find("pattern");
            std::string pattern;
            if (pat == nullptr || pat->is_null()) pattern.clear();
            else if (!pat->is_string()) return err_text("grep needs a pattern (a regular expression).");
            else pattern = pat->string_val;
            if (pattern.empty()) return err_text("grep needs a pattern (a regular expression).");
            Prog prog;
            if (!compile_pat(pattern, prog))
                return err_text("The pattern is not a regular expression: " + prog.error);
            fs::path real;
            std::string rel;
            if (!resolve(*root, path, real, rel, err)) return err_text(err);
            std::string text = do_grep(prog, real, rel, err);
            return err.empty() ? ok_text(std::move(text)) : err_text(err);
        }
        fs::path real;
        std::string rel;
        if (!resolve(*root, path, real, rel, err)) return err_text(err);
        if (action == "list") {
            std::string text = do_list(real, rel, err);
            return err.empty() ? ok_text(std::move(text)) : err_text(err);
        }
        int offset = 1, limit = static_cast<int>(kReadDefault);
        if (const JsonValue* o = args.find("offset")) {
            if (!whole_number(o, offset)) return err_text("offset and limit are whole numbers from 1.");
        }
        if (const JsonValue* l = args.find("limit")) {
            if (!whole_number(l, limit)) return err_text("offset and limit are whole numbers from 1.");
        }
        std::string text = do_read(real, rel, path, offset, limit, err);
        return err.empty() ? ok_text(std::move(text)) : err_text(err);
    }
    return err_text("Unknown action \"" + action + "\": use about, list, read or grep.");
}

}  // namespace nexus::app::broker
