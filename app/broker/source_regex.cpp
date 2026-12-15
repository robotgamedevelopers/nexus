// nexus application, layer A7: nexus_source's regular expressions, compiled to a Thompson NFA and searched in linear
// time (source_regex.h says why and what syntax).
#include "app/broker/source_regex.h"

#include <climits>
#include <utility>

namespace nexus::app::broker::source_regex {

namespace {

bool is_space(char32_t c) {
    if (c == ' ' || (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F)) return true;
    return c == 0x85 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}

bool is_digit(char32_t c) { return c >= '0' && c <= '9'; }

// Python's \w on text is str.isalnum() or "_". Outside ASCII this is an approximation by blocks: every code point is
// a word character except spaces, the Latin-1 punctuation and signs, the punctuation, symbol, arrow, maths and box
// blocks, CJK punctuation, the fullwidth ASCII punctuation, private use, specials and the emoji planes.
bool is_word(char32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c) || c == '_';
    if (is_space(c)) return false;
    if (c <= 0xBF) return c == 0xAA || c == 0xB2 || c == 0xB3 || c == 0xB5 || c == 0xB9 || c == 0xBA ||
                          (c >= 0xBC && c <= 0xBE);
    if (c == 0xD7 || c == 0xF7) return false;
    if (c >= 0x2000 && c <= 0x2BFF) return c >= 0x2070 && c <= 0x209F;  // super- and subscripts are digits/letters
    if (c >= 0x3000 && c <= 0x303F) return c == 0x3005 || c == 0x3006 || c == 0x3007;
    if (c >= 0xE000 && c <= 0xF8FF) return false;
    if (c >= 0xFE30 && c <= 0xFE4F) return false;
    if ((c >= 0xFF00 && c <= 0xFF0F) || (c >= 0xFF1A && c <= 0xFF20) || (c >= 0xFF3B && c <= 0xFF40) ||
        (c >= 0xFF5B && c <= 0xFF65))
        return c == 0xFF3F;
    if (c >= 0xFFF0 && c <= 0xFFFF) return false;
    if (c >= 0x1F000 && c <= 0x1FAFF) return false;
    return true;
}

bool builtin_has(char kind, char32_t c) {
    switch (kind) {
        case 'd': return is_digit(c);
        case 'D': return !is_digit(c);
        case 'w': return is_word(c);
        case 'W': return !is_word(c);
        case 's': return is_space(c);
        case 'S': return !is_space(c);
        default: return false;
    }
}

// The other case of `c` in ASCII and Latin-1, or `c`.
char32_t other_case(char32_t c) {
    if (c >= 'a' && c <= 'z') return c - 0x20;
    if (c >= 'A' && c <= 'Z') return c + 0x20;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 0x20;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 0x20;
    return c;
}

std::string at(std::size_t pos) { return " at position " + std::to_string(pos); }

std::string shown(char32_t c) { return encode_utf8(std::u32string(1, c)); }

int hex_value(char32_t c) {
    if (c >= '0' && c <= '9') return static_cast<int>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<int>(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return static_cast<int>(c - 'A' + 10);
    return -1;
}

bool is_ascii_letter(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

struct Node {
    enum class Kind { Empty, Lit, Any, Cls, Bol, Eol, WordB, NotWordB, Cat, Alt, Rep };
    Kind kind = Kind::Empty;
    char32_t c = 0;
    int cls = -1;
    int min = 0, max = 0;  // Rep: max -1 is unbounded
    std::vector<Node> kids;
};

}  // namespace

class Compiler {
public:
    Compiler(const std::u32string& p, Regex& re) : p_(p), re_(re) {}

    bool run(std::string& why) {
        if (!global_flags()) return fail(why);
        Node root;
        if (!parse_alt(root, 0)) return fail(why);
        if (pos_ < p_.size()) {  // only a ')' stops the top level early
            err_ = "unbalanced parenthesis" + at(pos_);
            return fail(why);
        }
        if (!emit(root)) return fail(why);
        if (!push({Regex::Op::Match, 0, 0, 0})) return fail(why);
        return true;
    }

private:
    bool fail(std::string& why) {
        why = err_;
        return false;
    }
    bool more() const { return pos_ < p_.size(); }
    char32_t peek(std::size_t ahead = 0) const { return pos_ + ahead < p_.size() ? p_[pos_ + ahead] : 0; }

    // (?aiLmsux) at the very start: i folds case; a, u, s, m are no change on one line; x and L are refused.
    bool global_flags() {
        while (p_.size() - pos_ >= 3 && p_[pos_] == '(' && p_[pos_ + 1] == '?') {
            std::size_t i = pos_ + 2;
            const std::size_t start = i;
            while (i < p_.size() && (p_[i] == 'a' || p_[i] == 'i' || p_[i] == 'L' || p_[i] == 'm' || p_[i] == 's' ||
                                     p_[i] == 'u' || p_[i] == 'x'))
                ++i;
            if (i == start || i >= p_.size() || p_[i] != ')') return true;  // not a flag group: the parser says
            for (std::size_t k = start; k < i; ++k) {
                if (p_[k] == 'i') re_.icase_ = true;
                if (p_[k] == 'x') {
                    err_ = "verbose mode (?x) is not supported" + at(k);
                    return false;
                }
                if (p_[k] == 'L') {
                    err_ = "bad inline flags: cannot use 'L' flag with a str pattern" + at(k);
                    return false;
                }
            }
            pos_ = i + 1;
        }
        return true;
    }

    bool parse_alt(Node& out, int depth) {
        if (depth > kMaxNesting) {
            err_ = "the pattern nests deeper than " + std::to_string(kMaxNesting) + " groups" + at(pos_);
            return false;
        }
        Node first;
        if (!parse_seq(first, depth)) return false;
        if (peek() != '|') {
            out = std::move(first);
            return true;
        }
        out.kind = Node::Kind::Alt;
        out.kids.push_back(std::move(first));
        while (more() && peek() == '|') {
            ++pos_;
            Node next;
            if (!parse_seq(next, depth)) return false;
            out.kids.push_back(std::move(next));
        }
        return true;
    }

    bool parse_seq(Node& out, int depth) {
        out.kind = Node::Kind::Cat;
        while (more() && peek() != '|' && peek() != ')') {
            const std::size_t start = pos_;
            int lo = 0, hi = 0;
            std::size_t qlen = 0;
            if (quantifier(lo, hi, qlen)) {
                err_ = (!out.kids.empty() && out.kids.back().kind == Node::Kind::Rep ? "multiple repeat"
                                                                                       : "nothing to repeat") +
                       at(start);
                return false;
            }
            Node atom;
            if (!parse_atom(atom, depth)) return false;
            if (atom.kind == Node::Kind::Empty && start == pos_) continue;
            const std::size_t qpos = pos_;
            if (quantifier(lo, hi, qlen)) {
                if (atom.kind == Node::Kind::Bol || atom.kind == Node::Kind::Eol || atom.kind == Node::Kind::WordB ||
                    atom.kind == Node::Kind::NotWordB) {
                    err_ = "nothing to repeat" + at(qpos);
                    return false;
                }
                if (hi != -1 && lo > hi) {
                    err_ = "min repeat greater than max repeat" + at(qpos + 1);
                    return false;
                }
                if (lo > kMaxRepeat || hi > kMaxRepeat) {
                    err_ = "a repeat count over " + std::to_string(kMaxRepeat) + " is not supported" + at(qpos + 1);
                    return false;
                }
                pos_ += qlen;
                if (more() && (peek() == '?' || peek() == '+')) ++pos_;  // lazy or possessive: one meaning here
                Node rep;
                rep.kind = Node::Kind::Rep;
                rep.min = lo;
                rep.max = hi;
                rep.kids.push_back(std::move(atom));
                atom = std::move(rep);
            }
            out.kids.push_back(std::move(atom));
            int lo2 = 0, hi2 = 0;
            std::size_t qlen2 = 0;
            if (out.kids.back().kind == Node::Kind::Rep && quantifier(lo2, hi2, qlen2)) {
                err_ = "multiple repeat" + at(pos_);
                return false;
            }
        }
        return true;
    }

    // A quantifier at pos_ (without consuming it): * + ? or a well-formed {m}, {m,}, {,n}, {m,n}, {} or {,}.
    bool quantifier(int& lo, int& hi, std::size_t& len) const {
        if (!more()) return false;
        const char32_t c = peek();
        if (c == '*') { lo = 0; hi = -1; len = 1; return true; }
        if (c == '+') { lo = 1; hi = -1; len = 1; return true; }
        if (c == '?') { lo = 0; hi = 1; len = 1; return true; }
        if (c != '{') return false;
        std::size_t i = pos_ + 1;
        auto digits = [&](long long& v, bool& any) {
            v = 0;
            any = false;
            while (i < p_.size() && is_digit(p_[i])) {
                if (v < 1000000) v = v * 10 + static_cast<long long>(p_[i] - '0');
                any = true;
                ++i;
            }
        };
        long long a = 0, b = 0;
        bool has_a = false, has_b = false;
        digits(a, has_a);
        bool comma = false;
        if (i < p_.size() && p_[i] == ',') {
            comma = true;
            ++i;
            digits(b, has_b);
        }
        if (i >= p_.size() || p_[i] != '}') return false;
        lo = has_a ? static_cast<int>(a) : 0;
        hi = comma ? (has_b ? static_cast<int>(b) : -1) : (has_a ? static_cast<int>(a) : -1);
        len = i + 1 - pos_;
        return true;
    }

    bool parse_atom(Node& out, int depth) {
        const std::size_t start = pos_;
        const char32_t c = p_[pos_++];
        switch (c) {
            case '.': out.kind = Node::Kind::Any; return true;
            case '^': out.kind = Node::Kind::Bol; return true;
            case '$': out.kind = Node::Kind::Eol; return true;
            case '[': return parse_class(out, start);
            case '(': return parse_group(out, start, depth);
            case '\\': return parse_escape(out, start);
            default:
                out.kind = Node::Kind::Lit;
                out.c = c;
                return true;
        }
    }

    bool parse_group(Node& out, std::size_t start, int depth) {
        if (peek() == '?') {
            ++pos_;
            const char32_t k = peek();
            if (k == ':') {
                ++pos_;
            } else if (k == 'P' && peek(1) == '<') {
                pos_ += 2;
                if (!group_name('>')) return false;
            } else if (k == '<' && peek(1) != '=' && peek(1) != '!') {
                ++pos_;
                if (!group_name('>')) return false;
            } else if (k == 'P' && peek(1) == '=') {
                err_ = "backreferences are not supported: nexus matches in linear time" + at(start);
                return false;
            } else if (k == '=' || k == '!' || (k == '<' && (peek(1) == '=' || peek(1) == '!'))) {
                err_ = "lookaround is not supported: nexus matches in linear time" + at(start);
                return false;
            } else if (k == '(') {
                err_ = "conditional groups are not supported: nexus matches in linear time" + at(start);
                return false;
            } else if (k == '>') {
                ++pos_;  // an atomic group means the same as a plain one when only asking whether a line matches
            } else if (k == '#') {
                while (more() && peek() != ')') ++pos_;
                if (!more()) {
                    err_ = "missing ), unterminated comment" + at(start);
                    return false;
                }
                ++pos_;
                out.kind = Node::Kind::Empty;
                return true;
            } else if (k == 'a' || k == 'i' || k == 'L' || k == 'm' || k == 's' || k == 'u' || k == 'x' || k == '-') {
                std::size_t i = pos_;
                while (i < p_.size() && p_[i] != ')' && p_[i] != ':') ++i;
                if (i < p_.size() && p_[i] == ')')
                    err_ = "global flags not at the start of the expression" + at(start);
                else
                    err_ = "scoped flags (?flags:...) are not supported" + at(start);
                return false;
            } else {
                err_ = more() ? "unknown extension ?" + shown(k) + at(start + 1)
                              : std::string("unexpected end of pattern") + at(pos_);
                return false;
            }
        }
        Node inner;
        if (!parse_alt(inner, depth + 1)) return false;
        if (!more() || peek() != ')') {
            err_ = "missing ), unterminated subpattern" + at(start);
            return false;
        }
        ++pos_;
        out = std::move(inner);
        if (out.kind == Node::Kind::Empty) out.kind = Node::Kind::Cat;  // "()" still takes a quantifier
        return true;
    }

    bool group_name(char32_t close) {
        const std::size_t start = pos_;
        while (more() && peek() != close) ++pos_;
        if (!more()) {
            err_ = "missing " + shown(close) + ", unterminated name" + at(start);
            return false;
        }
        if (pos_ == start) {
            err_ = "missing group name" + at(start);
            return false;
        }
        for (std::size_t i = start; i < pos_; ++i) {
            const char32_t ch = p_[i];
            const bool ok = ch == '_' || is_ascii_letter(ch) || ch >= 0x80 || (i > start && is_digit(ch));
            if (!ok) {
                err_ = "bad character in group name '" + encode_utf8(p_.substr(start, pos_ - start)) + "'" + at(start);
                return false;
            }
        }
        ++pos_;
        return true;
    }

    // One escape after the backslash at `start`, outside a class.
    bool parse_escape(Node& out, std::size_t start) {
        if (!more()) {
            err_ = "bad escape (end of pattern)" + at(start);
            return false;
        }
        const char32_t e = peek();
        switch (e) {
            case 'd': case 'D': case 'w': case 'W': case 's': case 'S': {
                ++pos_;
                Regex::ClassSet set;
                set.builtins.push_back(static_cast<char>(e));
                out.kind = Node::Kind::Cls;
                out.cls = add_class(std::move(set));
                return true;
            }
            case 'b': ++pos_; out.kind = Node::Kind::WordB; return true;
            case 'B': ++pos_; out.kind = Node::Kind::NotWordB; return true;
            case 'A': ++pos_; out.kind = Node::Kind::Bol; return true;
            case 'Z': ++pos_; out.kind = Node::Kind::Eol; return true;
            default: break;
        }
        if (e >= '1' && e <= '9') {
            const bool octal = e <= '7' && peek(1) >= '0' && peek(1) <= '7' && peek(2) >= '0' && peek(2) <= '7';
            if (!octal) {
                err_ = "backreferences are not supported: nexus matches in linear time" + at(start);
                return false;
            }
        }
        char32_t c = 0;
        if (!escaped_char(start, /*in_class=*/false, c)) return false;
        out.kind = Node::Kind::Lit;
        out.c = c;
        return true;
    }

    // A single-character escape after the backslash at `start`: \t \n \r \f \v \a \0oo \ooo \xhh \uhhhh \Uhhhhhhhh,
    // \b (in a class, backspace), or a non-letter standing for itself.
    bool escaped_char(std::size_t start, bool in_class, char32_t& c) {
        const char32_t e = p_[pos_++];
        switch (e) {
            case 't': c = '\t'; return true;
            case 'n': c = '\n'; return true;
            case 'r': c = '\r'; return true;
            case 'f': c = '\f'; return true;
            case 'v': c = '\v'; return true;
            case 'a': c = 0x07; return true;
            case 'b':
                if (in_class) {
                    c = 0x08;
                    return true;
                }
                break;
            case 'x': return hex_escape(start, 2, c);
            case 'u': return hex_escape(start, 4, c);
            case 'U': return hex_escape(start, 8, c);
            default: break;
        }
        if (e >= '0' && e <= '7') {
            unsigned v = static_cast<unsigned>(e - '0');
            for (int n = 0; n < 2 && more() && peek() >= '0' && peek() <= '7'; ++n) v = v * 8 + (p_[pos_++] - '0');
            if (v > 0377) {
                err_ = "octal escape value \\" + encode_utf8(p_.substr(start + 1, pos_ - start - 1)) +
                       " outside of range 0-0o377" + at(start);
                return false;
            }
            c = v;
            return true;
        }
        if (is_ascii_letter(e) || is_digit(e)) {
            err_ = "bad escape \\" + shown(e) + at(start);
            return false;
        }
        c = e;
        return true;
    }

    bool hex_escape(std::size_t start, int digits, char32_t& c) {
        unsigned long v = 0;
        for (int n = 0; n < digits; ++n) {
            const int h = more() ? hex_value(peek()) : -1;
            if (h < 0) {
                err_ = "incomplete escape \\" + encode_utf8(p_.substr(start + 1, pos_ - start - 1)) + at(start);
                return false;
            }
            v = v * 16 + static_cast<unsigned long>(h);
            ++pos_;
        }
        if (v > 0x10FFFF) {
            err_ = "bad escape \\" + encode_utf8(p_.substr(start + 1, pos_ - start - 1)) + at(start);
            return false;
        }
        c = static_cast<char32_t>(v);
        return true;
    }

    bool parse_class(Node& out, std::size_t start) {
        Regex::ClassSet set;
        if (peek() == '^' && pos_ < p_.size()) {
            set.negate = true;
            ++pos_;
        }
        bool first = true;
        for (;;) {
            if (!more()) {
                err_ = "unterminated character set" + at(start);
                return false;
            }
            const std::size_t item = pos_;
            char32_t c = p_[pos_];
            if (c == ']' && !first) {
                ++pos_;
                break;
            }
            first = false;
            ++pos_;
            char builtin = 0;
            if (c == '\\') {
                if (!more()) {
                    err_ = "bad escape (end of pattern)" + at(item);
                    return false;
                }
                const char32_t e = peek();
                if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
                    builtin = static_cast<char>(e);
                    ++pos_;
                } else if (!escaped_char(item, /*in_class=*/true, c)) {
                    return false;
                }
            }
            if (more() && peek() == '-' && pos_ + 1 < p_.size() && p_[pos_ + 1] != ']') {
                ++pos_;
                const std::size_t hi_at = pos_;
                char32_t hi = p_[pos_++];
                bool hi_builtin = false;
                if (hi == '\\') {
                    if (!more()) {
                        err_ = "bad escape (end of pattern)" + at(hi_at);
                        return false;
                    }
                    const char32_t e = peek();
                    if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
                        hi_builtin = true;
                        ++pos_;
                    } else if (!escaped_char(hi_at, /*in_class=*/true, hi)) {
                        return false;
                    }
                }
                if (builtin != 0 || hi_builtin || hi < c) {
                    err_ = "bad character range " + encode_utf8(p_.substr(item, pos_ - item)) + at(item);
                    return false;
                }
                set.ranges.emplace_back(c, hi);
                continue;
            }
            if (builtin != 0)
                set.builtins.push_back(builtin);
            else
                set.ranges.emplace_back(c, c);
        }
        out.kind = Node::Kind::Cls;
        out.cls = add_class(std::move(set));
        return true;
    }

    int add_class(Regex::ClassSet set) {
        re_.classes_.push_back(std::move(set));
        return static_cast<int>(re_.classes_.size() - 1);
    }

    bool push(Regex::Inst inst) {
        if (re_.prog_.size() >= kMaxProgram) {
            err_ = "the pattern is too large: over " + std::to_string(kMaxProgram) + " steps once its repeats are " +
                   "written out";
            return false;
        }
        re_.prog_.push_back(inst);
        return true;
    }
    int here() const { return static_cast<int>(re_.prog_.size()); }

    bool emit(const Node& n) {
        using Op = Regex::Op;
        switch (n.kind) {
            case Node::Kind::Empty: return true;
            case Node::Kind::Lit: return push({Op::Char, n.c, 0, 0});
            case Node::Kind::Any: return push({Op::Any, 0, 0, 0});
            case Node::Kind::Cls: return push({Op::Class, 0, n.cls, 0});
            case Node::Kind::Bol: return push({Op::Bol, 0, 0, 0});
            case Node::Kind::Eol: return push({Op::Eol, 0, 0, 0});
            case Node::Kind::WordB: return push({Op::WordB, 0, 0, 0});
            case Node::Kind::NotWordB: return push({Op::NotWordB, 0, 0, 0});
            case Node::Kind::Cat:
                for (const Node& k : n.kids)
                    if (!emit(k)) return false;
                return true;
            case Node::Kind::Alt: {
                std::vector<int> jumps;
                for (std::size_t i = 0; i + 1 < n.kids.size(); ++i) {
                    const int split = here();
                    if (!push({Op::Split, 0, split + 1, 0})) return false;
                    if (!emit(n.kids[i])) return false;
                    jumps.push_back(here());
                    if (!push({Op::Jmp, 0, 0, 0})) return false;
                    re_.prog_[static_cast<std::size_t>(split)].y = here();
                }
                if (!emit(n.kids.back())) return false;
                for (const int j : jumps) re_.prog_[static_cast<std::size_t>(j)].x = here();
                return true;
            }
            case Node::Kind::Rep: {
                const Node& kid = n.kids.front();
                for (int i = 0; i < n.min; ++i)
                    if (!emit(kid)) return false;
                if (n.max == -1) {
                    const int loop = here();
                    if (!push({Op::Split, 0, loop + 1, 0})) return false;
                    if (!emit(kid)) return false;
                    if (!push({Op::Jmp, 0, loop, 0})) return false;
                    re_.prog_[static_cast<std::size_t>(loop)].y = here();
                    return true;
                }
                std::vector<int> splits;
                for (int i = n.min; i < n.max; ++i) {
                    splits.push_back(here());
                    if (!push({Op::Split, 0, here() + 1, 0})) return false;
                    if (!emit(kid)) return false;
                }
                for (const int s : splits) re_.prog_[static_cast<std::size_t>(s)].y = here();
                return true;
            }
        }
        return false;
    }

    const std::u32string& p_;
    Regex& re_;
    std::size_t pos_ = 0;
    std::string err_;
};

bool Regex::compile(std::string_view pattern, std::string& why) {
    prog_.clear();
    classes_.clear();
    icase_ = false;
    mark_.clear();
    gen_ = 0;
    const std::u32string p = decode_utf8(pattern);
    Compiler compiler(p, *this);
    if (!compiler.run(why)) {
        prog_.clear();
        return false;
    }
    mark_.assign(prog_.size(), 0);
    return true;
}

bool Regex::in_class(const ClassSet& set, char32_t c) const {
    bool in = false;
    for (const auto& r : set.ranges)
        if (c >= r.first && c <= r.second) {
            in = true;
            break;
        }
    if (!in)
        for (const char b : set.builtins)
            if (builtin_has(b, c)) {
                in = true;
                break;
            }
    return set.negate ? !in : in;
}

bool Regex::matches(const Inst& inst, char32_t c) const {
    switch (inst.op) {
        case Op::Char: return c == inst.c || (icase_ && other_case(c) == inst.c);
        case Op::Any: return c != '\n';
        case Op::Class: {
            const ClassSet& set = classes_[static_cast<std::size_t>(inst.x)];
            if (!icase_) return in_class(set, c);
            const char32_t o = other_case(c);
            // A negated set folds as Python's does: the line's character is outside it in either case.
            if (set.negate) return in_class(set, c) && (o == c || in_class(set, o));
            return in_class(set, c) || (o != c && in_class(set, o));
        }
        case Op::Split: case Op::Jmp: case Op::Bol: case Op::Eol: case Op::WordB: case Op::NotWordB: case Op::Match:
            return false;
    }
    return false;
}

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
            case Op::Bol:
                if (pos == 0) stack_.push_back(at_pc + 1);
                break;
            case Op::Eol:
                if (pos == line.size()) stack_.push_back(at_pc + 1);
                break;
            case Op::WordB: case Op::NotWordB: {
                const bool before = pos > 0 && is_word(line[pos - 1]);
                const bool after = pos < line.size() && is_word(line[pos]);
                if ((before != after) == (inst.op == Op::WordB)) stack_.push_back(at_pc + 1);
                break;
            }
            case Op::Char: case Op::Any: case Op::Class: list.push_back(at_pc); break;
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
        if (b >= 0xC2 && b <= 0xDF) { need = 1; cp = b & 0x1F; }
        else if (b >= 0xE0 && b <= 0xEF) {
            need = 2; cp = b & 0x0F;
            if (b == 0xE0) lo = 0xA0;
            if (b == 0xED) hi = 0x9F;
        } else if (b >= 0xF0 && b <= 0xF4) {
            need = 3; cp = b & 0x07;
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
