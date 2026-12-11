#include "re2_syntax.h"

#include <algorithm>
#include <iterator>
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
        int m = re.rmax;
        if (m == 0) return true;
        if (m < 0) m = re.rmin;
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

// Canonicalized Unicode property names matching Go's regexp/syntax unicodeTable(name):
// special names (Any, Ascii, Assigned, Lc), unicode.Categories, canonical Scripts, and CategoryAliases.
std::string canonicalUnicodeName(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    bool first = true;
    for (unsigned char c : name) {
        if (c == '_' || c == '-' || c == ' ') continue;
        if (first) {
            if (c >= 'a' && c <= 'z') c = static_cast<unsigned char>(c - 'a' + 'A');
            first = false;
        } else if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        out.push_back(static_cast<char>(c));
    }
    return out;
}

bool knownProperty(std::string_view raw_name) {
    static constexpr std::string_view kNames[] = {
        "Adlam", "Ahom", "Any", "Arabic", "Armenian", "Ascii", "Assigned", "Avestan",
        "Balinese", "Bamum", "Batak", "Bengali", "Bhaiksuki", "Bopomofo", "Brahmi", "Braille",
        "Buginese", "Buhid", "C", "Carian", "Casedletter", "Cc", "Cf", "Chakma",
        "Cham", "Cherokee", "Chorasmian", "Closepunctuation", "Cn", "Cntrl", "Co", "Combiningmark",
        "Common", "Connectorpunctuation", "Control", "Coptic", "Cs", "Cuneiform", "Currencysymbol", "Cypriot",
        "Cyrillic", "Dashpunctuation", "Decimalnumber", "Deseret", "Devanagari", "Digit", "Dogra", "Duployan",
        "Elbasan", "Elymaic", "Enclosingmark", "Ethiopic", "Finalpunctuation", "Format", "Georgian", "Glagolitic",
        "Gothic", "Grantha", "Greek", "Gujarati", "Gurmukhi", "Han", "Hangul", "Hanunoo",
        "Hatran", "Hebrew", "Hiragana", "Inherited", "Initialpunctuation", "Javanese", "Kaithi", "Kannada",
        "Katakana", "Kawi", "Kharoshthi", "Khmer", "Khojki", "Khudawadi", "L", "Lao",
        "Latin", "Lc", "Lepcha", "Letter", "Letternumber", "Limbu", "Lineseparator", "Lisu",
        "Ll", "Lm", "Lo", "Lowercaseletter", "Lt", "Lu", "Lycian", "Lydian",
        "M", "Mahajani", "Makasar", "Malayalam", "Mandaic", "Manichaean", "Marchen", "Mark",
        "Mathsymbol", "Mc", "Me", "Medefaidrin", "Miao", "Mn", "Modi", "Modifierletter",
        "Modifiersymbol", "Mongolian", "Mro", "Multani", "Myanmar", "N", "Nabataean", "Nandinagari",
        "Nd", "Newa", "Nko", "Nl", "No", "Nonspacingmark", "Number", "Nushu",
        "Ogham", "Openpunctuation", "Oriya", "Osage", "Osmanya", "Other", "Otherletter", "Othernumber",
        "Otherpunctuation", "Othersymbol", "P", "Palmyrene", "Paragraphseparator", "Pc", "Pd", "Pe",
        "Pf", "Phoenician", "Pi", "Po", "Privateuse", "Ps", "Punct", "Punctuation",
        "Rejang", "Runic", "S", "Samaritan", "Saurashtra", "Sc", "Separator", "Sharada",
        "Shavian", "Siddham", "Sinhala", "Sk", "Sm", "So", "Sogdian", "Soyombo",
        "Spaceseparator", "Spacingmark", "Sundanese", "Surrogate", "Symbol", "Syriac", "Tagalog", "Tagbanwa",
        "Takri", "Tamil", "Tangsa", "Tangut", "Telugu", "Thaana", "Thai", "Tibetan",
        "Tifinagh", "Tirhuta", "Titlecaseletter", "Toto", "Ugaritic", "Unassigned", "Uppercaseletter", "Vai",
        "Vithkuqi", "Wancho", "Yezidi", "Yi", "Z", "Zl", "Zp", "Zs",
    };
    const std::string canon = canonicalUnicodeName(raw_name);
    if (canon.empty()) return false;
    return std::binary_search(std::begin(kNames), std::end(kNames), std::string_view(canon));
}

bool posixName(std::string_view name) {
    static constexpr std::string_view kNames[] = {
        "alnum", "alpha", "ascii", "blank", "cntrl", "digit", "graph", "lower", "print", "punct",
        "space", "upper", "word", "xdigit",
    };
    for (std::string_view known : kNames) {
        if (name == known) return true;
    }
    return false;
}

bool isValidCaptureName(std::string_view name) {
    if (name.empty()) return false;
    for (unsigned char c : name) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool isPerlClassChar(char c) {
    return c == 'd' || c == 'D' || c == 's' || c == 'S' || c == 'w' || c == 'W';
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
        if (i >= s.size()) return fail("error parsing regexp: unexpected end of expression");
        const auto* p = reinterpret_cast<const unsigned char*>(s.data());
        const unsigned char c = p[i];
        if (c < 0x80) {
            cp = c;
            ++i;
            return true;
        }
        int need = 0;
        unsigned v = 0;
        if ((c & 0xE0) == 0xC0) {
            need = 2;
            v = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            need = 3;
            v = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            need = 4;
            v = c & 0x07;
        } else {
            return fail("error parsing regexp: invalid UTF-8");
        }
        if (i + static_cast<std::size_t>(need) > s.size()) {
            return fail("error parsing regexp: invalid UTF-8");
        }
        for (int k = 1; k < need; ++k) {
            const unsigned char cont = p[i + static_cast<std::size_t>(k)];
            if ((cont & 0xC0) != 0x80) return fail("error parsing regexp: invalid UTF-8");
            v = (v << 6) | (cont & 0x3F);
        }
        i += static_cast<std::size_t>(need);
        cp = v;
        return true;
    }

    bool parseInt(int& out) {
        if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
        // Go's parseInt disallows leading zeros (e.g. {01} is literal, not a repeat).
        if (i + 1 < s.size() && s[i] == '0' && s[i + 1] >= '0' && s[i + 1] <= '9') return false;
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
            } else if (max < 0) {
                min = -1;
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
            const std::size_t close = s.find('}', i);
            if (close == std::string_view::npos) {
                return fail("error parsing regexp: invalid character class range");
            }
            std::string_view name = s.substr(i, close - i);
            i = close + 1;
            if (!name.empty() && name[0] == '^') name.remove_prefix(1);
            if (!knownProperty(name)) return fail("error parsing regexp: unknown Unicode property");
            kind = AtomKind::Classy;
            return true;
        }
        unsigned cp = 0;
        if (i >= s.size()) return fail("error parsing regexp: invalid character class range");
        if (!nextCp(cp)) return false;
        if (cp >= 0x80) return fail("error parsing regexp: invalid character class range");
        char c = static_cast<char>(cp);
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (c != 'L' && c != 'M' && c != 'N' && c != 'P' && c != 'S' && c != 'Z' && c != 'C') {
            return fail("error parsing regexp: invalid character class range");
        }
        kind = AtomKind::Classy;
        return true;
    }

    bool parseEscape(bool in_class, AtomKind& kind, unsigned& cp) {
        if (i >= s.size() || s[i] != '\\') return fail("error parsing regexp: trailing backslash at end of expression");
        ++i;
        if (i >= s.size()) return fail("error parsing regexp: trailing backslash at end of expression");
        unsigned c = 0;
        if (!nextCp(c)) return false;
        kind = AtomKind::Rune;
        switch (c) {
            case 'a': cp = 0x07; return true;
            case 'f': cp = 0x0C; return true;
            case 'n': cp = '\n'; return true;
            case 'r': cp = '\r'; return true;
            case 't': cp = '\t'; return true;
            case 'v': cp = 0x0B; return true;
            case 'A':
            case 'B':
            case 'b':
            case 'z':
            case 'd':
            case 'D':
            case 's':
            case 'S':
            case 'w':
            case 'W':
                if (in_class) return fail("error parsing regexp: invalid escape sequence");
                kind = AtomKind::Classy;
                return true;
            case 'p':
            case 'P':
                if (in_class) return fail("error parsing regexp: invalid escape sequence");
                return parseUnicode(kind);
            case 'x': {
                if (i < s.size() && s[i] == '{') {
                    ++i;
                    unsigned v = 0;
                    int digits = 0;
                    bool closed = false;
                    while (i < s.size()) {
                        unsigned h = 0;
                        if (!nextCp(h)) return false;
                        if (h == '}') {
                            closed = true;
                            break;
                        }
                        unsigned d = 0;
                        if (h >= '0' && h <= '9') d = h - '0';
                        else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                        else return fail("error parsing regexp: invalid escape sequence");
                        v = (v << 4) | d;
                        if (v > 0x10FFFFu) return fail("error parsing regexp: invalid escape sequence");
                        ++digits;
                    }
                    if (!closed || digits == 0) {
                        return fail("error parsing regexp: invalid escape sequence");
                    }
                    cp = v;
                    return true;
                }
                unsigned h1 = 0;
                unsigned h2 = 0;
                if (i >= s.size() || !nextCp(h1)) return fail("error parsing regexp: invalid escape sequence");
                if (i >= s.size() || !nextCp(h2)) return fail("error parsing regexp: invalid escape sequence");
                auto hex = [](unsigned h) -> int {
                    if (h >= '0' && h <= '9') return static_cast<int>(h - '0');
                    if (h >= 'a' && h <= 'f') return static_cast<int>(h - 'a' + 10);
                    if (h >= 'A' && h <= 'F') return static_cast<int>(h - 'A' + 10);
                    return -1;
                };
                const int hi = hex(h1);
                const int lo = hex(h2);
                if (hi < 0 || lo < 0) return fail("error parsing regexp: invalid escape sequence");
                cp = static_cast<unsigned>((hi << 4) | lo);
                return true;
            }
            case '1':
            case '2':
            case '3':
            case '4':
            case '5':
            case '6':
            case '7':
                if (i >= s.size() || s[i] < '0' || s[i] > '7') {
                    return fail("error parsing regexp: invalid escape sequence");
                }
                [[fallthrough]];
            case '0': {
                int v = static_cast<int>(c - '0');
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
            case '9':
            case 'C':
            case 'Q':
                return fail("error parsing regexp: invalid escape sequence");
            default: break;
        }
        if (c < 0x80 && !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) {
            cp = c;
            return true;
        }
        return fail("error parsing regexp: invalid escape sequence");
    }

    bool parseClassChar(unsigned& cp) {
        if (i >= s.size()) return fail("error parsing regexp: missing closing ]");
        if (s[i] == '\\') {
            AtomKind kind = AtomKind::Rune;
            return parseEscape(true, kind, cp);
        }
        return nextCp(cp);
    }

    bool parseClass(Node& out) {
        ++i;  // [
        if (i < s.size() && s[i] == '^') ++i;
        bool first = true;
        while (i < s.size()) {
            if (s[i] == ']' && !first) break;
            first = false;
            if (i + 1 < s.size() && s[i] == '[' && s[i + 1] == ':') {
                const std::size_t close = s.find(":]", i + 2);
                if (close != std::string_view::npos) {
                    std::string_view name = s.substr(i + 2, close - (i + 2));
                    if (!name.empty() && name[0] == '^') name.remove_prefix(1);
                    if (!posixName(name)) return fail("error parsing regexp: invalid character class range");
                    i = close + 2;
                    continue;
                }
            }
            if (i + 1 < s.size() && s[i] == '\\' && (s[i + 1] == 'p' || s[i + 1] == 'P')) {
                i += 2;
                AtomKind kind = AtomKind::Classy;
                if (!parseUnicode(kind)) return false;
                continue;
            }
            if (i + 1 < s.size() && s[i] == '\\' && isPerlClassChar(s[i + 1])) {
                i += 2;
                continue;
            }
            unsigned cp = 0;
            if (!parseClassChar(cp)) return false;
            if (i + 1 < s.size() && s[i] == '-' && s[i + 1] != ']') {
                ++i;
                unsigned cp2 = 0;
                if (!parseClassChar(cp2)) return false;
                if (cp > cp2) {
                    return fail("error parsing regexp: invalid character class range");
                }
            }
        }
        if (i >= s.size() || s[i] != ']') return fail("error parsing regexp: missing closing ]");
        ++i;
        out = Node{};
        return true;
    }

    bool parseAlt(Node& out);
    bool parseConcat(Node& out);
    bool parseAtom(Node& out);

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
            } else if (s[i] == 'P' && i + 2 < s.size() && s[i + 1] == '<') {
                const std::size_t end = s.find('>', i + 2);
                if (end == std::string_view::npos) {
                    ok = fail("error parsing regexp: invalid named capture");
                } else {
                    const std::string_view name = s.substr(i + 2, end - (i + 2));
                    if (!isValidCaptureName(name)) {
                        ok = fail("error parsing regexp: invalid named capture");
                    } else {
                        i = end + 1;
                        ok = parseAlt(out);
                    }
                }
            } else if (s[i] == '<' && i + 1 < s.size()) {
                const std::size_t end = s.find('>', i + 1);
                if (end == std::string_view::npos) {
                    ok = fail("error parsing regexp: invalid named capture");
                } else {
                    const std::string_view name = s.substr(i + 1, end - (i + 1));
                    if (!isValidCaptureName(name)) {
                        ok = fail("error parsing regexp: invalid named capture");
                    } else {
                        i = end + 1;
                        ok = parseAlt(out);
                    }
                }
            } else {
                bool neg = false;
                bool saw_after_dash = false;
                while (ok && i < s.size() && s[i] != ':' && s[i] != ')') {
                    unsigned f = 0;
                    if (!nextCp(f)) {
                        ok = false;
                        break;
                    }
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
                        if (neg) saw_after_dash = true;
                    } else {
                        ok = fail("error parsing regexp: invalid or unsupported Perl syntax");
                    }
                }
                if (ok && (i >= s.size() || (neg && !saw_after_dash))) {
                    ok = fail("error parsing regexp: invalid or unsupported Perl syntax");
                }
                if (ok && s[i] == ':') {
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
        std::size_t count = 0;
        while (i < s.size()) {
            if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'E') {
                i += 2;
                break;
            }
            unsigned cp = 0;
            if (!nextCp(cp)) return false;
            ++count;
        }
        if (count == 0) out.flags_only = true;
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
    bool have_atom = false;
    bool last_had_quant = false;
    Node last_atom;
    while (i < s.size() && s[i] != '|' && s[i] != ')') {
        const char c = s[i];
        bool is_quant = (c == '*' || c == '+' || c == '?');
        int brace_min = 0;
        int brace_max = -1;
        bool is_brace_quant = false;
        if (c == '{') {
            const Brace brace = parseBrace(brace_min, brace_max);
            if (brace == Brace::Bad) return false;
            if (brace == Brace::Yes) {
                is_quant = true;
                is_brace_quant = true;
            }
        }
        if (is_quant) {
            if (!have_atom) return fail("error parsing regexp: missing argument to repetition operator");
            if (last_had_quant) return fail("error parsing regexp: invalid nested repetition operator");
            if (!is_brace_quant) ++i;
            if (i < s.size() && s[i] == '?') ++i;
            if (is_brace_quant) {
                Node rep;
                rep.counted = true;
                rep.rmin = brace_min;
                rep.rmax = brace_max;
                rep.kids.push_back(std::move(last_atom));
                if ((brace_min >= 2 || brace_max >= 2) && !repeatOk(rep, 1000)) {
                    return fail("error parsing regexp: invalid repeat count");
                }
                last_atom = std::move(rep);
            }
            last_had_quant = true;
            continue;
        }

        Node atom;
        if (!parseAtom(atom)) return false;
        if (atom.flags_only) {
            last_had_quant = false;
            continue;
        }
        if (have_atom) cat.kids.push_back(std::move(last_atom));
        last_atom = std::move(atom);
        have_atom = true;
        last_had_quant = false;
    }
    if (have_atom) cat.kids.push_back(std::move(last_atom));
    out = std::move(cat);
    return err.empty();
}

bool Parser::parseAtom(Node& out) {
    if (i >= s.size()) return fail("error parsing regexp: unexpected end of expression");
    const char c = s[i];
    if (c == '{') {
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

}  // namespace

std::string re2Refusal(std::string_view pattern) {
    if (!utf8Ok(pattern)) return "error parsing regexp: invalid UTF-8";
    if (pattern.size() > (1u << 20)) return "error parsing regexp: expression too large";
    Parser p;
    p.s = pattern;
    Node root;
    if (!p.parseAlt(root)) return p.err.empty() ? std::string("error parsing regexp") : p.err;
    if (p.i < p.s.size()) {
        if (p.s[p.i] == ')') return "error parsing regexp: unexpected )";
        return "error parsing regexp: unconsumed input";
    }
    return {};
}

}  // namespace nexus::schemacheck
