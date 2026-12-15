// nexus application, layer A7: nexus_source's regular expressions (source_regex.h says why and what). The parser
// below follows CPython 3.14's re/_parser.py function by function (Tokenizer, _class_escape, _escape, _parse_sub,
// _parse, _parse_flags, parse), so a pattern parses, or fails, exactly as Python's would; the compiler follows
// re/_compiler.py's _compile and _optimize_charset for what each piece matches under its flags; the matcher is a
// Thompson NFA simulation, linear in the line.
#include "app/broker/source_regex.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

namespace nexus::app::broker::source_regex {

namespace {

struct Range {
    char32_t lo, hi;
};
struct Pair {
    char32_t from, to;
};

#include "app/broker/source_regex_unicode.inc"

template <std::size_t N>
bool in_table(const Range (&table)[N], char32_t c) {
    const Range* end = table + N;
    const Range* it = std::upper_bound(table, end, c, [](char32_t v, const Range& r) { return v < r.lo; });
    return it != table && c <= (it - 1)->hi;
}

template <std::size_t N>
char32_t map_pair(const Pair (&table)[N], char32_t c) {
    const Pair* end = table + N;
    const Pair* it = std::lower_bound(table, end, c, [](const Pair& p, char32_t v) { return p.from < v; });
    return it != end && it->from == c ? it->to : c;
}

// Python's flag bits (re._constants).
constexpr int kI = 2, kL = 4, kM = 8, kS = 16, kU = 32, kX = 64, kA = 256;
constexpr int kTypeFlags = kA | kL | kU;
constexpr std::uint64_t kMaxCode = 0xFFFFFFFFull;
constexpr std::uint64_t kSaturated = UINT64_MAX;  // MAXWIDTH, as far as the width checks can tell

enum AtKind { kAtBeginning, kAtBeginningString, kAtEnd, kAtEndString, kAtBoundary, kAtNonBoundary };

bool uni_word(char32_t c) { return in_table(kWord, c); }
bool ascii_word(char32_t c) {
    return c < 128 && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_');
}
bool category_has(char cat, bool ascii, char32_t c) {
    switch (cat) {
        case 'd': return ascii ? (c >= '0' && c <= '9') : in_table(kDigit, c);
        case 'D': return !category_has('d', ascii, c);
        case 'w': return ascii ? ascii_word(c) : uni_word(c);
        case 'W': return !category_has('w', ascii, c);
        case 's': return ascii ? in_table(kAsciiSpace, c) : in_table(kSpace, c);
        case 'S': return !category_has('s', ascii, c);
        default: return false;
    }
}
char32_t uni_lower(char32_t c) { return map_pair(kLower, c); }
char32_t uni_upper(char32_t c) { return map_pair(kUpper, c); }
bool uni_cased(char32_t c) { return in_table(kCased, c); }
char32_t ascii_lower(char32_t c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
bool ascii_cased(char32_t c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

using Tok = std::u32string;  // one token: a character, or a backslash and the character after it

bool is(const Tok& t, char32_t c) { return t.size() == 1 && t[0] == c; }
bool one_of(const Tok& t, std::u32string_view set) { return t.size() == 1 && set.find(t[0]) != std::u32string_view::npos; }
bool is_digit_tok(const Tok& t) { return t.size() == 1 && t[0] >= '0' && t[0] <= '9'; }
bool is_oct_tok(const Tok& t) { return t.size() == 1 && t[0] >= '0' && t[0] <= '7'; }
bool is_hex_tok(const Tok& t) {
    return t.size() == 1 && ((t[0] >= '0' && t[0] <= '9') || (t[0] >= 'a' && t[0] <= 'f') || (t[0] >= 'A' && t[0] <= 'F'));
}
bool is_ascii_letter(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool tok_isalpha(const Tok& t) {
    if (t.empty()) return false;
    for (const char32_t c : t)
        if (!in_table(kAlpha, c)) return false;
    return true;
}

std::string hex(std::uint32_t v, int width) {
    static const char* digits = "0123456789abcdef";
    std::string out(static_cast<std::size_t>(width), '0');
    for (int i = width - 1; i >= 0; --i, v >>= 4) out[static_cast<std::size_t>(i)] = digits[v & 15];
    return out;
}

// Python's repr() of a str.
std::string py_repr(const std::u32string& s) {
    const bool sq = s.find(U'\'') != std::u32string::npos, dq = s.find(U'"') != std::u32string::npos;
    const char32_t q = sq && !dq ? U'"' : U'\'';
    std::string out(1, static_cast<char>(q));
    for (const char32_t c : s) {
        if (c == q || c == U'\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == U'\t') {
            out += "\\t";
        } else if (c == U'\n') {
            out += "\\n";
        } else if (c == U'\r') {
            out += "\\r";
        } else if (c < 0x20 || c == 0x7F) {
            out += "\\x" + hex(c, 2);
        } else if (c < 0x7F || in_table(kPrintable, c)) {
            out += encode_utf8(std::u32string(1, c));
        } else if (c <= 0xFF) {
            out += "\\x" + hex(c, 2);
        } else if (c <= 0xFFFF) {
            out += "\\u" + hex(c, 4);
        } else {
            out += "\\U" + hex(c, 8);
        }
    }
    out += static_cast<char>(q);
    return out;
}

std::string u8(const std::u32string& s) { return encode_utf8(s); }

// ---- \N{...}: unicodedata.lookup, as CPython answers it ----

const char* const kHangulL[] = {"G", "GG", "N", "D", "DD", "R", "M", "B", "BB", "S", "SS", "", "J", "JJ", "C", "K", "T",
                                "P", "H"};
const char* const kHangulV[] = {"A", "AE", "YA", "YAE", "EO", "E", "YEO", "YE", "O", "WA", "WAE", "OE", "YO", "U", "WEO",
                                "WE", "WI", "YU", "EU", "YI", "I"};
const char* const kHangulT[] = {"", "G", "GG", "GS", "N", "NJ", "NH", "D", "L", "LG", "LM", "LB", "LS", "LT", "LP", "LH",
                                "M", "B", "BS", "S", "SS", "NG", "J", "C", "K", "T", "P", "H"};

template <std::size_t N>
std::size_t find_syllable(const std::string& s, std::size_t at, const char* const (&table)[N], int& pos) {
    int best = -1;
    for (std::size_t i = 0; i < N; ++i) {
        const std::string t = table[i];
        if (static_cast<int>(t.size()) <= best) continue;
        if (s.compare(at, t.size(), t) == 0) {
            best = static_cast<int>(t.size());
            pos = static_cast<int>(i);
        }
    }
    return best < 0 ? 0 : static_cast<std::size_t>(best);
}

std::optional<char32_t> lookup_name(const std::u32string& query) {
    if (query.size() > 256) return std::nullopt;
    std::string name;
    for (const char32_t c : query) {
        if (c >= 0x80) return std::nullopt;
        name += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    const std::string hangul = "HANGUL SYLLABLE ";
    if (name.compare(0, hangul.size(), hangul) == 0) {
        int l = -1, v = -1, t = -1;
        std::size_t at = hangul.size();
        at += find_syllable(name, at, kHangulL, l);
        at += find_syllable(name, at, kHangulV, v);
        at += find_syllable(name, at, kHangulT, t);
        if (l != -1 && v != -1 && t != -1 && at == name.size())
            return static_cast<char32_t>(0xAC00 + (l * 21 + v) * 28 + t);
        return std::nullopt;
    }
    const std::string cjk = "CJK UNIFIED IDEOGRAPH-";
    if (name.compare(0, cjk.size(), cjk) == 0) {
        const std::string digits = name.substr(cjk.size());
        if (digits.size() != 4 && digits.size() != 5) return std::nullopt;
        std::uint32_t v = 0;
        for (const char d : digits) {
            v *= 16;
            if (d >= '0' && d <= '9') v += static_cast<std::uint32_t>(d - '0');
            else if (d >= 'A' && d <= 'F') v += static_cast<std::uint32_t>(d - 'A' + 10);
            else return std::nullopt;
        }
        if (!in_table(kCjkUnified, v)) return std::nullopt;
        return static_cast<char32_t>(v);
    }
    {
        std::string all;
        for (const char* piece : kAliases) all += piece;
        std::size_t at = 0;
        while (at < all.size()) {
            const std::size_t eq = all.find('=', at), end = all.find(';', at);
            if (eq == std::string::npos || end == std::string::npos) break;
            if (all.compare(at, eq - at, name) == 0 && eq - at == name.size())
                return static_cast<char32_t>(std::stoul(all.substr(eq + 1, end - eq - 1), nullptr, 16));
            at = end + 1;
        }
    }
    std::string prev;
    char32_t cp = 0;
    std::string all;
    for (const char* piece : kNames) all += piece;
    std::size_t at = 0;
    while (at < all.size()) {
        if (all[at] == '@') {
            const std::size_t end = all.find(';', at);
            cp = static_cast<char32_t>(std::stoul(all.substr(at + 1, end - at - 1), nullptr, 16));
            at = end + 1;
            continue;
        }
        std::size_t k = 0;
        while (at < all.size() && all[at] >= 'a' && all[at] <= 'z') k = k * 26 + static_cast<std::size_t>(all[at++] - 'a');
        const std::size_t end = all.find(';', at);
        prev = prev.substr(0, k) + all.substr(at, end - at);
        if (prev == name) return cp;
        ++cp;
        at = end + 1;
    }
    return std::nullopt;
}

// ---- the parse tree (re/_parser.py's SubPattern items) ----

struct SetItem {
    enum class K { Literal, Range, Category } k = K::Literal;
    char32_t a = 0, b = 0;
    char cat = 0;
    bool operator==(const SetItem& o) const { return k == o.k && a == o.a && b == o.b && cat == o.cat; }
};

struct Node;
using Seq = std::vector<Node>;

struct Node {
    enum class K { Lit, NotLit, Set, Any, At, Branch, Repeat, Group, Atomic, GroupRef, Assert, Exists, Failure };
    K k = K::Lit;
    char32_t c = 0;
    std::vector<SetItem> set;
    bool negate = false;
    int at = 0;
    std::vector<Seq> subs;  // Branch: the alternatives; Repeat, Group, Atomic, Assert: one; Exists: yes and no
    std::uint64_t min = 0, max = 0;
    int rep = 0;  // 0 greedy, 1 lazy, 2 possessive
    int add = 0, del = 0;
    std::uint64_t group = 0;  // Group: 0 for none; GroupRef and Exists: the group referred to
    int dir = 0;
    bool has_no = false;
};

struct Width {
    std::uint64_t lo = 0, hi = 0;
};
std::uint64_t sat_add(std::uint64_t a, std::uint64_t b) { return a > kSaturated - b ? kSaturated : a + b; }
std::uint64_t sat_mul(std::uint64_t a, std::uint64_t b) {
    if (a == 0 || b == 0) return 0;
    return a > kSaturated / b ? kSaturated : a * b;
}

// A Python re.error: its message, and its position when it has one.
struct PyError {
    std::string msg;
    bool has_pos = false;
    std::size_t pos = 0;
};

}  // namespace

class Compiler {
public:
    Compiler(const std::u32string& p, Regex& re) : s_(p), re_(re) {}

    bool run(std::string& why) {
        try {
            parse();
            compile_checks(top_);
            if (refusal_) throw *refusal_;
            emit_seq(top_, top_flags_);
            push({Regex::Op::Match, 0, 0, 0});
            return true;
        } catch (const PyError& e) {
            why = format(e);
            return false;
        }
    }

private:
    // ---- the tokenizer ----
    void next_token() {
        std::size_t i = index_;
        if (i >= s_.size()) {
            next_.clear();
            has_next_ = false;
            return;
        }
        Tok t(1, s_[i]);
        if (s_[i] == U'\\') {
            ++i;
            if (i >= s_.size()) throw PyError{"bad escape (end of pattern)", true, s_.size() - 1};
            t.push_back(s_[i]);
        }
        index_ = i + 1;
        next_ = t;
        has_next_ = true;
    }
    bool match(char32_t c) {
        if (has_next_ && is(next_, c)) {
            next_token();
            return true;
        }
        return false;
    }
    std::optional<Tok> get() {
        if (!has_next_) {
            next_token();
            return std::nullopt;
        }
        Tok t = next_;
        next_token();
        return t;
    }
    template <typename Pred>
    Tok getwhile(int n, Pred pred) {
        Tok out;
        for (int i = 0; i < n; ++i) {
            if (!has_next_ || !pred(next_)) break;
            out += next_;
            next_token();
        }
        return out;
    }
    std::u32string getuntil(char32_t terminator, const std::string& name) {
        std::u32string result;
        for (;;) {
            const bool had = has_next_;
            const Tok c = next_;
            next_token();
            if (!had) {
                if (result.empty()) throw error("missing " + name);
                throw error("missing " + u8(std::u32string(1, terminator)) + ", unterminated name", result.size());
            }
            if (is(c, terminator)) {
                if (result.empty()) throw error("missing " + name, 1);
                break;
            }
            result += c;
        }
        return result;
    }
    std::size_t tell() const { return index_ - (has_next_ ? next_.size() : 0); }
    void seek(std::size_t index) {
        index_ = index;
        next_token();
    }
    PyError error(const std::string& msg, std::size_t offset = 0) const { return PyError{msg, true, tell() - offset}; }

    std::string format(const PyError& e) const {
        if (!e.has_pos) return e.msg;
        std::string out = e.msg + " at position " + std::to_string(e.pos);
        if (s_.find(U'\n') != std::u32string::npos) {
            std::size_t line = 1, last_nl = std::u32string::npos;
            for (std::size_t i = 0; i < e.pos && i < s_.size(); ++i)
                if (s_[i] == U'\n') {
                    ++line;
                    last_nl = i;
                }
            const std::size_t col = last_nl == std::u32string::npos ? e.pos + 1 : e.pos - last_nl;
            out += " (line " + std::to_string(line) + ", column " + std::to_string(col) + ")";
        }
        return out;
    }

    void checkgroupname(const std::u32string& name, std::size_t offset) {
        bool ok = !name.empty() && in_table(kIdStart, name[0]);
        for (std::size_t i = 1; ok && i < name.size(); ++i) ok = in_table(kIdContinue, name[i]);
        if (!ok) throw error("bad character in group name " + py_repr(name), name.size() + offset);
    }

    // A refusal of what Python accepts but a linear-time matcher cannot do, said once the whole pattern has parsed.
    void refuse(const std::string& what, std::size_t pos) {
        if (!refusal_) refusal_ = PyError{what, true, pos};
    }

    // ---- State ----
    std::uint64_t groups() const { return groupwidths_.size(); }
    std::uint64_t opengroup(const std::u32string* name) {
        const std::uint64_t gid = groups();
        groupwidths_.emplace_back(std::nullopt);
        if (groups() > kMaxGroups) throw PyError{"too many groups", false, 0};
        if (name != nullptr) {
            const auto it = groupdict_.find(*name);
            if (it != groupdict_.end())
                throw PyError{"redefinition of group name " + py_repr(*name) + " as group " + std::to_string(gid) +
                                  "; was group " + std::to_string(it->second),
                              false, 0};
            groupdict_[*name] = gid;
        }
        return gid;
    }
    bool checkgroup(std::uint64_t gid) const { return gid < groups() && groupwidths_[gid].has_value(); }
    void checklookbehindgroup(std::uint64_t gid) {
        if (lookbehindgroups_) {
            if (!checkgroup(gid)) throw error("cannot refer to an open group");
            if (gid >= *lookbehindgroups_) throw error("cannot refer to group defined in the same lookbehind subpattern");
        }
    }

    // ---- widths (SubPattern.getwidth) ----
    Width width(const Seq& seq) const {
        Width w;
        for (const Node& n : seq) {
            switch (n.k) {
                case Node::K::Branch: {
                    std::uint64_t i = kSaturated, j = 0;
                    for (const Seq& alt : n.subs) {
                        const Width a = width(alt);
                        i = std::min(i, a.lo);
                        j = std::max(j, a.hi);
                    }
                    w.lo = sat_add(w.lo, i);
                    w.hi = sat_add(w.hi, j);
                    break;
                }
                case Node::K::Atomic: case Node::K::Group: {
                    const Width a = width(n.subs[0]);
                    w.lo = sat_add(w.lo, a.lo);
                    w.hi = sat_add(w.hi, a.hi);
                    break;
                }
                case Node::K::Repeat: {
                    const Width a = width(n.subs[0]);
                    w.lo = sat_add(w.lo, sat_mul(a.lo, n.min));
                    w.hi = n.max == kMaxRepeatPython && a.hi ? kSaturated : sat_add(w.hi, sat_mul(a.hi, n.max));
                    break;
                }
                case Node::K::Lit: case Node::K::NotLit: case Node::K::Set: case Node::K::Any:
                    w.lo = sat_add(w.lo, 1);
                    w.hi = sat_add(w.hi, 1);
                    break;
                case Node::K::GroupRef: {
                    const Width a = *groupwidths_[n.group];
                    w.lo = sat_add(w.lo, a.lo);
                    w.hi = sat_add(w.hi, a.hi);
                    break;
                }
                case Node::K::Exists: {
                    Width a = width(n.subs[0]);
                    if (n.has_no) {
                        const Width b = width(n.subs[1]);
                        a.lo = std::min(a.lo, b.lo);
                        a.hi = std::max(a.hi, b.hi);
                    } else {
                        a.lo = 0;
                    }
                    w.lo = sat_add(w.lo, a.lo);
                    w.hi = sat_add(w.hi, a.hi);
                    break;
                }
                case Node::K::At: case Node::K::Assert: case Node::K::Failure: break;
            }
        }
        return w;
    }

    // ---- escapes ----
    // (true, a literal) or (false, an item: a category or an AT)
    struct Escaped {
        enum class K { Literal, Category, At, GroupRef } k = K::Literal;
        char32_t c = 0;
        char cat = 0;
        int at = 0;
        std::uint64_t group = 0;
    };

    static bool escapes_table(const Tok& e, char32_t& out) {
        if (e.size() != 2) return false;
        switch (e[1]) {
            case 'a': out = 0x07; return true;
            case 'b': out = 0x08; return true;
            case 'f': out = 0x0C; return true;
            case 'n': out = 0x0A; return true;
            case 'r': out = 0x0D; return true;
            case 't': out = 0x09; return true;
            case 'v': out = 0x0B; return true;
            case '\\': out = U'\\'; return true;
            default: return false;
        }
    }
    static bool categories_table(const Tok& e, Escaped& out) {
        if (e.size() != 2) return false;
        switch (e[1]) {
            case 'A': out.k = Escaped::K::At; out.at = kAtBeginningString; return true;
            case 'b': out.k = Escaped::K::At; out.at = kAtBoundary; return true;
            case 'B': out.k = Escaped::K::At; out.at = kAtNonBoundary; return true;
            case 'z': case 'Z': out.k = Escaped::K::At; out.at = kAtEndString; return true;
            case 'd': case 'D': case 's': case 'S': case 'w': case 'W':
                out.k = Escaped::K::Category;
                out.cat = static_cast<char>(e[1]);
                return true;
            default: return false;
        }
    }

    // \x \u \U \N, shared by both escape readers; true when `escape` was one of them.
    bool numeric_escape(Tok& escape, Escaped& out) {
        const char32_t c = escape[1];
        auto hexval = [&](std::size_t from) {
            std::uint32_t v = 0;
            for (std::size_t i = from; i < escape.size(); ++i) {
                const char32_t d = escape[i];
                v = v * 16 + static_cast<std::uint32_t>(d <= '9' ? d - '0' : (d | 0x20) - 'a' + 10);
            }
            return v;
        };
        if (c == 'x' || c == 'u' || c == 'U') {
            const int n = c == 'x' ? 2 : c == 'u' ? 4 : 8;
            escape += getwhile(n, is_hex_tok);
            if (escape.size() != static_cast<std::size_t>(n + 2))
                throw error("incomplete escape " + u8(escape), escape.size());
            const std::uint32_t v = hexval(2);
            if (v > 0x10FFFF) throw error("bad escape " + u8(escape), escape.size());  // chr() refuses it
            out.c = v;
            return true;
        }
        if (c == 'N') {
            if (!match(U'{')) throw error("missing {");
            const std::u32string name = getuntil(U'}', "character name");
            const std::optional<char32_t> cp = lookup_name(name);
            if (!cp) throw error("undefined character name " + py_repr(name), name.size() + 4);
            out.c = *cp;
            return true;
        }
        return false;
    }

    Escaped class_escape(Tok escape) {
        Escaped out;
        if (escapes_table(escape, out.c)) return out;
        if (categories_table(escape, out) && out.k == Escaped::K::Category) return out;
        out = Escaped{};
        if (numeric_escape(escape, out)) return out;
        const char32_t c = escape[1];
        if (c >= '0' && c <= '7') {
            escape += getwhile(2, is_oct_tok);
            std::uint32_t v = 0;
            for (std::size_t i = 1; i < escape.size(); ++i) v = v * 8 + static_cast<std::uint32_t>(escape[i] - '0');
            if (v > 0377) throw error("octal escape value " + u8(escape) + " outside of range 0-0o377", escape.size());
            out.c = v;
            return out;
        }
        if (c >= '0' && c <= '9') throw error("bad escape " + u8(escape), escape.size());
        if (escape.size() == 2) {
            if (is_ascii_letter(c)) throw error("bad escape " + u8(escape), escape.size());
            out.c = escape[1];
            return out;
        }
        throw error("bad escape " + u8(escape), escape.size());
    }

    Escaped escape(Tok escape, std::size_t start) {
        Escaped out;
        if (categories_table(escape, out)) return out;
        out = Escaped{};
        if (escapes_table(escape, out.c)) return out;
        if (numeric_escape(escape, out)) return out;
        const char32_t c = escape[1];
        if (c == '0') {
            escape += getwhile(2, is_oct_tok);
            std::uint32_t v = 0;
            for (std::size_t i = 1; i < escape.size(); ++i) v = v * 8 + static_cast<std::uint32_t>(escape[i] - '0');
            out.c = v;
            return out;
        }
        if (c >= '0' && c <= '9') {
            if (has_next_ && is_digit_tok(next_)) {
                escape += *get();
                if (escape[1] <= '7' && escape[2] <= '7' && has_next_ && is_oct_tok(next_)) {
                    escape += *get();
                    std::uint32_t v = 0;
                    for (std::size_t i = 1; i < escape.size(); ++i) v = v * 8 + static_cast<std::uint32_t>(escape[i] - '0');
                    if (v > 0377)
                        throw error("octal escape value " + u8(escape) + " outside of range 0-0o377", escape.size());
                    out.c = v;
                    return out;
                }
            }
            std::uint64_t group = 0;
            for (std::size_t i = 1; i < escape.size(); ++i) group = group * 10 + static_cast<std::uint64_t>(escape[i] - '0');
            if (group < groups()) {
                if (!checkgroup(group)) throw error("cannot refer to an open group", escape.size());
                checklookbehindgroup(group);
                out.k = Escaped::K::GroupRef;
                out.group = group;
                refuse("backreferences are not supported: nexus matches in linear time", start);
                return out;
            }
            throw error("invalid group reference " + std::to_string(group), escape.size() - 1);
        }
        if (escape.size() == 2) {
            if (is_ascii_letter(c)) throw error("bad escape " + u8(escape), escape.size());
            out.c = escape[1];
            return out;
        }
        throw error("bad escape " + u8(escape), escape.size());
    }

    static Node from_escape(const Escaped& e) {
        Node n;
        switch (e.k) {
            case Escaped::K::Literal: n.k = Node::K::Lit; n.c = e.c; break;
            case Escaped::K::Category:
                n.k = Node::K::Set;
                n.set.push_back(SetItem{SetItem::K::Category, 0, 0, e.cat});
                break;
            case Escaped::K::At: n.k = Node::K::At; n.at = e.at; break;
            case Escaped::K::GroupRef: n.k = Node::K::GroupRef; n.group = e.group; break;
        }
        return n;
    }

    // ---- the parser ----
    void parse() {
        next_token();
        top_ = parse_sub(false, 0);
        int flags = state_flags_;
        if (flags & kL) throw PyError{"cannot use LOCALE flag with a str pattern", false, 0};
        if (!(flags & kA)) flags |= kU;
        else if (flags & kU) throw PyError{"ASCII and UNICODE flags are incompatible", false, 0};
        top_flags_ = flags;
        if (has_next_) throw error("unbalanced parenthesis");
        for (const auto& [g, pos] : grouprefpos_)
            if (g >= groups()) throw PyError{"invalid group reference " + std::to_string(g), true, pos};
    }

    Seq parse_sub(bool verbose, int nested) {
        if (nested > kMaxNesting)
            throw PyError{"the pattern nests deeper than " + std::to_string(kMaxNesting) + " groups", true, tell()};
        std::vector<Seq> items;
        for (;;) {
            items.push_back(parse_seq(verbose, nested + 1, nested == 0 && items.empty()));
            if (!match(U'|')) break;
            if (nested == 0) verbose = (state_flags_ & kX) != 0;
        }
        if (items.size() == 1) return std::move(items[0]);
        Node branch;
        branch.k = Node::K::Branch;
        branch.subs = std::move(items);
        Seq out;
        out.push_back(std::move(branch));
        return out;
    }

    static bool is_repeat(const Node& n) { return n.k == Node::K::Repeat; }

    Seq parse_seq(bool verbose, int nested, bool first) {
        Seq sub;
        for (;;) {
            if (!has_next_) break;
            if (one_of(next_, U"|)")) break;
            Tok this_tok = *get();
            if (verbose) {
                if (one_of(this_tok, U" \t\n\r\v\f")) continue;
                if (is(this_tok, U'#')) {
                    for (;;) {
                        const std::optional<Tok> t = get();
                        if (!t || is(*t, U'\n')) break;
                    }
                    continue;
                }
            }
            if (this_tok[0] == U'\\') {
                const std::size_t start = tell() - this_tok.size();
                sub.push_back(from_escape(escape(this_tok, start)));
            } else if (!one_of(this_tok, U".\\[{()*+?^$|")) {
                Node n;
                n.c = this_tok[0];
                sub.push_back(std::move(n));
            } else if (is(this_tok, U'[')) {
                sub.push_back(parse_set());
            } else if (one_of(this_tok, U"*+?{")) {
                if (!parse_repeat(sub, this_tok)) continue;
            } else if (is(this_tok, U'.')) {
                Node n;
                n.k = Node::K::Any;
                sub.push_back(std::move(n));
            } else if (is(this_tok, U'(')) {
                parse_group(sub, verbose, nested, first);
            } else if (is(this_tok, U'^')) {
                Node n;
                n.k = Node::K::At;
                n.at = kAtBeginning;
                sub.push_back(std::move(n));
            } else if (is(this_tok, U'$')) {
                Node n;
                n.k = Node::K::At;
                n.at = kAtEnd;
                sub.push_back(std::move(n));
            }
        }
        // unpack non-capturing groups without flags
        Seq out;
        for (Node& n : sub) {
            if (n.k == Node::K::Group && n.group == 0 && n.add == 0 && n.del == 0) {
                for (Node& k : n.subs[0]) out.push_back(std::move(k));
            } else {
                out.push_back(std::move(n));
            }
        }
        return out;
    }

    Node parse_set() {
        const std::size_t here = tell() - 1;
        std::vector<SetItem> items;
        const bool negate = match(U'^');
        auto as_item = [](const Escaped& e) {
            return e.k == Escaped::K::Category ? SetItem{SetItem::K::Category, 0, 0, e.cat}
                                               : SetItem{SetItem::K::Literal, e.c, 0, 0};
        };
        for (;;) {
            const std::optional<Tok> this_tok = get();
            if (!this_tok) throw error("unterminated character set", tell() - here);
            if (is(*this_tok, U']') && !items.empty()) break;
            Escaped code1;
            if ((*this_tok)[0] == U'\\') {
                code1 = class_escape(*this_tok);
            } else {
                code1.c = (*this_tok)[0];
            }
            if (match(U'-')) {
                const std::optional<Tok> that = get();
                if (!that) throw error("unterminated character set", tell() - here);
                if (is(*that, U']')) {
                    items.push_back(as_item(code1));
                    items.push_back(SetItem{SetItem::K::Literal, U'-', 0, 0});
                    break;
                }
                Escaped code2;
                if ((*that)[0] == U'\\') {
                    code2 = class_escape(*that);
                } else {
                    code2.c = (*that)[0];
                }
                if (code1.k != Escaped::K::Literal || code2.k != Escaped::K::Literal || code2.c < code1.c)
                    throw error("bad character range " + u8(*this_tok) + "-" + u8(*that),
                                this_tok->size() + 1 + that->size());
                items.push_back(SetItem{SetItem::K::Range, code1.c, code2.c, 0});
            } else {
                items.push_back(as_item(code1));
            }
        }
        std::vector<SetItem> uniq;
        for (const SetItem& it : items)
            if (std::find(uniq.begin(), uniq.end(), it) == uniq.end()) uniq.push_back(it);
        Node n;
        if (uniq.size() == 1 && uniq[0].k == SetItem::K::Literal) {
            n.k = negate ? Node::K::NotLit : Node::K::Lit;
            n.c = uniq[0].a;
            return n;
        }
        n.k = Node::K::Set;
        n.set = std::move(uniq);
        n.negate = negate;
        return n;
    }

    // A repeat; false when the token turned out to be a literal "{" (already appended).
    bool parse_repeat(Seq& sub, const Tok& this_tok) {
        const std::size_t here = tell();
        std::uint64_t min = 0, max = 0;
        if (is(this_tok, U'?')) {
            min = 0;
            max = 1;
        } else if (is(this_tok, U'*')) {
            min = 0;
            max = kMaxRepeatPython;
        } else if (is(this_tok, U'+')) {
            min = 1;
            max = kMaxRepeatPython;
        } else {
            Node brace;
            brace.c = U'{';
            if (has_next_ && is(next_, U'}')) {
                sub.push_back(std::move(brace));
                return false;
            }
            min = 0;
            max = kMaxRepeatPython;
            std::u32string lo, hi;
            while (has_next_ && is_digit_tok(next_)) lo += *get();
            if (match(U',')) {
                while (has_next_ && is_digit_tok(next_)) hi += *get();
            } else {
                hi = lo;
            }
            if (!match(U'}')) {
                sub.push_back(std::move(brace));
                seek(here);
                return false;
            }
            auto number = [](const std::u32string& d) {
                std::uint64_t v = 0;
                for (const char32_t ch : d) {
                    v = v * 10 + static_cast<std::uint64_t>(ch - '0');
                    if (v >= kMaxRepeatPython) return kMaxRepeatPython;
                }
                return v;
            };
            if (!lo.empty()) {
                min = number(lo);
                if (min >= kMaxRepeatPython) throw PyError{"the repetition number is too large", false, 0};
            }
            if (!hi.empty()) {
                max = number(hi);
                if (max >= kMaxRepeatPython) throw PyError{"the repetition number is too large", false, 0};
                if (max < min) throw error("min repeat greater than max repeat", tell() - here);
            }
        }
        if (sub.empty() || sub.back().k == Node::K::At) throw error("nothing to repeat", tell() - here + this_tok.size());
        if (is_repeat(sub.back())) throw error("multiple repeat", tell() - here + this_tok.size());
        Node item = std::move(sub.back());
        sub.pop_back();
        Node rep;
        rep.k = Node::K::Repeat;
        rep.min = min;
        rep.max = max;
        if (item.k == Node::K::Group && item.group == 0 && item.add == 0 && item.del == 0)
            rep.subs.push_back(std::move(item.subs[0]));
        else
            rep.subs.push_back(Seq{std::move(item)});
        const std::size_t qpos = here - this_tok.size();
        if (match(U'?')) {
            rep.rep = 1;
        } else if (match(U'+')) {
            rep.rep = 2;
            refuse("an atomic group or possessive repeat is not supported: nexus matches in linear time", qpos);
        }
        if ((min != kMaxRepeatPython && min > static_cast<std::uint64_t>(kMaxRepeat)) ||
            (max != kMaxRepeatPython && max > static_cast<std::uint64_t>(kMaxRepeat)))
            refuse("a repeat count over " + std::to_string(kMaxRepeat) + " is not supported", qpos);
        sub.push_back(std::move(rep));
        return true;
    }

    // _parse_flags: (add, del), or nullopt for global flags.
    std::optional<std::pair<int, int>> parse_flags(Tok ch) {
        auto flag_of = [](const Tok& t) -> int {
            if (t.size() != 1) return 0;
            switch (t[0]) {
                case 'i': return kI;
                case 'L': return kL;
                case 'm': return kM;
                case 's': return kS;
                case 'x': return kX;
                case 'a': return kA;
                case 'u': return kU;
                default: return 0;
            }
        };
        int add = 0, del = 0;
        if (!is(ch, U'-')) {
            for (;;) {
                const int flag = flag_of(ch);
                if (is(ch, U'L')) throw error("bad inline flags: cannot use 'L' flag with a str pattern");
                add |= flag;
                if ((flag & kTypeFlags) && (add & kTypeFlags) != flag)
                    throw error("bad inline flags: flags 'a', 'u' and 'L' are incompatible");
                const std::optional<Tok> t = get();
                if (!t) throw error("missing -, : or )");
                ch = *t;
                if (one_of(ch, U")-:")) break;
                if (!flag_of(ch)) throw error(tok_isalpha(ch) ? "unknown flag" : "missing -, : or )", ch.size());
            }
        }
        if (is(ch, U')')) {
            state_flags_ |= add;
            return std::nullopt;
        }
        if (is(ch, U'-')) {
            const std::optional<Tok> t = get();
            if (!t) throw error("missing flag");
            ch = *t;
            if (!flag_of(ch)) throw error(tok_isalpha(ch) ? "unknown flag" : "missing flag", ch.size());
            for (;;) {
                const int flag = flag_of(ch);
                if (flag & kTypeFlags) throw error("bad inline flags: cannot turn off flags 'a', 'u' and 'L'");
                del |= flag;
                const std::optional<Tok> t2 = get();
                if (!t2) throw error("missing :");
                ch = *t2;
                if (is(ch, U':')) break;
                if (!flag_of(ch)) throw error(tok_isalpha(ch) ? "unknown flag" : "missing :", ch.size());
            }
        }
        if (add & del) throw error("bad inline flags: flag turned on and off", 1);
        return std::make_pair(add, del);
    }

    void parse_group(Seq& sub, bool& verbose, int nested, bool first) {
        const std::size_t start = tell() - 1;
        bool capture = true, atomic = false;
        std::optional<std::u32string> name;
        int add = 0, del = 0;
        if (match(U'?')) {
            const std::optional<Tok> ch0 = get();
            if (!ch0) throw error("unexpected end of pattern");
            Tok ch = *ch0;
            if (is(ch, U'P')) {
                if (match(U'<')) {
                    name = getuntil(U'>', "group name");
                    checkgroupname(*name, 1);
                } else if (match(U'=')) {
                    const std::u32string ref = getuntil(U')', "group name");
                    checkgroupname(ref, 1);
                    const auto it = groupdict_.find(ref);
                    if (it == groupdict_.end()) throw error("unknown group name " + py_repr(ref), ref.size() + 1);
                    if (!checkgroup(it->second)) throw error("cannot refer to an open group", ref.size() + 1);
                    checklookbehindgroup(it->second);
                    Node n;
                    n.k = Node::K::GroupRef;
                    n.group = it->second;
                    refuse("backreferences are not supported: nexus matches in linear time", start);
                    sub.push_back(std::move(n));
                    return;
                } else {
                    const std::optional<Tok> c2 = get();
                    if (!c2) throw error("unexpected end of pattern");
                    throw error("unknown extension ?P" + u8(*c2), c2->size() + 2);
                }
            } else if (is(ch, U':')) {
                capture = false;
            } else if (is(ch, U'#')) {
                for (;;) {
                    if (!has_next_) throw error("missing ), unterminated comment", tell() - start);
                    if (is(*get(), U')')) break;
                }
                return;
            } else if (one_of(ch, U"=!<")) {
                int dir = 1;
                std::optional<std::uint64_t> saved;
                bool behind = false;
                if (is(ch, U'<')) {
                    const std::optional<Tok> c2 = get();
                    if (!c2) throw error("unexpected end of pattern");
                    ch = *c2;
                    if (!one_of(ch, U"=!")) throw error("unknown extension ?<" + u8(ch), ch.size() + 2);
                    dir = -1;
                    behind = true;
                    saved = lookbehindgroups_;
                    if (!lookbehindgroups_) lookbehindgroups_ = groups();
                }
                Seq p = parse_sub(verbose, nested + 1);
                if (behind && !saved) lookbehindgroups_.reset();
                if (!match(U')')) throw error("missing ), unterminated subpattern", tell() - start);
                Node n;
                n.k = is(ch, U'!') && p.empty() ? Node::K::Failure : Node::K::Assert;
                n.dir = dir;
                n.subs.push_back(std::move(p));
                refuse("lookaround is not supported: nexus matches in linear time", start);
                sub.push_back(std::move(n));
                return;
            } else if (is(ch, U'(')) {
                const std::u32string condname = getuntil(U')', "group name");
                bool decimal = !condname.empty();
                for (const char32_t c : condname) decimal = decimal && c < 128 && c >= '0' && c <= '9';
                bool all_dec = !condname.empty();
                for (const char32_t c : condname) all_dec = all_dec && in_table(kDigit, c);
                std::uint64_t condgroup = 0;
                if (!(all_dec && decimal)) {
                    checkgroupname(condname, 1);
                    const auto it = groupdict_.find(condname);
                    if (it == groupdict_.end()) throw error("unknown group name " + py_repr(condname), condname.size() + 1);
                    condgroup = it->second;
                } else {
                    for (const char32_t c : condname) {
                        condgroup = condgroup * 10 + static_cast<std::uint64_t>(c - '0');
                        if (condgroup > kMaxGroups) condgroup = kMaxGroups + 1;
                    }
                    if (!condgroup) throw error("bad group number", condname.size() + 1);
                    if (condgroup >= kMaxGroups)
                        throw error("invalid group reference " + u8(condname), condname.size() + 1);
                    if (!grouprefpos_.count(condgroup)) grouprefpos_[condgroup] = tell() - condname.size() - 1;
                }
                checklookbehindgroup(condgroup);
                Node n;
                n.k = Node::K::Exists;
                n.group = condgroup;
                n.subs.push_back(parse_seq(verbose, nested + 1, false));
                if (match(U'|')) {
                    n.subs.push_back(parse_seq(verbose, nested + 1, false));
                    n.has_no = true;
                    if (has_next_ && is(next_, U'|')) throw error("conditional backref with more than two branches");
                }
                if (!match(U')')) throw error("missing ), unterminated subpattern", tell() - start);
                refuse("conditional groups are not supported: nexus matches in linear time", start);
                sub.push_back(std::move(n));
                return;
            } else if (is(ch, U'>')) {
                capture = false;
                atomic = true;
            } else if (one_of(ch, U"iLmsxau-")) {
                const auto flags = parse_flags(ch);
                if (!flags) {
                    if (!first || !sub.empty())
                        throw error("global flags not at the start of the expression", tell() - start);
                    verbose = (state_flags_ & kX) != 0;
                    return;
                }
                add = flags->first;
                del = flags->second;
                capture = false;
            } else {
                throw error("unknown extension ?" + u8(ch), ch.size() + 1);
            }
        }
        std::uint64_t group = 0;
        if (capture) {
            try {
                group = opengroup(name ? &*name : nullptr);
            } catch (const PyError& e) {
                throw error(e.msg, (name ? name->size() : 0) + 1);
            }
        }
        const bool sub_verbose = (verbose || (add & kX)) && !(del & kX);
        Seq p = parse_sub(sub_verbose, nested + 1);
        if (!match(U')')) throw error("missing ), unterminated subpattern", tell() - start);
        if (group) groupwidths_[group] = width(p);
        Node n;
        if (atomic) {
            n.k = Node::K::Atomic;
            refuse("an atomic group or possessive repeat is not supported: nexus matches in linear time", start);
        } else {
            n.k = Node::K::Group;
            n.group = group;
            n.add = add;
            n.del = del;
        }
        n.subs.push_back(std::move(p));
        sub.push_back(std::move(n));
    }

    // ---- what re/_compiler.py refuses after a parse: look-behinds that are not of one width ----
    void compile_checks(const Seq& seq) {
        for (const Node& n : seq) {
            if (n.k == Node::K::Assert && n.dir < 0) {
                const Width w = width(n.subs[0]);
                if (w.lo > kMaxCode) throw PyError{"looks too much behind", false, 0};
                if (w.lo != w.hi) throw PyError{"look-behind requires fixed-width pattern", false, 0};
            }
            for (const Seq& s : n.subs) compile_checks(s);
        }
    }

    // ---- emitting the program ----
    void push(Regex::Inst inst) {
        if (re_.prog_.size() >= kMaxProgram)
            throw PyError{"the pattern is too large: over " + std::to_string(kMaxProgram) +
                              " steps once its repeats are written out",
                          false, 0};
        re_.prog_.push_back(inst);
    }
    int here() const { return static_cast<int>(re_.prog_.size()); }

    int add_class(Regex::ClassSet set) {
        auto& r = set.ranges;
        std::sort(r.begin(), r.end());
        std::vector<std::pair<char32_t, char32_t>> merged;
        for (const auto& x : r) {
            if (!merged.empty() && x.first <= merged.back().second + 1)
                merged.back().second = std::max(merged.back().second, x.second);
            else
                merged.push_back(x);
        }
        r = std::move(merged);
        re_.classes_.push_back(std::move(set));
        return static_cast<int>(re_.classes_.size() - 1);
    }

    static void add_fixes(char32_t lo, std::vector<std::pair<char32_t, char32_t>>& out) {
        for (const Pair& f : kFixes)
            if (f.from == lo) out.emplace_back(f.to, f.to);
    }

    // A literal (or a negated one) under `flags` (_compile's LITERAL_CODES).
    void emit_literal(char32_t c, bool negate, int flags) {
        const bool unicode = (flags & kU) != 0;
        const bool cased = (flags & kI) && (unicode ? uni_cased(c) : ascii_cased(c));
        if (!cased && !negate) {
            push({Regex::Op::Char, c, 0, 0});
            return;
        }
        Regex::ClassSet set;
        set.negate = negate;
        if (!cased) {
            set.ranges.emplace_back(c, c);
        } else {
            const char32_t lo = unicode ? uni_lower(c) : ascii_lower(c);
            set.ranges.emplace_back(lo, lo);
            if (unicode) add_fixes(lo, set.ranges);
            set.fold = unicode ? 2 : 1;
        }
        push({Regex::Op::Class, 0, add_class(std::move(set)), 0});
    }

    // The folded image of [a, b] (b within the BMP), with the extra cases when unicode.
    static void fold_range(char32_t a, char32_t b, bool unicode, std::vector<std::pair<char32_t, char32_t>>& out) {
        std::vector<char32_t> holes, adds;
        if (unicode) {
            const Pair* end = kLower + sizeof(kLower) / sizeof(kLower[0]);
            for (const Pair* p = std::lower_bound(kLower, end, a, [](const Pair& x, char32_t v) { return x.from < v; });
                 p != end && p->from <= b; ++p) {
                holes.push_back(p->from);
                adds.push_back(p->to);
            }
        } else {
            for (char32_t c = std::max<char32_t>(a, 'A'); c <= std::min<char32_t>(b, 'Z'); ++c) {
                holes.push_back(c);
                adds.push_back(c + 32);
            }
        }
        std::vector<std::pair<char32_t, char32_t>> image;
        char32_t from = a;
        for (const char32_t h : holes) {
            if (h > from) image.emplace_back(from, h - 1);
            from = h + 1;
        }
        if (from <= b) image.emplace_back(from, b);
        for (const char32_t x : adds) image.emplace_back(x, x);
        if (unicode) {
            for (const Pair& f : kFixes) {
                for (const auto& r : image)
                    if (f.from >= r.first && f.from <= r.second) {
                        out.emplace_back(f.to, f.to);
                        break;
                    }
            }
        }
        out.insert(out.end(), image.begin(), image.end());
    }

    void emit_set(const Node& n, int flags) {
        const bool icase = (flags & kI) != 0, unicode = (flags & kU) != 0;
        Regex::ClassSet set;
        set.negate = n.negate;
        set.ascii = !unicode;
        bool hascased = false;
        for (const SetItem& it : n.set) {
            switch (it.k) {
                case SetItem::K::Literal:
                    if (icase) {
                        const char32_t lo = unicode ? uni_lower(it.a) : ascii_lower(it.a);
                        set.ranges.emplace_back(lo, lo);
                        if (unicode) add_fixes(lo, set.ranges);
                        if (unicode ? uni_cased(lo) : ascii_cased(lo)) hascased = true;
                    } else {
                        set.ranges.emplace_back(it.a, it.a);
                    }
                    break;
                case SetItem::K::Range:
                    if (icase) {
                        const char32_t bmp_hi = std::min<char32_t>(it.b, 0xFFFF);
                        if (it.a <= bmp_hi) fold_range(it.a, bmp_hi, unicode, set.ranges);
                        if (it.b > 0xFFFF) {
                            set.whole.emplace_back(it.a, it.b);
                            hascased = true;
                        } else if (!hascased) {
                            if (unicode) {
                                for (const Range& r : kCased)
                                    if (r.lo <= it.b && r.hi >= it.a) {
                                        hascased = true;
                                        break;
                                    }
                            } else {
                                hascased = (it.a <= 'Z' && it.b >= 'A') || (it.a <= 'z' && it.b >= 'a');
                            }
                        }
                    } else {
                        set.ranges.emplace_back(it.a, it.b);
                    }
                    break;
                case SetItem::K::Category: set.categories.push_back(it.cat); break;
            }
        }
        set.fold = !hascased ? 0 : unicode ? 2 : 1;
        push({Regex::Op::Class, 0, add_class(std::move(set)), 0});
    }

    static int combine(int flags, int add, int del) {
        if (add & kTypeFlags) flags &= ~kTypeFlags;
        return (flags | add) & ~del;
    }

    void emit_seq(const Seq& seq, int flags) {
        for (const Node& n : seq) emit(n, flags);
    }

    void emit(const Node& n, int flags) {
        using Op = Regex::Op;
        switch (n.k) {
            case Node::K::Lit: emit_literal(n.c, false, flags); return;
            case Node::K::NotLit: emit_literal(n.c, true, flags); return;
            case Node::K::Set: emit_set(n, flags); return;
            case Node::K::Any: push({(flags & kS) ? Op::AnyAll : Op::Any, 0, 0, 0}); return;
            case Node::K::At: push({Op::At, 0, n.at, flags}); return;
            case Node::K::Group: emit_seq(n.subs[0], combine(flags, n.add, n.del)); return;
            case Node::K::Branch: {
                std::vector<int> jumps;
                for (std::size_t i = 0; i + 1 < n.subs.size(); ++i) {
                    const int split = here();
                    push({Op::Split, 0, split + 1, 0});
                    emit_seq(n.subs[i], flags);
                    jumps.push_back(here());
                    push({Op::Jmp, 0, 0, 0});
                    re_.prog_[static_cast<std::size_t>(split)].y = here();
                }
                emit_seq(n.subs.back(), flags);
                for (const int j : jumps) re_.prog_[static_cast<std::size_t>(j)].x = here();
                return;
            }
            case Node::K::Repeat: {
                const Seq& kid = n.subs[0];
                for (std::uint64_t i = 0; i < n.min; ++i) emit_seq(kid, flags);
                if (n.max == kMaxRepeatPython) {
                    const int loop = here();
                    push({Op::Split, 0, loop + 1, 0});
                    emit_seq(kid, flags);
                    push({Op::Jmp, 0, loop, 0});
                    re_.prog_[static_cast<std::size_t>(loop)].y = here();
                    return;
                }
                std::vector<int> splits;
                for (std::uint64_t i = n.min; i < n.max; ++i) {
                    splits.push_back(here());
                    push({Op::Split, 0, here() + 1, 0});
                    emit_seq(kid, flags);
                }
                for (const int s : splits) re_.prog_[static_cast<std::size_t>(s)].y = here();
                return;
            }
            case Node::K::Atomic: case Node::K::GroupRef: case Node::K::Assert: case Node::K::Exists:
            case Node::K::Failure:
                return;  // refused before emitting
        }
    }

    const std::u32string& s_;
    Regex& re_;
    std::size_t index_ = 0;
    Tok next_;
    bool has_next_ = false;
    int state_flags_ = 0;
    int top_flags_ = 0;
    std::map<std::u32string, std::uint64_t> groupdict_;
    std::vector<std::optional<Width>> groupwidths_{std::optional<Width>{}};
    std::optional<std::uint64_t> lookbehindgroups_;
    std::map<std::uint64_t, std::size_t> grouprefpos_;
    std::optional<PyError> refusal_;
    Seq top_;
};

bool Regex::compile(std::string_view pattern, std::string& why) {
    prog_.clear();
    classes_.clear();
    mark_.clear();
    gen_ = 0;
    const std::u32string p = decode_utf8(pattern);
    Compiler compiler(p, *this);
    if (!compiler.run(why)) {
        prog_.clear();
        classes_.clear();
        return false;
    }
    mark_.assign(prog_.size(), 0);
    return true;
}

bool Regex::in_class(const ClassSet& set, char32_t c) const {
    const char32_t x = set.fold == 1 ? ascii_lower(c) : set.fold == 2 ? uni_lower(c) : c;
    bool in = false;
    const auto& r = set.ranges;
    auto it = std::upper_bound(r.begin(), r.end(), x,
                               [](char32_t v, const std::pair<char32_t, char32_t>& p) { return v < p.first; });
    if (it != r.begin() && x <= (it - 1)->second) in = true;
    if (!in) {
        const char32_t up = set.fold == 2 ? uni_upper(x) : x;
        for (const auto& w : set.whole)
            if ((x >= w.first && x <= w.second) || (up >= w.first && up <= w.second)) {
                in = true;
                break;
            }
    }
    if (!in)
        for (const char cat : set.categories)
            if (category_has(cat, set.ascii, x)) {
                in = true;
                break;
            }
    return in != set.negate;
}

bool Regex::matches(const Inst& inst, char32_t c) const {
    switch (inst.op) {
        case Op::Char: return c == inst.c;
        case Op::Any: return c != U'\n';
        case Op::AnyAll: return true;
        case Op::Class: return in_class(classes_[static_cast<std::size_t>(inst.x)], c);
        case Op::Split: case Op::Jmp: case Op::At: case Op::Match: return false;
    }
    return false;
}

namespace {

bool at_holds(int kind, int flags, const std::u32string& line, std::size_t pos) {
    const std::size_t n = line.size();
    const bool multiline = (flags & kM) != 0;
    auto word = [&](char32_t c) { return (flags & kU) ? uni_word(c) : ascii_word(c); };
    switch (kind) {
        case kAtBeginning: return pos == 0 || (multiline && line[pos - 1] == U'\n');
        case kAtBeginningString: return pos == 0;
        case kAtEnd:
            if (multiline) return pos == n || line[pos] == U'\n';
            return pos == n || (pos + 1 == n && line[pos] == U'\n');
        case kAtEndString: return pos == n;
        case kAtBoundary: case kAtNonBoundary: {
            // Python 3.14: \B matches an empty line (gh-124130); \b never does.
            const bool before = pos > 0 && word(line[pos - 1]);
            const bool after = pos < n && word(line[pos]);
            return kind == kAtBoundary ? before != after : before == after;
        }
        default: return false;
    }
}

}  // namespace

bool Regex::add_thread(std::vector<int>& list, unsigned gen, int pc, const std::u32string& line,
                       std::size_t pos) const {
    stack_.clear();
    stack_.push_back(pc);
    while (!stack_.empty()) {
        const int at_pc = stack_.back();
        stack_.pop_back();
        unsigned& m = mark_[static_cast<std::size_t>(at_pc)];
        if (m == gen) continue;
        m = gen;
        const Inst& inst = prog_[static_cast<std::size_t>(at_pc)];
        switch (inst.op) {
            case Op::Match: return true;
            case Op::Jmp: stack_.push_back(inst.x); break;
            case Op::Split:
                stack_.push_back(inst.y);
                stack_.push_back(inst.x);
                break;
            case Op::At:
                if (at_holds(inst.x, inst.y, line, pos)) stack_.push_back(at_pc + 1);
                break;
            case Op::Char: case Op::Any: case Op::AnyAll: case Op::Class: list.push_back(at_pc); break;
        }
    }
    return false;
}

bool Regex::search(const std::u32string& line) const {
    if (prog_.empty()) return false;
    std::vector<int> clist, nlist;
    clist.reserve(prog_.size());
    nlist.reserve(prog_.size());
    auto next_gen = [&]() {
        if (gen_ == UINT_MAX) {
            std::fill(mark_.begin(), mark_.end(), 0u);
            gen_ = 0;
        }
        return ++gen_;
    };
    unsigned gen = next_gen();
    for (std::size_t pos = 0;; ++pos) {
        if (add_thread(clist, gen, 0, line, pos)) return true;  // a match may start anywhere
        if (pos == line.size()) return false;
        const char32_t c = line[pos];
        gen = next_gen();
        nlist.clear();
        for (const int pc : clist) {
            if (matches(prog_[static_cast<std::size_t>(pc)], c) && add_thread(nlist, gen, pc + 1, line, pos + 1))
                return true;
        }
        std::swap(clist, nlist);
    }
}

std::u32string decode_utf8(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80) {
            out.push_back(b);
            ++i;
            continue;
        }
        int need = 0;
        char32_t cp = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (b >= 0xC2 && b <= 0xDF) {
            need = 1;
            cp = b & 0x1F;
        } else if (b >= 0xE0 && b <= 0xEF) {
            need = 2;
            cp = b & 0x0F;
            if (b == 0xE0) lo = 0xA0;
            if (b == 0xED) hi = 0x9F;
        } else if (b >= 0xF0 && b <= 0xF4) {
            need = 3;
            cp = b & 0x07;
            if (b == 0xF0) lo = 0x90;
            if (b == 0xF4) hi = 0x8F;
        } else {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        std::size_t j = i + 1;
        int got = 0;
        while (got < need && j < s.size()) {
            const unsigned char cb = static_cast<unsigned char>(s[j]);
            if (cb < lo || cb > hi) break;
            cp = (cp << 6) | (cb & 0x3F);
            lo = 0x80;
            hi = 0xBF;
            ++j;
            ++got;
        }
        if (got < need) {
            out.push_back(0xFFFD);  // the maximal subpart of an ill-formed sequence is one replacement
            i = j;
            continue;
        }
        out.push_back(cp);
        i = j;
    }
    return out;
}

std::string encode_utf8(const std::u32string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char32_t c : text) {
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (c >> 18)));
            out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

}  // namespace nexus::app::broker::source_regex
