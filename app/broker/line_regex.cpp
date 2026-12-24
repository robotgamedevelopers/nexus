#include "app/broker/line_regex.h"

#include <algorithm>
#include <iterator>

namespace nexus::app::broker {
namespace {

constexpr std::size_t kMaxPatternBytes = 4096;  // tools.json: nexus_source pattern maxLength
constexpr std::size_t kMaxStates = 20000;       // what {m,n} may expand to
constexpr std::size_t kMaxParts = 200000;       // and the parts of it built, states or not (an empty group has none)
constexpr int kMaxGroups = 100;                 // groups inside one another
constexpr int kMaxCount = 1000;                 // m and n of {m,n}
constexpr std::uint64_t kStepsBetweenStops = 4096;

using Ranges = LineRegex::Ranges;

bool next_code_point(std::string_view s, std::size_t& i, char32_t& cp) {
    if (i >= s.size()) return false;
    const auto lead = static_cast<unsigned char>(s[i]);
    const std::size_t len = lead < 0x80 ? 1 : lead < 0xC2 ? 0 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : lead < 0xF5 ? 4 : 0;
    char32_t v = len <= 1 ? lead : static_cast<char32_t>(lead & (0x7F >> len));
    bool good = len != 0 && i + len <= s.size();
    for (std::size_t n = 1; good && n < len; ++n) {
        const auto c = static_cast<unsigned char>(s[i + n]);
        good = (c & 0xC0) == 0x80;
        v = (v << 6) | (c & 0x3F);
    }
    if (good && ((len == 3 && v < 0x800) || (len == 4 && v < 0x10000) || v > 0x10FFFF || (v >= 0xD800 && v < 0xE000))) {
        good = false;
    }
    cp = good ? v : U'\uFFFD';
    i += good ? len : 1;
    return true;
}

// The pattern as a tree. A sequence and a choice hold their parts side by side, so depth grows with groups only.
struct Node {
    enum Kind { Leaf, Seq, Alt, Repeat } kind = Seq;
    LineRegex::State leaf;
    int least = 0, most = -1;  // Repeat: most -1 is no limit
    std::vector<Node> parts;
};

void add_class(Ranges& out, char kind) {
    Ranges add;
    if (kind == 'd') add = {{U'0', U'9'}};
    else if (kind == 'w') add = {{U'0', U'9'}, {U'A', U'Z'}, {U'a', U'z'}, {U'_', U'_'}};
    else add = {{U'\t', U'\r'}, {U' ', U' '}};
    out.insert(out.end(), add.begin(), add.end());
}

// In order, with what touches or overlaps joined: a class holds each character once, however often it names it.
void join_ranges(Ranges& r) {
    std::sort(r.begin(), r.end());
    std::size_t kept = 0;
    for (std::size_t i = 1; i < r.size(); ++i) {
        if (r[i].first <= r[kept].second + 1) r[kept].second = std::max(r[kept].second, r[i].second);
        else r[++kept] = r[i];
    }
    if (!r.empty()) r.resize(kept + 1);
    r.shrink_to_fit();
}

bool in_ranges(const Ranges& r, char32_t c) {
    const auto after = std::upper_bound(r.begin(), r.end(), c, [](char32_t v, const auto& x) { return v < x.first; });
    return after != r.begin() && c <= std::prev(after)->second;
}

char32_t folded(char32_t c) { return c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c; }

struct Parser {
    std::string_view pat;
    std::vector<Ranges>& classes;
    std::size_t i = 0;
    int depth = 0;
    std::string why;

    bool fail(const std::string& what, std::size_t at) {
        why = what + " at position " + std::to_string(at);
        return false;
    }
    bool peek(char c) const { return i < pat.size() && pat[i] == c; }
    void keep(LineRegex::State& leaf, Ranges ranges) {
        join_ranges(ranges);
        leaf.set = static_cast<std::uint32_t>(classes.size());
        classes.push_back(std::move(ranges));
    }

    bool choice(Node& out) {
        out.kind = Node::Alt;
        for (;;) {
            Node seq;
            while (i < pat.size() && pat[i] != '|' && pat[i] != ')') {
                if (!repeated(seq.parts)) return false;
            }
            out.parts.push_back(std::move(seq));
            if (!peek('|')) return true;
            ++i;
        }
    }

    // {m}, {m,}, {,n} or {m,n}; anything else after a '{' leaves it a literal, as Python reads it.
    bool counts(int& least, int& most) {
        std::size_t at = i + 1;
        const auto number = [&](int& n) {
            const std::size_t from = at;
            long value = 0;
            while (at < pat.size() && pat[at] >= '0' && pat[at] <= '9') value = std::min(100000L, value * 10 + (pat[at++] - '0'));
            n = static_cast<int>(value);
            return at != from;
        };
        const bool low = number(least);
        most = least;
        if (at < pat.size() && pat[at] == ',') {
            ++at;
            if (!number(most)) most = -1;
            else if (!low) least = 0;
            if (!low && most == -1) return false;
        } else if (!low) {
            return false;
        }
        if (at >= pat.size() || pat[at] != '}') return false;
        i = at + 1;
        return true;
    }

    bool repeated(std::vector<Node>& into) {
        const std::size_t from = i;
        Node atom;
        if (!one(atom)) return false;
        bool once = false;
        for (;;) {
            int least = 0, most = -1;
            const std::size_t at = i;
            if (peek('*')) ++i;
            else if (peek('+')) { least = 1; ++i; }
            else if (peek('?')) { most = 1; ++i; }
            else if (!peek('{') || !counts(least, most)) break;
            if (once) return fail("multiple repeat", at);
            if (least > kMaxCount || most > kMaxCount) return fail("a repeat count over 1000", at);
            if (most >= 0 && most < least) return fail("min repeat greater than max repeat", at);
            once = true;
            if (peek('?')) ++i;  // lazy: the same lines match
            Node rep;
            rep.kind = Node::Repeat;
            rep.least = least;
            rep.most = most;
            rep.parts.push_back(std::move(atom));
            atom = std::move(rep);
        }
        if (i == from) return fail("bad pattern", from);
        into.push_back(std::move(atom));
        return true;
    }

    // After a backslash: a class letter (kind), or the code point it stands for (kind 0).
    bool escape(char& kind, char32_t& cp) {
        const std::size_t at = i++;
        kind = 0;
        if (i >= pat.size()) return fail("bad escape (end of pattern)", at);
        const char e = pat[i];
        if (std::string_view("dDwWsSbBAZ").find(e) != std::string_view::npos) {
            kind = e;
            ++i;
            return true;
        }
        const std::string_view from = "ntrfva", to = "\n\t\r\f\v\a";
        if (const auto n = from.find(e); n != std::string_view::npos) {
            cp = static_cast<unsigned char>(to[n]);
            ++i;
            return true;
        }
        if (e == 'x' || e == 'u') {
            const std::size_t digits = e == 'x' ? 2 : 4;
            cp = 0;
            for (std::size_t n = 1; n <= digits; ++n) {
                const char h = i + n < pat.size() ? pat[i + n] : ' ';
                const int v = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10
                              : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                if (v < 0) return fail(std::string("incomplete escape \\") + e, at);
                cp = cp * 16 + static_cast<char32_t>(v);
            }
            i += digits + 1;
            return true;
        }
        if ((e >= '0' && e <= '9') || (e >= 'A' && e <= 'Z') || (e >= 'a' && e <= 'z')) {
            return fail(std::string("unsupported escape \\") + e, at);
        }
        return next_code_point(pat, i, cp);
    }

    bool one(Node& out) {
        const std::size_t at = i;
        const char c = pat[i];
        if (c == '*' || c == '+' || c == '?') return fail("nothing to repeat", at);
        if (c == '(') {
            if (++depth > kMaxGroups) return fail("groups nested over 100 deep", at);
            ++i;
            if (peek('?')) {
                if (i + 1 >= pat.size() || pat[i + 1] != ':') return fail("unsupported (? group", at);
                i += 2;
            }
            if (!choice(out)) return false;
            if (!peek(')')) return fail("missing ), unterminated subpattern", at);
            ++i;
            --depth;
            return true;
        }
        out.kind = Node::Leaf;
        LineRegex::State& leaf = out.leaf;
        if (c == '[') return bracket(leaf);
        if (c == '\\') {
            char kind = 0;
            if (!escape(kind, leaf.c)) return false;
            leaf.op = LineRegex::State::Char;
            if (kind == 0) return true;
            if (kind == 'A') leaf.op = LineRegex::State::Begin;
            else if (kind == 'Z') leaf.op = LineRegex::State::End;
            else if (kind == 'b' || kind == 'B') {
                leaf.op = LineRegex::State::Bound;
                leaf.negated = kind == 'B';
            } else {
                leaf.op = LineRegex::State::Class;
                leaf.negated = kind < 'a';
                Ranges ranges;
                add_class(ranges, static_cast<char>(kind | 0x20));
                keep(leaf, std::move(ranges));
            }
            return true;
        }
        leaf.op = c == '^' ? LineRegex::State::Begin
                  : c == '$' ? LineRegex::State::End
                  : c == '.' ? LineRegex::State::Any
                             : LineRegex::State::Char;
        return next_code_point(pat, i, leaf.c);
    }

    // One member of a class: a code point, or a class letter already added to the ranges (single false).
    bool member(Ranges& ranges, char32_t& cp, bool& single, std::size_t at) {
        single = true;
        if (pat[i] != '\\') return next_code_point(pat, i, cp);
        char kind = 0;
        if (!escape(kind, cp)) return false;
        if (kind == 0) return true;
        if (kind == 'b') {
            cp = U'\b';
            return true;
        }
        if (kind != 'd' && kind != 'w' && kind != 's') return fail("unsupported escape in a character set", at);
        add_class(ranges, kind);
        single = false;
        return true;
    }

    bool bracket(LineRegex::State& leaf) {
        const std::size_t at = i++;
        leaf.op = LineRegex::State::Class;
        Ranges ranges;
        if (peek('^')) {
            leaf.negated = true;
            ++i;
        }
        for (bool first = true; i < pat.size() && (first || pat[i] != ']'); first = false) {
            char32_t low = 0, high = 0;
            bool single = false;
            if (!member(ranges, low, single, at)) return false;
            if (!single) continue;
            high = low;
            if (peek('-') && i + 1 < pat.size() && pat[i + 1] != ']') {
                ++i;
                if (!member(ranges, high, single, at)) return false;
                if (!single || high < low) return fail("bad character range", at);
            }
            ranges.emplace_back(low, high);
        }
        if (!peek(']')) return fail("unterminated character set", at);
        ++i;
        keep(leaf, std::move(ranges));
        return true;
    }
};

// Built from the end back: each part is given the state that follows it, and answers the state it starts at.
struct Builder {
    std::vector<LineRegex::State>& states;
    std::size_t parts = 0;
    bool full = false;

    int add(LineRegex::State s) {
        if (states.size() >= kMaxStates) {
            full = true;
            return 0;
        }
        states.push_back(std::move(s));
        return static_cast<int>(states.size()) - 1;
    }
    int split(int a, int b) {
        LineRegex::State s;
        s.op = LineRegex::State::Split;
        s.next = a;
        s.other = b;
        return add(std::move(s));
    }
    int build(const Node& n, int next) {
        if (full || ++parts > kMaxParts) {
            full = true;
            return 0;
        }
        if (n.kind == Node::Leaf) {
            LineRegex::State s = n.leaf;
            s.next = next;
            return add(std::move(s));
        }
        if (n.kind == Node::Seq) {
            for (auto it = n.parts.rbegin(); it != n.parts.rend(); ++it) next = build(*it, next);
            return next;
        }
        if (n.kind == Node::Alt) {
            int start = build(n.parts.back(), next);
            for (std::size_t k = n.parts.size() - 1; k > 0; --k) start = split(build(n.parts[k - 1], next), start);
            return start;
        }
        const Node& body = n.parts.front();
        if (n.most < 0) {
            const int loop = split(-1, next);
            const int start = build(body, loop);
            if (full) return 0;
            states[static_cast<std::size_t>(loop)].next = start;
            next = loop;
        } else {
            const int after = next;
            for (int k = n.least; k < n.most && !full; ++k) next = split(build(body, next), after);
        }
        for (int k = 0; k < n.least && !full; ++k) next = build(body, next);
        return next;
    }
};

void append_utf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
        return;
    }
    const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    out.push_back(static_cast<char>((0xFF00 >> (more + 1)) | (c >> (6 * more))));
    for (int k = more - 1; k >= 0; --k) out.push_back(static_cast<char>(0x80 | ((c >> (6 * k)) & 0x3F)));
}

// The longest run of literals every match holds: read along sequences (a lone choice is its sequence), broken by all
// else. U+FFFD also stands for a bad byte, so it breaks a run too.
void literal_runs(const Node& n, std::string& run, std::string& best) {
    if (n.kind == Node::Seq || (n.kind == Node::Alt && n.parts.size() == 1)) {
        for (const Node& part : n.parts) literal_runs(part, run, best);
    } else if (n.kind == Node::Leaf && n.leaf.op == LineRegex::State::Char && n.leaf.c != U'\uFFFD') {
        append_utf8(run, n.leaf.c);
    } else {
        run.clear();
    }
    if (run.size() > best.size()) best = run;
}

bool word(char32_t c) {
    return (c >= U'0' && c <= U'9') || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z') || c == U'_';
}

}  // namespace

std::vector<char32_t> utf8_code_points(std::string_view text) {
    std::vector<char32_t> out;
    out.reserve(text.size());
    std::size_t i = 0;
    char32_t cp = 0;
    while (next_code_point(text, i, cp)) out.push_back(cp);
    return out;
}

std::string utf8_text(const std::vector<char32_t>& code_points, std::size_t count) {
    std::string out;
    for (std::size_t i = 0; i < count && i < code_points.size(); ++i) append_utf8(out, code_points[i]);
    return out;
}

bool LineRegex::compile(std::string_view pattern, std::string& why) {
    states_.clear();
    classes_.clear();
    required_.clear();
    fold_ = pattern.substr(0, 4) == "(?i)";
    if (pattern.size() > kMaxPatternBytes) {
        why = "it is over 4096 bytes";
        return false;
    }
    Parser parser{pattern, classes_, fold_ ? std::size_t{4} : std::size_t{0}, 0, {}};
    Node tree;
    if (!parser.choice(tree) || (parser.i != pattern.size() && !parser.fail("unbalanced parenthesis", parser.i))) {
        why = parser.why;
        return false;
    }
    Builder builder{states_, 0, false};
    start_ = builder.build(tree, builder.add(State{}));
    if (builder.full) {
        why = "its repeats are too large";
        return false;
    }
    std::string run;
    if (!fold_) literal_runs(tree, run, required_);
    return true;
}

std::size_t LineRegex::bytes() const {
    std::size_t n = states_.capacity() * sizeof(State) + classes_.capacity() * sizeof(Ranges);
    for (const Ranges& r : classes_) n += r.capacity() * sizeof(Ranges::value_type);
    return n;
}

LineRegex::Hit LineRegex::search(std::string_view text, std::uint64_t& steps, std::uint64_t budget,
                                 const std::atomic<bool>& stop) const {
    if (stop.load(std::memory_order_relaxed)) return Hit::Stopped;
    const std::vector<char32_t> line = utf8_code_points(text);
    steps += states_.size();  // what the next line costs
    std::vector<std::size_t> seen(states_.size(), 0);  // the position + 1 a state was last reached at
    std::vector<int> now, next, stack;
    std::uint64_t look = steps + kStepsBetweenStops;  // when `stop` is read again
    for (std::size_t at = 0;; ++at) {
        // What the last character led to, and a match starting here.
        next.push_back(start_);
        now.clear();
        for (const int from : next) {
            stack.push_back(from);
            while (!stack.empty()) {
                const auto id = static_cast<std::size_t>(stack.back());
                stack.pop_back();
                if (seen[id] == at + 1) continue;
                seen[id] = at + 1;
                if (++steps > budget) return Hit::Budget;
                const State& s = states_[id];
                if (s.op == State::Match) return Hit::Yes;
                if (s.op == State::Split) {
                    stack.push_back(s.other);
                    stack.push_back(s.next);
                } else if (s.op == State::Begin || s.op == State::End || s.op == State::Bound) {
                    const bool edge = (at > 0 && word(line[at - 1])) != (at < line.size() && word(line[at]));
                    if (s.op == State::Begin ? at == 0 : s.op == State::End ? at == line.size() : edge != s.negated) {
                        stack.push_back(s.next);
                    }
                } else {
                    now.push_back(static_cast<int>(id));
                }
            }
        }
        if (at == line.size()) return Hit::No;
        if (steps >= look) {
            if (stop.load(std::memory_order_relaxed)) return Hit::Stopped;
            look = steps + kStepsBetweenStops;
        }
        next.clear();
        const char32_t c = line[at], low = folded(c);
        const char32_t up = low >= U'a' && low <= U'z' ? low - (U'a' - U'A') : low;
        for (const int id : now) {
            const State& s = states_[static_cast<std::size_t>(id)];
            bool takes = s.op == State::Any || (s.op == State::Char && (fold_ ? folded(s.c) == low : s.c == c));
            if (s.op == State::Class) {
                const Ranges& r = classes_[s.set];
                for (std::size_t n = r.size(); n > 1; n /= 2) ++steps;  // a binary search's looks
                takes = (in_ranges(r, c) || (fold_ && (in_ranges(r, low) || in_ranges(r, up)))) != s.negated;
            }
            if (takes) next.push_back(s.next);
        }
    }
}

}  // namespace nexus::app::broker
