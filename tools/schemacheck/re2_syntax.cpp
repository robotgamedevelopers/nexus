#include "re2_syntax.h"

#include <string>
#include <vector>

namespace nexus::schemacheck {
namespace {

struct Node {
    bool counted = false;
    bool flags_only = false;
    int rmin = 0;
    int rmax = -1;
    std::vector<Node> kids;
};

enum class AtomKind { Rune, Classy };

bool repeatOk(const Node& re, int budget) {
    if (re.counted) {
        const int m = re.rmax < 0 ? re.rmin : re.rmax;
        if (m > budget) return false;
        if (m > 0) budget /= m;
    }
    for (const Node& kid : re.kids) {
        if (!repeatOk(kid, budget)) return false;
    }
    return true;
}

bool utf8Ok(std::string_view s) {
    const auto* p = reinterpret_cast<const unsigned char*>(s.data());
    const std::size_t n = s.size();
    for (std::size_t i = 0; i < n;) {
        const unsigned char c = p[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        int need = 0;
        unsigned cp = 0;
        if ((c & 0xE0) == 0xC0) {
            need = 2;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            need = 3;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            need = 4;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + static_cast<std::size_t>(need) > n) return false;
        for (int k = 1; k < need; ++k) {
            if ((p[i + static_cast<std::size_t>(k)] & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (p[i + static_cast<std::size_t>(k)] & 0x3F);
        }
        if (need == 2 && cp < 0x80) return false;
        if (need == 3 && cp < 0x800) return false;
        if (need == 4 && cp < 0x10000) return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += static_cast<std::size_t>(need);
    }
    return true;
}

bool knownProperty(std::string_view name) {
    static const char* kNames[] = {
        "ASCII", "Any", "Arabic", "Assigned", "C", "Cc", "Cf", "Cn", "Co", "Common", "Cs",
        "Cyrillic", "Greek", "Han", "Hangul", "Hebrew", "Hiragana", "Inherited", "Katakana",
        "L", "Latin", "Ll", "Lm", "Lo", "Lt", "Lu",
        "M", "Mc", "Me", "Mn",
        "N", "Nd", "Nl", "No",
        "P", "Pc", "Pd", "Pe", "Pf", "Pi", "Po", "Ps",
        "S", "Sc", "Sk", "Sm", "So",
        "Z", "Zl", "Zp", "Zs",
    };
    for (const char* known : kNames) {
        if (name == known) return true;
    }
    return false;
}

bool posixName(std::string_view name) {
    static const char* kNames[] = {
        "alnum", "alpha", "ascii", "blank", "cntrl", "digit", "graph", "lower", "print", "punct",
        "space", "upper", "word", "xdigit",
    };
    for (const char* known : kNames) {
        if (name == known) return true;
    }
    return false;
}

enum class Brace { No, Bad, Yes };

struct Parser {
    std::string_view s;
    std::size_t i = 0;
    int depth = 0;
    std::string err;

    bool fail(std::string message) {
        if (err.empty()) err = std::move(message);
        return false;
    }

    bool nextCp(unsigned& cp) {
        const auto* p = reinterpret_cast<const unsigned char*>(s.data());
        const unsigned char c = p[i];
        if (c < 0x80) {
            cp = c;
            ++i;
            return true;
        }
        int need = (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        unsigned v = c & (need == 2 ? 0x1F : need == 3 ? 0x0F : 0x07);
        for (int k = 1; k < need; ++k) v = (v << 6) | (p[i + static_cast<std::size_t>(k)] & 0x3F);
        i += static_cast<std::size_t>(need);
        cp = v;
        return true;
    }

    bool parseInt(int& out) {
        if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
        long v = 0;
        bool big = false;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            v = v * 10 + (s[i] - '0');
            if (v > 100000) big = true;
            ++i;
        }
        out = big ? -1 : static_cast<int>(v);
        return true;
    }

    Brace parseBrace(int& min, int& max) {
        const std::size_t save = i;
        auto no = [&]() {
            i = save;
            return Brace::No;
        };
        if (i >= s.size() || s[i] != '{') return Brace::No;
        ++i;
        if (!parseInt(min)) return no();
        if (i >= s.size()) return no();
        if (s[i] != ',') {
            max = min;
        } else {
            ++i;
            if (i >= s.size()) return no();
            if (s[i] == '}') {
                max = -1;
            } else if (!parseInt(max)) {
                return no();
            }
        }
        if (i >= s.size() || s[i] != '}') return no();
        ++i;
        if (min < 0 || min > 1000 || (max >= 0 && (max > 1000 || min > max))) {
            fail("error parsing regexp: invalid repeat count");
            return Brace::Bad;
        }
        return Brace::Yes;
    }

    bool parseUnicode(AtomKind& kind) {
        if (i < s.size() && s[i] == '{') {
            ++i;
            const std::size_t start = i;
            while (i < s.size() && ((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') ||
                                    (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) {
                ++i;
            }
            if (i == start || i >= s.size() || s[i] != '}') return fail("error parsing regexp: invalid escape sequence");
            const std::string_view name = s.substr(start, i - start);
            ++i;
            if (!knownProperty(name)) return fail("error parsing regexp: unknown Unicode property");
            kind = AtomKind::Classy;
            return true;
        }
        if (i >= s.size()) return fail("error parsing regexp: invalid escape sequence");
        const char c = s[i];
        if (c != 'L' && c != 'M' && c != 'N' && c != 'P' && c != 'S' && c != 'Z' && c != 'C') {
            return fail("error parsing regexp: invalid escape sequence");
        }
        ++i;
        kind = AtomKind::Classy;
        return true;
    }

    bool parseEscape(bool in_class, AtomKind& kind, unsigned& cp) {
        if (i >= s.size() || s[i] != '\\') return fail("error parsing regexp: trailing backslash at end of expression");
        ++i;
        if (i >= s.size()) return fail("error parsing regexp: trailing backslash at end of expression");
        const char c = s[i++];
        kind = AtomKind::Rune;
        switch (c) {
            case 'a': cp = 0x07; return true;
            case 'f': cp = 0x0C; return true;
            case 'n': cp = '\n'; return true;
            case 'r': cp = '\r'; return true;
            case 't': cp = '\t'; return true;
            case 'v': cp = 0x0B; return true;
            case 'b':
                if (in_class) {
                    cp = 0x08;
                    return true;
                }
                kind = AtomKind::Classy;
                return true;
            case 'A':
            case 'B':
            case 'z':
                if (in_class) return fail("error parsing regexp: invalid escape sequence");
                kind = AtomKind::Classy;
                return true;
            case 'd':
            case 'D':
            case 's':
            case 'S':
            case 'w':
            case 'W': kind = AtomKind::Classy; return true;
            case 'p':
            case 'P': return parseUnicode(kind);
            case 'x': {
                if (i < s.size() && s[i] == '{') {
                    ++i;
                    unsigned v = 0;
                    int digits = 0;
                    while (i < s.size() && digits < 6) {
                        const char h = s[i];
                        unsigned d = 0;
                        if (h >= '0' && h <= '9') d = static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') d = static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') d = static_cast<unsigned>(h - 'A' + 10);
                        else break;
                        v = (v << 4) | d;
                        ++i;
                        ++digits;
                    }
                    if (digits == 0 || i >= s.size() || s[i] != '}' || v > 0x10FFFF) {
                        return fail("error parsing regexp: invalid escape sequence");
                    }
                    ++i;
                    cp = v;
                    return true;
                }
                if (i + 1 >= s.size()) return fail("error parsing regexp: invalid escape sequence");
                auto hex = [](char h) -> int {
                    if (h >= '0' && h <= '9') return h - '0';
                    if (h >= 'a' && h <= 'f') return h - 'a' + 10;
                    if (h >= 'A' && h <= 'F') return h - 'A' + 10;
                    return -1;
                };
                const int hi = hex(s[i]);
                const int lo = hex(s[i + 1]);
                if (hi < 0 || lo < 0) return fail("error parsing regexp: invalid escape sequence");
                i += 2;
                cp = static_cast<unsigned>((hi << 4) | lo);
                return true;
            }
            case '0':
            case '1':
            case '2':
            case '3':
            case '4':
            case '5':
            case '6':
            case '7': {
                if (!in_class && c != '0') return fail("error parsing regexp: invalid escape sequence");
                int v = c - '0';
                int digits = 1;
                while (digits < 3 && i < s.size() && s[i] >= '0' && s[i] <= '7') {
                    v = v * 8 + (s[i] - '0');
                    ++i;
                    ++digits;
                }
                cp = static_cast<unsigned>(v);
                return true;
            }
            case '8':
            case '9': return fail("error parsing regexp: invalid escape sequence");
            case 'Q': return fail("error parsing regexp: invalid escape sequence");
            default: break;
        }
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
            return fail("error parsing regexp: invalid escape sequence");
        }
        cp = static_cast<unsigned char>(c);
        return true;
    }

    bool parseClassAtom(AtomKind& kind, unsigned& cp) {
        if (i + 3 < s.size() && s[i] == '[' && s[i + 1] == ':') {
            std::size_t k = i + 2;
            if (k < s.size() && s[k] == '^') ++k;
            const std::size_t start = k;
            while (k < s.size() && ((s[k] >= 'a' && s[k] <= 'z') || (s[k] >= 'A' && s[k] <= 'Z'))) ++k;
            if (k > start && k + 1 < s.size() && s[k] == ':' && s[k + 1] == ']') {
                const std::string_view name = s.substr(start, k - start);
                if (!posixName(name)) return fail("error parsing regexp: invalid POSIX class");
                i = k + 2;
                kind = AtomKind::Classy;
                return true;
            }
        }
        if (s[i] == '\\') return parseEscape(true, kind, cp);
        kind = AtomKind::Rune;
        return nextCp(cp);
    }

    bool parseClass(Node& out) {
        ++i;  // [
        if (i < s.size() && s[i] == '^') ++i;
        bool first = true;
        while (i < s.size()) {
            if (s[i] == ']' && !first) break;
            first = false;
            AtomKind kind = AtomKind::Rune;
            unsigned cp = 0;
            if (!parseClassAtom(kind, cp)) return false;
            if (i < s.size() && s[i] == '-' && i + 1 < s.size() && s[i + 1] != ']') {
                ++i;
                AtomKind kind2 = AtomKind::Rune;
                unsigned cp2 = 0;
                if (!parseClassAtom(kind2, cp2)) return false;
                if (kind != AtomKind::Rune || kind2 != AtomKind::Rune || cp > cp2) {
                    return fail("error parsing regexp: invalid character class range");
                }
            }
        }
        if (i >= s.size() || s[i] != ']') return fail("error parsing regexp: missing closing ]");
        ++i;
        out = Node{};
        return true;
    }

    bool parseName(std::string& name) {
        const std::size_t start = i;
        if (i >= s.size() || !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || s[i] == '_')) {
            return fail("error parsing regexp: invalid capture name");
        }
        ++i;
        while (i < s.size() && ((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') ||
                                (s[i] >= '0' && s[i] <= '9') || s[i] == '_')) {
            ++i;
        }
        if (i >= s.size() || s[i] != '>') return fail("error parsing regexp: invalid capture name");
        name.assign(s.substr(start, i - start));
        ++i;
        return true;
    }

    bool parseAlt(Node& out);
    bool parseConcat(Node& out);
    bool parseAtom(Node& out);
    bool applyQuant(Node& atom);

    bool parseGroup(Node& out) {
        ++i;
        if (++depth > 1000) return fail("error parsing regexp: expression nests too deeply");
        bool ok = true;
        if (i < s.size() && s[i] == '?') {
            ++i;
            if (i >= s.size()) {
                ok = fail("error parsing regexp: missing closing )");
            } else if (s[i] == ':') {
                ++i;
                ok = parseAlt(out);
            } else if (s[i] == 'P') {
                ++i;
                if (i >= s.size() || s[i] != '<') ok = fail("error parsing regexp: invalid or unsupported Perl syntax: `(?P`");
                else {
                    ++i;
                    std::string name;
                    ok = parseName(name) && parseAlt(out);
                }
            } else if (s[i] == '<') {
                ++i;
                if (i < s.size() && (s[i] == '=' || s[i] == '!')) {
                    ok = fail("error parsing regexp: invalid or unsupported Perl syntax: `(?<`");
                } else {
                    std::string name;
                    ok = parseName(name) && parseAlt(out);
                }
            } else if (s[i] == '=' || s[i] == '!') {
                ok = fail(std::string("error parsing regexp: invalid or unsupported Perl syntax: `(?") + s[i]);
            } else if (s[i] == '>') {
                ok = fail("error parsing regexp: invalid or unsupported Perl syntax: `(?>`");
            } else {
                bool saw = false;
                bool neg = false;
                bool saw_after_dash = false;
                while (ok && i < s.size() && s[i] != ':' && s[i] != ')') {
                    const char f = s[i++];
                    if (f == '-') {
                        if (neg) {
                            ok = fail("error parsing regexp: invalid or unsupported Perl syntax");
                            break;
                        }
                        neg = true;
                        saw_after_dash = false;
                        continue;
                    }
                    if (f == 'i' || f == 'm' || f == 's' || f == 'U') {
                        saw = true;
                        if (neg) saw_after_dash = true;
                    } else {
                        ok = fail("error parsing regexp: invalid or unsupported Perl syntax");
                    }
                }
                if (ok && (!saw || (neg && !saw_after_dash))) {
                    ok = fail("error parsing regexp: invalid or unsupported Perl syntax");
                }
                if (ok && i < s.size() && s[i] == ':') {
                    ++i;
                    ok = parseAlt(out);
                } else if (ok) {
                    out = Node{};
                    out.flags_only = true;
                }
            }
        } else {
            ok = parseAlt(out);
        }
        if (!ok) {
            --depth;
            return false;
        }
        if (i >= s.size() || s[i] != ')') {
            --depth;
            return fail("error parsing regexp: missing closing )");
        }
        ++i;
        --depth;
        return true;
    }

    bool parseQuote(Node& out) {
        i += 2;  // \Q
        out = Node{};
        while (i < s.size()) {
            if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'E') {
                i += 2;
                break;
            }
            unsigned cp = 0;
            if (!nextCp(cp)) return false;
            out.kids.push_back(Node{});
        }
        return true;
    }
};

bool Parser::parseAlt(Node& out) {
    Node alt;
    while (true) {
        Node branch;
        if (!parseConcat(branch)) return false;
        alt.kids.push_back(std::move(branch));
        if (i < s.size() && s[i] == '|') {
            ++i;
            continue;
        }
        break;
    }
    out = std::move(alt);
    return err.empty();
}

bool Parser::parseConcat(Node& out) {
    Node cat;
    while (i < s.size() && s[i] != '|' && s[i] != ')') {
        Node atom;
        if (!parseAtom(atom)) return false;
        if (!applyQuant(atom)) return false;
        cat.kids.push_back(std::move(atom));
    }
    out = std::move(cat);
    return err.empty();
}

bool Parser::parseAtom(Node& out) {
    if (i >= s.size()) return fail("error parsing regexp: missing argument to repetition operator");
    const char c = s[i];
    if (c == '*' || c == '+' || c == '?') return fail("error parsing regexp: missing argument to repetition operator");
    if (c == '{') {
        int min = 0;
        int max = -1;
        const Brace brace = parseBrace(min, max);
        if (brace == Brace::Bad) return false;
        if (brace == Brace::Yes) return fail("error parsing regexp: missing argument to repetition operator");
        ++i;
        out = Node{};
        return true;
    }
    if (c == '^' || c == '$' || c == '.') {
        ++i;
        out = Node{};
        return true;
    }
    if (c == '[') return parseClass(out);
    if (c == '(') return parseGroup(out);
    if (c == '\\') {
        if (i + 1 < s.size() && s[i + 1] == 'Q') return parseQuote(out);
        AtomKind kind = AtomKind::Rune;
        unsigned cp = 0;
        if (!parseEscape(false, kind, cp)) return false;
        out = Node{};
        return true;
    }
    unsigned cp = 0;
    if (!nextCp(cp)) return false;
    out = Node{};
    return true;
}

bool Parser::applyQuant(Node& atom) {
    if (i >= s.size()) return true;
    if ((s[i] == '*' || s[i] == '+' || s[i] == '?') && i + 1 < s.size() && s[i + 1] == '+') {
        return fail("error parsing regexp: invalid or unsupported Perl syntax: possessive quantifier");
    }
    bool counted = false;
    int min = 0;
    int max = -1;
    auto checkRepeatable = [&]() -> bool {
        if (atom.flags_only) return fail("error parsing regexp: missing argument to repetition operator");
        return true;
    };
    if (s[i] == '*') {
        if (!checkRepeatable()) return false;
        min = 0;
        max = -1;
        ++i;
    } else if (s[i] == '+') {
        if (!checkRepeatable()) return false;
        min = 1;
        max = -1;
        ++i;
    } else if (s[i] == '?') {
        if (!checkRepeatable()) return false;
        min = 0;
        max = 1;
        ++i;
    } else if (s[i] == '{') {
        const Brace brace = parseBrace(min, max);
        if (brace == Brace::No) return true;
        if (brace == Brace::Bad) return false;
        if (!checkRepeatable()) return false;
        counted = true;
    } else {
        return true;
    }
    if (i < s.size() && s[i] == '?') ++i;
    if (i < s.size() && s[i] == '+') return fail("error parsing regexp: invalid or unsupported Perl syntax: possessive quantifier");
    if (i < s.size() && (s[i] == '*' || s[i] == '+' || s[i] == '?')) {
        return fail("error parsing regexp: invalid nested repetition operator");
    }
    if (i < s.size() && s[i] == '{') {
        const std::size_t save = i;
        int min2 = 0;
        int max2 = -1;
        const Brace brace = parseBrace(min2, max2);
        if (brace == Brace::Yes) return fail("error parsing regexp: invalid nested repetition operator");
        if (brace == Brace::Bad) return false;
        i = save;
    }
    if (!counted) return true;
    Node rep;
    rep.counted = true;
    rep.rmin = min;
    rep.rmax = max;
    rep.kids.push_back(std::move(atom));
    if ((min >= 2 || max >= 2) && !repeatOk(rep, 1000)) return fail("error parsing regexp: invalid repeat count");
    atom = std::move(rep);
    return true;
}

}  // namespace

std::string re2Refusal(std::string_view pattern) {
    if (!utf8Ok(pattern)) return "error parsing regexp: invalid UTF-8";
    if (pattern.size() > (1u << 20)) return "error parsing regexp: expression too large";
    Parser p;
    p.s = pattern;
    Node root;
    if (!p.parseAlt(root)) return p.err.empty() ? std::string("error parsing regexp") : p.err;
    if (p.i != p.s.size()) {
        if (p.s[p.i] == ')') return "error parsing regexp: unexpected )";
        return "error parsing regexp: unconsumed input";
    }
    return {};
}

}  // namespace nexus::schemacheck
