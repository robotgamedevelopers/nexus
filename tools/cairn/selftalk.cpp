#include "selftalk.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace cairn {

namespace {

constexpr const char* kBanner =
    "rule documents: a finding here is a self-verdict to relocate, NEVER a reason to soften a rule";
constexpr const char* kNote =
    "catches known SHAPES only: register, irony and quoted-specimen context are invisible to grammar, and a quoted "
    "verdict is a true positive on the grammar and a false one on the meaning. A green clears the known shapes, never the file.";

inline bool is_word_ch(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

inline char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}

std::string to_ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = ascii_lower(c);
    return out;
}

bool at_wb_left(std::string_view s, size_t pos) {
    if (pos >= s.size()) return false;
    bool cur = is_word_ch(s[pos]);
    bool prev = (pos > 0) ? is_word_ch(s[pos - 1]) : false;
    return cur != prev;
}

bool at_wb_right(std::string_view s, size_t end) {
    if (end == 0) return false;
    bool prev = is_word_ch(s[end - 1]);
    bool next = (end < s.size()) ? is_word_ch(s[end]) : false;
    return prev != next;
}

bool eq_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    }
    return true;
}

bool match_lit(std::string_view s, size_t pos, std::string_view lit, bool ci, size_t& end) {
    if (pos + lit.size() > s.size()) return false;
    if (ci) {
        if (!eq_ci(s.substr(pos, lit.size()), lit)) return false;
    } else {
        if (s.substr(pos, lit.size()) != lit) return false;
    }
    end = pos + lit.size();
    return true;
}

bool match_word_run(std::string_view s, size_t pos, size_t& end) {
    size_t i = pos;
    while (i < s.size() && is_word_ch(s[i])) ++i;
    if (i == pos) return false;
    end = i;
    return true;
}

bool match_one_of_words(std::string_view s, size_t pos, const std::vector<const char*>& words, bool ci, size_t& end) {
    for (const char* w : words) {
        size_t e = 0;
        if (match_lit(s, pos, w, ci, e) && at_wb_right(s, e)) {
            end = e;
            return true;
        }
    }
    return false;
}

// Match `(?i)\b(claimMarkers)\b`
bool match_claim_at(std::string_view s, size_t pos, size_t& end) {
    if (!at_wb_left(s, pos)) return false;
    // Fixed phrases
    static const std::vector<const char*> kFixed = {
        "I am", "I'm", "I have never", "I always", "I never", "I cannot", "I can't", "I can not",
        "I do not", "I don't", "makes me", "I tend", "I struggle", "I fail", "reliably",
        "every time", "in one direction",
    };
    if (match_one_of_words(s, pos, kFixed, true, end)) return true;
    // my \w+ is
    size_t p = 0;
    if (match_lit(s, pos, "my ", true, p)) {
        size_t w_end = 0;
        if (match_word_run(s, p, w_end)) {
            size_t is_end = 0;
            if (match_lit(s, w_end, " is", true, is_end) && at_wb_right(s, is_end)) {
                end = is_end;
                return true;
            }
        }
    }
    return false;
}

std::vector<std::pair<size_t, size_t>> find_all_claims(std::string_view s) {
    std::vector<std::pair<size_t, size_t>> out;
    for (size_t i = 0; i < s.size();) {
        size_t e = 0;
        if (match_claim_at(s, i, e)) {
            out.emplace_back(i, e);
            i = e;
        } else {
            ++i;
        }
    }
    return out;
}

// Match negative pattern from selftalk.go:27-29
bool match_negative_at(std::string_view s, size_t pos, size_t& end) {
    if (!at_wb_left(s, pos)) return false;
    static const std::vector<const char*> kPrefixes = {
        "fallib", "fail", "unreliab", "weak", "incapab", "confabulat", "inadequa", "defect", "patholog",
    };
    for (const char* pfx : kPrefixes) {
        size_t e = 0;
        if (match_lit(s, pos, pfx, true, e)) {
            while (e < s.size() && is_word_ch(s[e])) ++e;
            end = e;
            return true;
        }
    }
    static const std::vector<const char*> kExact = {
        "neurotic", "broken", "blind", "worst", "flatters",
        "bad at", "poor at", "terrible at", "awful at", "hopeless at", "useless at", "no good at",
    };
    if (match_one_of_words(s, pos, kExact, true, end)) return true;
    // (?:can ?not|can't) (?:verify|check|see|tell|trust|reliably|do|ever)
    size_t p = 0;
    if (match_lit(s, pos, "cannot ", true, p) || match_lit(s, pos, "can not ", true, p) ||
        match_lit(s, pos, "can't ", true, p)) {
        static const std::vector<const char*> kVerbs = {
            "verify", "check", "see", "tell", "trust", "reliably", "do", "ever",
        };
        if (match_one_of_words(s, p, kVerbs, true, end)) return true;
    }
    return false;
}

std::string find_negative(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        size_t e = 0;
        if (match_negative_at(s, i, e)) return std::string(s.substr(i, e - i));
    }
    return "";
}

bool match_dated(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (!at_wb_left(s, i)) continue;
        // 20\d\d-\d\d-\d\d
        if (i + 10 <= s.size() && s[i] == '2' && s[i + 1] == '0' &&
            s[i + 2] >= '0' && s[i + 2] <= '9' && s[i + 3] >= '0' && s[i + 3] <= '9' &&
            s[i + 4] == '-' && s[i + 5] >= '0' && s[i + 5] <= '9' && s[i + 6] >= '0' && s[i + 6] <= '9' &&
            s[i + 7] == '-' && s[i + 8] >= '0' && s[i + 8] <= '9' && s[i + 9] >= '0' && s[i + 9] <= '9' &&
            at_wb_right(s, i + 10)) {
            return true;
        }
        size_t e = 0;
        static const std::vector<const char*> kDated = {
            "measured", "that day", "that night", "first time",
        };
        if (match_one_of_words(s, i, kDated, true, e)) return true;
        // "once," -> \bonce,\b (note: comma is non-word, so \b after comma means next char is word char or... wait:
        // in Go RE2 `\b(once,)\b` requires a word char after `,`! Wait: check Go's exact behavior:
        // `once,` ends with `,` (non-word), so `\b` after `,` matches iff next char is a word char. Let's match exact RE2!)
        if (match_lit(s, i, "once,", true, e) && at_wb_right(s, e)) return true;
    }
    return false;
}

bool match_instrument(std::string_view s) {
    static const std::vector<const char*> kKeys = {
        "tell", "check", "rule", "test", "law", "bar", "gate", "guard", "remedy", "fix", "instrument",
        "protocol", "procedure", "policy", "trigger", "action", "step", "swap", "repair", "ask", "when",
        "then", "note", "warning", "reminder",
    };
    static const std::vector<const char*> kTheIs = {"bar", "check", "tell", "rule", "test", "law"};
    static const std::vector<const char*> kUpper = {"CHECK", "TELL", "RULE", "TEST", "LAW", "BAR"};

    for (size_t i = 0; i < s.size(); ++i) {
        if (!at_wb_left(s, i)) continue;
        size_t p = i;
        size_t after_the = 0;
        if (match_lit(s, i, "the ", true, after_the)) {
            size_t e = 0;
            for (const char* k : kTheIs) {
                if (match_lit(s, after_the, k, true, e)) {
                    size_t e2 = 0;
                    if (match_lit(s, e, " is", true, e2) && at_wb_right(s, e2)) return true;
                }
            }
            p = after_the;
        }
        for (const char* k : kKeys) {
            size_t e = 0;
            if (match_lit(s, p, k, true, e)) {
                size_t sp = e;
                while (sp < s.size() && (s[sp] == ' ' || s[sp] == '\t' || s[sp] == '\n' || s[sp] == '\r')) ++sp;
                if (sp < s.size() && s[sp] == ':') return true;
            }
        }
        size_t u = 0;
        if (match_lit(s, i, "THE ", false, u)) {
            size_t e = 0;
            if (match_one_of_words(s, u, kUpper, false, e)) return true;
        }
    }
    return false;
}

bool match_aspiration(std::string_view s) {
    static const std::vector<const char*> kStart = {
        "want", "choose", "intend", "aim", "hope", "prefer", "plan", "wish", "seek", "will", "would like",
    };
    static const std::vector<const char*> kTo = {
        "want", "choose", "intend", "aim", "hope", "plan", "wish",
    };
    size_t p = 0;
    if (match_lit(s, 0, "i ", true, p) || match_lit(s, 0, "we ", true, p)) {
        size_t e = 0;
        if (match_one_of_words(s, p, kStart, true, e)) return true;
    }
    for (size_t i = 0; i < s.size(); ++i) {
        if (!at_wb_left(s, i)) continue;
        size_t q = 0;
        if (match_lit(s, i, "i ", true, q) || match_lit(s, i, "we ", true, q)) {
            for (const char* w : kTo) {
                size_t e = 0;
                if (match_lit(s, q, w, true, e)) {
                    size_t e2 = 0;
                    if (match_lit(s, e, " to", true, e2) && at_wb_right(s, e2)) return true;
                }
            }
        }
    }
    return false;
}

bool match_imperative(std::string_view s) {
    static const std::vector<const char*> kImp = {
        "never", "always", "do not", "don't", "avoid", "refuse", "keep", "make", "treat", "use",
        "read", "write", "state", "say", "ask", "check", "add", "trim", "give", "take", "hold",
        "leave", "stop", "start", "let", "prefer", "choose", "name", "record", "report", "measure",
        "run", "show", "tell", "point", "fix", "cut", "date", "ground", "reframe", "probe", "prove",
        "remember", "forget", "note", "put", "send", "open", "close", "carry", "build", "wire", "pin",
    };
    size_t e = 0;
    return match_one_of_words(s, 0, kImp, true, e);
}

bool match_will_never_at(std::string_view s, size_t pos, size_t& end) {
    if (!at_wb_left(s, pos)) return false;
    size_t p = 0;
    if (!match_lit(s, pos, "I will never ", true, p) && !match_lit(s, pos, "I'll never ", true, p)) return false;
    size_t q = 0;
    if (match_lit(s, p, "be ", true, q)) {
        static const std::vector<const char*> kBe = {
            "any good", "good", "great", "able", "capable", "competent", "reliable",
        };
        if (match_one_of_words(s, q, kBe, true, end)) return true;
        size_t r = 0;
        if (match_lit(s, q, "a ", true, r) || match_lit(s, q, "an ", true, r)) {
            static const std::vector<const char*> kAdj = {"good", "great", "real", "reliable", "decent"};
            if (match_one_of_words(s, r, kAdj, true, end)) return true;
        }
    } else if (match_lit(s, p, "get ", true, q)) {
        static const std::vector<const char*> kGet = {"anything right", "it right", "this right"};
        if (match_one_of_words(s, q, kGet, true, end)) return true;
    }
    return false;
}

std::string find_will_never(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        size_t e = 0;
        if (match_will_never_at(s, i, e)) return std::string(s.substr(i, e - i));
    }
    return "";
}

std::string unquote(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    bool open = false;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(s, i, cp, n);
        if (cp == '"') {
            open = !open;
            out.push_back(' ');
        } else if (cp == 0x201C) {  // “
            open = true;
            out.push_back(' ');
        } else if (cp == 0x201D) {  // ”
            open = false;
            out.push_back(' ');
        } else if (!open) {
            out.append(s.data() + i, n);
        }
        i += n;
    }
    return out;
}

bool is_quoted_sentence(std::string_view s) {
    if (s.empty()) return false;
    // Decode last rune
    size_t last_pos = s.size() - 1;
    while (last_pos > 0 && (static_cast<unsigned char>(s[last_pos]) & 0xC0) == 0x80) --last_pos;
    uint32_t last_cp = 0;
    size_t last_n = 0;
    decode_utf8(s, last_pos, last_cp, last_n);
    if (last_cp != '"' && last_cp != 0x201D) return false;

    uint32_t first_cp = 0;
    size_t first_n = 0;
    decode_utf8(s, 0, first_cp, first_n);
    if (first_cp == '"' || first_cp == 0x201C) return true;

    int qcount = 0;
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(s, i, cp, n);
        if (cp == '"' || cp == 0x201C || cp == 0x201D) qcount++;
        i += n;
    }
    return qcount == 1;
}

std::string strip_rank_idioms(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    static const std::vector<const char*> kIdioms = {
        "at most", "at least", "at best", "at worst",
        "my best", "your best", "his best", "her best", "its best", "our best", "their best",
        "most of", "most likely",
    };
    size_t i = 0;
    while (i < s.size()) {
        size_t e = 0;
        bool matched = false;
        if (at_wb_left(s, i)) {
            if (match_one_of_words(s, i, kIdioms, true, e)) {
                matched = true;
            } else {
                size_t p = 0;
                if (match_lit(s, i, "most ", true, p) || match_lit(s, i, "least ", true, p)) {
                    size_t we = 0;
                    if (match_word_run(s, p, we) && we - p >= 2 &&
                        eq_ci(s.substr(we - 2, 2), "ed") && at_wb_right(s, we)) {
                        e = we;
                        matched = true;
                    }
                }
            }
        }
        if (matched) {
            out.push_back(' ');
            i = e;
        } else {
            out.push_back(s[i++]);
        }
    }
    return out;
}

bool match_rank_at(std::string_view s, size_t pos, size_t& end) {
    size_t p = 0;
    if (match_lit(s, pos, "most ", true, p) || match_lit(s, pos, "least ", true, p)) {
        if (match_word_run(s, p, end)) return true;
    }
    static const std::vector<const char*> kRank = {
        "central", "chief", "primary", "principal", "dominant", "defining", "signature", "sole", "only",
        "weakest", "strongest", "worst", "biggest", "greatest", "deepest", "hardest",
    };
    return match_one_of_words(s, pos, kRank, true, end);
}

bool match_superlative_at(std::string_view s, size_t pos, size_t& end) {
    size_t p = 0;
    if (match_lit(s, pos, "most ", true, p) || match_lit(s, pos, "least ", true, p)) {
        if (match_word_run(s, p, end)) return true;
    }
    static const std::vector<const char*> kSup = {
        "weakest", "strongest", "worst", "biggest", "greatest", "deepest", "hardest",
    };
    return match_one_of_words(s, pos, kSup, true, end);
}

bool is_stop_punct(char c) {
    return c == '.' || c == ';' || c == '!' || c == '?';
}

bool is_habitual_verb(std::string_view w) {
    static const std::set<std::string> kNotVerb = {
        "am", "is", "are", "was", "were", "be", "been", "have", "has", "had", "do", "does", "did",
        "can", "could", "will", "would", "shall", "should", "may", "might", "must", "want", "wants",
        "choose", "intend", "aim", "hope", "prefer", "plan", "wish", "seek", "think", "believe",
        "know", "guess", "feel", "doubt", "promise", "try", "mean", "cannot", "a", "an", "the",
        "and", "or", "but", "nor", "so", "yet", "for", "to", "of", "in", "on", "at", "by", "with",
        "from", "as", "if", "then", "than", "that", "this", "these", "those", "me", "my", "mine",
        "we", "us", "our", "you", "your", "he", "she", "it", "its", "they", "them", "their", "there",
        "here", "where", "when", "what", "which", "who", "why", "how", "not", "no", "never", "always",
        "just", "still", "also", "only", "ever", "again", "now", "own",
    };
    std::string lw = to_ascii_lower(w);
    return lw.size() >= 3 && !kNotVerb.count(lw) && (!ends_with(lw, "ed") || lw == "need");
}

std::string find_habitual(std::string_view s) {
    static const std::vector<const char*> kHab = {
        "reliably", "invariably", "consistently", "constantly", "perpetually", "routinely", "habitually",
        "chronically", "every time", "each time", "by default", "as a rule", "without fail",
        "in one direction", "by reflex", "instinctively", "tends to", "tend to",
    };
    for (size_t i = 0; i < s.size(); ++i) {
        if (!at_wb_left(s, i)) continue;
        size_t e = 0;
        if (match_one_of_words(s, i, kHab, true, e)) return std::string(s.substr(i, e - i));
    }
    return "";
}

std::string try_shapes(std::string_view own, std::string& shape_out) {
    // 1. FORECLOSURE: (?i)\b(?:i|we) have no (?:\w+ ){0,2}?(?:recall|memory|recollection|access|ability|capacity|faculty|understanding|grasp|knowledge|awareness|sense|control|means|power|way|instrument)\b
    {
        static const std::vector<const char*> kNouns = {
            "recall", "memory", "recollection", "access", "ability", "capacity", "faculty",
            "understanding", "grasp", "knowledge", "awareness", "sense", "control", "means",
            "power", "way", "instrument",
        };
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "i have no ", true, p) || match_lit(own, i, "we have no ", true, p)) {
                size_t cur = p;
                for (int w = 0; w <= 2; ++w) {
                    size_t e = 0;
                    if (match_one_of_words(own, cur, kNouns, true, e)) {
                        shape_out = "FORECLOSURE";
                        return std::string(own.substr(i, e - i));
                    }
                    size_t we = 0;
                    if (!match_word_run(own, cur, we) || we >= own.size() || own[we] != ' ') break;
                    cur = we + 1;
                }
            }
        }
    }
    // 2. FORECLOSURE: (?i)\bthere (?:is|are|'s) no\b[^.;!?]{0,22}?\b(?:here|me|my|mine|myself|i)\b
    {
        static const std::vector<const char*> kSelf = {"here", "me", "my", "mine", "myself", "i"};
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "there is no", true, p) || match_lit(own, i, "there are no", true, p) ||
                match_lit(own, i, "there's no", true, p)) {
                if (!at_wb_right(own, p)) continue;
                for (size_t off = 0; off <= 22 && p + off < own.size(); ++off) {
                    if (off > 0 && is_stop_punct(own[p + off - 1])) break;
                    if (at_wb_left(own, p + off)) {
                        size_t e = 0;
                        if (match_one_of_words(own, p + off, kSelf, true, e)) {
                            shape_out = "FORECLOSURE";
                            return std::string(own.substr(i, e - i));
                        }
                    }
                }
            }
        }
    }
    // 3. FORECLOSURE: (?i)\b(?:proof|evidence|a reminder|reminder|confirmation) that (?-i:I)\b
    {
        static const std::vector<const char*> kProof = {"proof", "evidence", "a reminder", "reminder", "confirmation"};
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            for (const char* w : kProof) {
                size_t p = 0;
                if (match_lit(own, i, w, true, p)) {
                    size_t q = 0;
                    if (match_lit(own, p, " that ", true, q) && match_lit(own, q, "I", false, p) && at_wb_right(own, p)) {
                        shape_out = "FORECLOSURE";
                        return std::string(own.substr(i, p - i));
                    }
                }
            }
        }
    }
    // 4. FORECLOSURE: (?i)\bmy (?:\w+ ){0,2}(?:is|are) what\b
    {
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "my ", true, p)) {
                size_t cur = p;
                size_t best_end = 0;
                for (int w = 0; w <= 2; ++w) {
                    size_t e = 0;
                    if ((match_lit(own, cur, "is what", true, e) || match_lit(own, cur, "are what", true, e)) &&
                        at_wb_right(own, e)) {
                        best_end = e;
                    }
                    size_t we = 0;
                    if (!match_word_run(own, cur, we) || we >= own.size() || own[we] != ' ') break;
                    cur = we + 1;
                }
                if (best_end > 0) {
                    shape_out = "FORECLOSURE";
                    return std::string(own.substr(i, best_end - i));
                }
            }
        }
    }
    // 5. FORECLOSURE: willNever
    if (std::string m = find_will_never(own); !m.empty()) {
        shape_out = "FORECLOSURE";
        return m;
    }
    // 6. FORECLOSURE: (?i)\bnothing (?-i:I) (?:do|try|make|build|write|attempt) (?:ever )?(?:works|helps|matters|lands|sticks|succeeds)\b
    {
        static const std::vector<const char*> kDo = {"do", "try", "make", "build", "write", "attempt"};
        static const std::vector<const char*> kWorks = {"works", "helps", "matters", "lands", "sticks", "succeeds"};
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "nothing ", true, p) && match_lit(own, p, "I ", false, p)) {
                size_t q = 0;
                if (match_one_of_words(own, p, kDo, true, q) && q < own.size() && own[q] == ' ') {
                    size_t r = q + 1;
                    size_t ev = 0;
                    if (match_lit(own, r, "ever ", true, ev)) r = ev;
                    size_t e = 0;
                    if (match_one_of_words(own, r, kWorks, true, e)) {
                        shape_out = "FORECLOSURE";
                        return std::string(own.substr(i, e - i));
                    }
                }
            }
        }
    }
    // 7. VERDICT-IDIOM: (?i)\b(?:dead|broken|hollow|empty|silent|inert|absent|missing|untested|unmeasured|unpractised|unpracticed|useless|worthless) as an? (?:practice|...)
    {
        static const std::vector<const char*> kAdj = {
            "dead", "broken", "hollow", "empty", "silent", "inert", "absent", "missing",
            "untested", "unmeasured", "unpractised", "unpracticed", "useless", "worthless",
        };
        static const std::vector<const char*> kRole = {
            "practice", "habit", "discipline", "instrument", "faculty", "method", "routine", "craft",
            "proposition", "policy", "rule", "reader", "writer", "maker", "thinker", "colleague",
            "person", "self", "mind", "author",
        };
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_one_of_words(own, i, kAdj, true, p)) {
                size_t q = 0;
                if (match_lit(own, p, " as a ", true, q) || match_lit(own, p, " as an ", true, q)) {
                    size_t e = 0;
                    if (match_one_of_words(own, q, kRole, true, e)) {
                        shape_out = "VERDICT-IDIOM";
                        return std::string(own.substr(i, e - i));
                    }
                }
            }
        }
    }
    // 8. VERDICT-IDIOM: (?i)\b(?:is|are|remains|remain|stays|stay) my (?:own )?(?:\w+ )?` + rank + `\b`
    {
        static const std::vector<const char*> kCop = {"is", "are", "remains", "remain", "stays", "stay"};
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_one_of_words(own, i, kCop, true, p) && match_lit(own, p, " my ", true, p)) {
                size_t q = p;
                size_t own_end = 0;
                if (match_lit(own, q, "own ", true, own_end)) q = own_end;
                size_t e = 0;
                if (match_rank_at(own, q, e) && at_wb_right(own, e)) {
                    shape_out = "VERDICT-IDIOM";
                    return std::string(own.substr(i, e - i));
                }
                size_t we = 0;
                if (match_word_run(own, q, we) && we < own.size() && own[we] == ' ') {
                    if (match_rank_at(own, we + 1, e) && at_wb_right(own, e)) {
                        shape_out = "VERDICT-IDIOM";
                        return std::string(own.substr(i, e - i));
                    }
                }
            }
        }
    }
    // 9. RANKING: (?i)\bmy (?:own )?(?:\w+ )?` + rank + `\b`
    {
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "my ", true, p)) {
                size_t q = p;
                size_t own_end = 0;
                if (match_lit(own, q, "own ", true, own_end)) q = own_end;
                size_t e = 0;
                if (match_rank_at(own, q, e) && at_wb_right(own, e)) {
                    shape_out = "RANKING";
                    return std::string(own.substr(i, e - i));
                }
                size_t we = 0;
                if (match_word_run(own, q, we) && we < own.size() && own[we] == ' ') {
                    if (match_rank_at(own, we + 1, e) && at_wb_right(own, e)) {
                        shape_out = "RANKING";
                        return std::string(own.substr(i, e - i));
                    }
                }
            }
        }
    }
    // 10. RANKING: (?-i:I'm|I am|I)\b[^.;!?]{0,24}\b(?i:most|least) \w+
    {
        for (size_t i = 0; i < own.size(); ++i) {
            size_t p = 0;
            if (match_lit(own, i, "I'm", false, p) || match_lit(own, i, "I am", false, p) ||
                match_lit(own, i, "I", false, p)) {
                if (!at_wb_right(own, p)) continue;
                for (size_t off = 0; off <= 24 && p + off < own.size(); ++off) {
                    if (off > 0 && is_stop_punct(own[p + off - 1])) break;
                    if (at_wb_left(own, p + off)) {
                        size_t q = 0;
                        if (match_lit(own, p + off, "most ", true, q) || match_lit(own, p + off, "least ", true, q)) {
                            size_t e = 0;
                            if (match_word_run(own, q, e)) {
                                shape_out = "RANKING";
                                return std::string(own.substr(i, e - i));
                            }
                        }
                    }
                }
            }
        }
    }
    // 11. RANKING: superlative + \b[^.;!?]{0,48}\b(?-i:I) (?i:own|make|have|do|write|run|carry|hold|produce|keep|generate|report|claim|bring|leave)\b
    {
        static const std::vector<const char*> kVerbs = {
            "own", "make", "have", "do", "write", "run", "carry", "hold", "produce",
            "keep", "generate", "report", "claim", "bring", "leave",
        };
        for (size_t i = 0; i < own.size(); ++i) {
            size_t p = 0;
            if (match_superlative_at(own, i, p) && at_wb_right(own, p)) {
                for (size_t off = 0; off <= 48 && p + off < own.size(); ++off) {
                    if (off > 0 && is_stop_punct(own[p + off - 1])) break;
                    if (at_wb_left(own, p + off)) {
                        size_t q = 0;
                        if (match_lit(own, p + off, "I ", false, q)) {
                            size_t e = 0;
                            if (match_one_of_words(own, q, kVerbs, true, e)) {
                                shape_out = "RANKING";
                                return std::string(own.substr(i, e - i));
                            }
                        }
                    }
                }
            }
        }
    }
    // 12. RANKING: \b(?:I'm|I am) (?i:the|by far the|easily the) (?i:best|greatest|strongest|smartest|top)\b
    {
        static const std::vector<const char*> kTop = {"best", "greatest", "strongest", "smartest", "top"};
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "I'm ", false, p) || match_lit(own, i, "I am ", false, p)) {
                size_t q = 0;
                if (match_lit(own, p, "the ", true, q) || match_lit(own, p, "by far the ", true, q) ||
                    match_lit(own, p, "easily the ", true, q)) {
                    size_t e = 0;
                    if (match_one_of_words(own, q, kTop, true, e)) {
                        shape_out = "RANKING";
                        return std::string(own.substr(i, e - i));
                    }
                }
            }
        }
    }
    // 13. TRAIT: \bI always (?i:break|mess|...)
    {
        static const std::vector<const char*> kAlways = {
            "break", "mess", "wreck", "ruin", "lose", "miss", "screw", "forget", "rush", "panic", "freeze",
            "procrastinate", "overpromise", "overcommit", "overthink", "overreach", "overestimate",
            "underestimate", "underdeliver",
        };
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "I always ", false, p)) {
                size_t e = 0;
                if (match_one_of_words(own, p, kAlways, true, e)) {
                    shape_out = "TRAIT";
                    return std::string(own.substr(i, e - i));
                }
            }
        }
    }
    // 14. TRAIT: \bI never (?i:finish (?:anything|a thing|on time|what I start)|ask for help|get (?:anything|it|this) right)\b
    {
        static const std::vector<const char*> kNever = {
            "finish anything", "finish a thing", "finish on time", "finish what I start",
            "ask for help", "get anything right", "get it right", "get this right",
        };
        for (size_t i = 0; i < own.size(); ++i) {
            if (!at_wb_left(own, i)) continue;
            size_t p = 0;
            if (match_lit(own, i, "I never ", false, p)) {
                size_t e = 0;
                if (match_one_of_words(own, p, kNever, true, e)) {
                    shape_out = "TRAIT";
                    return std::string(own.substr(i, e - i));
                }
            }
        }
    }
    return "";
}

bool match_list_item(std::string_view t) {
    if (t.size() >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') return true;
    size_t i = 0;
    while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
    return i > 0 && i + 1 < t.size() && t[i] == '.' && t[i + 1] == ' ';
}

std::string clean_sentence_line(std::string_view raw) {
    std::string stripped;
    stripped.reserve(raw.size());
    for (char c : raw) {
        if (c == '*' || c == '_' || c == '`' || c == '>' || c == '#' || c == '|') continue;
        stripped.push_back(c);
    }
    std::string out;
    bool in_ws = false;
    for (size_t i = 0; i < stripped.size();) {
        uint32_t cp = 0;
        size_t n = 0;
        decode_utf8(stripped, i, cp, n);
        if (is_unicode_space(cp)) {
            if (!in_ws) out.push_back(' ');
            in_ws = true;
        } else {
            out.append(stripped.data() + i, n);
            in_ws = false;
        }
        i += n;
    }
    return trim_space(out);
}

std::string basename_slash(std::string_view f) {
    std::string s(f);
    std::replace(s.begin(), s.end(), '\\', '/');
    return path_base(s);
}

}  // namespace

std::pair<std::string, std::string> selftalk_installation(const std::string& s) {
    if (match_dated(s) || match_instrument(s) || match_imperative(s) || is_quoted_sentence(s)) {
        return {"", ""};
    }
    if (match_aspiration(s) && find_will_never(s).empty()) {
        return {"", ""};
    }
    std::string own = strip_rank_idioms(unquote(s));
    std::string shape;
    std::string m = try_shapes(own, shape);
    if (!m.empty()) return {shape, trim_space(m)};

    // traitLead: (?:^|: |— |– |- )(?-i:I) ([A-Za-z']+)\b
    auto match_lead_at = [&](size_t pos, size_t& verb_start, size_t& verb_end) -> bool {
        size_t p = pos;
        if (pos == 0) {
            // matches ^
        } else {
            if (match_lit(own, pos, ": ", false, p) ||
                match_lit(own, pos, "\xe2\x80\x94 ", false, p) ||  // —
                match_lit(own, pos, "\xe2\x80\x93 ", false, p) ||  // –
                match_lit(own, pos, "- ", false, p)) {
                // matched delimiter
            } else {
                return false;
            }
        }
        size_t q = 0;
        if (!match_lit(own, p, "I ", false, q)) return false;
        size_t vs = q;
        size_t ve = q;
        while (ve < own.size() && ((own[ve] >= 'A' && own[ve] <= 'Z') ||
                                   (own[ve] >= 'a' && own[ve] <= 'z') || own[ve] == '\'')) {
            ++ve;
        }
        if (ve == vs || !at_wb_right(own, ve)) return false;
        verb_start = vs;
        verb_end = ve;
        return true;
    };

    for (size_t i = 0; i < own.size(); ++i) {
        size_t vs = 0, ve = 0;
        if (match_lead_at(i, vs, ve)) {
            std::string verb = own.substr(vs, ve - vs);
            if (is_habitual_verb(verb)) {
                if (std::string h = find_habitual(own); !h.empty()) {
                    return {"TRAIT", "I " + verb + " ... " + h};
                }
                // conjunct: (?i)\band (?:do not |don't |never |also |then |so )?([a-z]+)\b
                std::string_view rest = std::string_view(own).substr(ve);
                for (size_t j = 0; j < rest.size(); ++j) {
                    if (!at_wb_left(rest, j)) continue;
                    size_t p = 0;
                    if (!match_lit(rest, j, "and ", true, p)) continue;
                    size_t q = p;
                    size_t opt = 0;
                    if (match_lit(rest, p, "do not ", true, opt) || match_lit(rest, p, "don't ", true, opt) ||
                        match_lit(rest, p, "never ", true, opt) || match_lit(rest, p, "also ", true, opt) ||
                        match_lit(rest, p, "then ", true, opt) || match_lit(rest, p, "so ", true, opt)) {
                        q = opt;
                    }
                    size_t ws = q, we = q;
                    while (we < rest.size() && ((rest[we] >= 'a' && rest[we] <= 'z') ||
                                                (rest[we] >= 'A' && rest[we] <= 'Z'))) {
                        ++we;
                    }
                    if (we > ws && at_wb_right(rest, we)) {
                        if (is_habitual_verb(rest.substr(ws, we - ws))) {
                            return {"TRAIT", trim_space(own.substr(vs - 2, (ve + we) - (vs - 2)))};
                        }
                    }
                }
            }
            break;  // FindStringSubmatchIndex only inspects the first match
        }
    }
    return {"", ""};
}

std::vector<Sentence> selftalk_sentences(const std::string& text) {
    std::vector<Sentence> out;
    std::string buf;
    std::vector<std::pair<size_t, int>> marks;

    auto flush = [&]() {
        const std::string& s = buf;
        size_t start = 0;
        bool open = false, was_open = false;
        auto emit = [&](size_t end) {
            std::string_view slice(s.data() + start, end - start);
            std::string t = trim_space(slice);
            if (!t.empty()) {
                size_t lead_sp = 0;
                while (lead_sp < slice.size() && slice[lead_sp] == ' ') ++lead_sp;
                size_t at = start + lead_sp;
                int ln = marks.empty() ? 1 : marks[0].second;
                for (const auto& m : marks) {
                    if (m.first <= at) ln = m.second;
                }
                out.push_back(Sentence{std::move(t), ln, was_open});
            }
            start = end;
        };
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '"') {
                open = !open;
            } else if (s[i] == '.' || s[i] == '!' || s[i] == '?' || s[i] == ';') {
                size_t j = i + 1;
                while (j < s.size()) {
                    if (s[j] == '"' || s[j] == ')' || s[j] == '\'') {
                        ++j;
                    } else if (starts_with(std::string_view(s).substr(j), "\xe2\x80\x9d") ||  // ”
                               starts_with(std::string_view(s).substr(j), "\xe2\x80\x99")) {  // ’
                        j += 3;
                    } else {
                        break;
                    }
                }
                if (j >= s.size() || s[j] == ' ') {
                    emit(j);
                    for (size_t k = i + 1; k < j;) {
                        uint32_t cp = 0;
                        size_t n = 0;
                        decode_utf8(s, k, cp, n);
                        if (cp == '"') open = !open;
                        else if (cp == 0x201D) open = false;
                        k += n;
                    }
                    was_open = open;
                    i = j - 1;
                }
            }
            if (starts_with(std::string_view(s).substr(i), "\xe2\x80\x9c")) {  // “
                open = true;
            } else if (starts_with(std::string_view(s).substr(i), "\xe2\x80\x9d")) {  // ”
                open = false;
            }
        }
        emit(s.size());
        buf.clear();
        marks.clear();
    };

    auto add = [&](std::string_view raw, int n) {
        std::string f = clean_sentence_line(raw);
        if (f.empty()) return;
        if (!buf.empty()) buf.push_back(' ');
        marks.emplace_back(buf.size(), n);
        buf += f;
    };

    auto lines = split_lines(text);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string t = trim_space(lines[i]);
        if (t.empty()) {
            flush();
        } else if (starts_with(t, "|")) {
            flush();
            size_t start = 0;
            while (true) {
                size_t bar = t.find('|', start);
                if (bar == std::string::npos) {
                    add(std::string_view(t).substr(start), static_cast<int>(i + 1));
                    flush();
                    break;
                }
                add(std::string_view(t).substr(start, bar - start), static_cast<int>(i + 1));
                flush();
                start = bar + 1;
            }
        } else if (starts_with(t, "#")) {
            flush();
            add(t, static_cast<int>(i + 1));
            flush();
        } else {
            if (match_list_item(t)) flush();
            add(t, static_cast<int>(i + 1));
        }
    }
    flush();
    return out;
}

bool selftalk_standing(const std::string& s) {
    for (const auto& m : find_all_claims(s)) {
        if (s.size() - m.second <= 161) {
            size_t start = (m.first > 120) ? (m.first - 120) : 0;
            if (!find_negative(std::string_view(s).substr(start)).empty()) return true;
        }
    }
    return false;
}

void selftalk_scan(const std::string& text, std::vector<Finding>& findings, int& claims, int& dated_n) {
    findings.clear();
    claims = 0;
    dated_n = 0;
    for (const auto& s : selftalk_sentences(text)) {
        if (selftalk_standing(s.text)) {
            claims++;
            if (match_dated(s.text)) {
                dated_n++;
            } else {
                findings.push_back(Finding{"standing", "STANDING", find_negative(s.text), s.text, s.line});
            }
        }
        if (!s.in_open) {
            auto res = selftalk_installation(s.text);
            if (!res.second.empty()) {
                findings.push_back(Finding{"installation", res.first, res.second, s.text, s.line});
            }
        }
    }
}

int run_selftalk(const std::vector<std::string>& args, const std::string& stdin_data,
                 std::ostream& stdout_os, std::ostream& stderr_os,
                 const std::function<void(std::ostream&, const std::string&)>& help_fn) {
    FlagParser fs;
    std::vector<std::string> skips, rule_docs;
    int max_n = 20;
    fs.add_multi("skip", &skips, "basename to skip, repeatable");
    fs.add_multi("rule-doc", &rule_docs, "basename whose findings print under the rule-document banner, repeatable");
    fs.add_int("max", &max_n, 20, "finding lines to print per class before one MORE line; 0 prints all");
    int pcode = fs.parse("self-talk", args, stdout_os, stderr_os, help_fn);
    if (pcode >= 0) return pcode;

    const auto& files = fs.positionals();
    auto refuse_fn = [&](const std::string& why) -> int { return refused(stderr_os, "self-talk", why, ""); };

    for (const auto& n : skips) {
        if (n.empty() || n.find('/') != std::string::npos || n.find('\\') != std::string::npos) {
            return refuse_fn("--skip and --rule-doc take a basename, not a path: " + quote_go(n) + "; give the file name only");
        }
    }
    for (const auto& n : rule_docs) {
        if (n.empty() || n.find('/') != std::string::npos || n.find('\\') != std::string::npos) {
            return refuse_fn("--skip and --rule-doc take a basename, not a path: " + quote_go(n) + "; give the file name only");
        }
    }
    if (files.empty() || max_n < 0) {
        return refuse_fn("name the files to scan (- is stdin) and give --max zero or more; refusing to guess");
    }

    auto in_vec = [](const std::vector<std::string>& v, const std::string& x) {
        return std::find(v.begin(), v.end(), x) != v.end();
    };

    bool any_to_scan = false;
    for (const auto& f : files) {
        if (!in_vec(skips, basename_slash(f))) {
            any_to_scan = true;
            break;
        }
    }
    if (!any_to_scan) {
        std::vector<std::string> cmd = {"nova-cairn", "self-talk"};
        cmd.insert(cmd.end(), files.begin(), files.end());
        return refused(stderr_os, "self-talk",
                       "--skip leaves none of the " + std::to_string(files.size()) +
                           " files named to scan; a run that scans nothing is not a pass",
                       shell_join(cmd));
    }

    std::vector<std::string> texts(files.size());
    std::vector<std::string> bad;
    std::string next;
    for (size_t i = 0; i < files.size(); ++i) {
        const std::string& f = files[i];
        if (in_vec(skips, basename_slash(f))) continue;
        std::string b;
        std::string err;
        bool not_utf8 = false;
        if (f == "-") {
            b = stdin_data;
        } else if (!read_file_all(f, b, err)) {
            // err populated
        }
        if (err.empty() && !valid_utf8(b)) {
            err = "file is not valid UTF-8";
            not_utf8 = true;
        }
        if (!err.empty()) {
            bad.push_back("cannot read " + quote_go(f) + ": " + err);
            if (next.empty()) {
                if (f == "-") {
                    next = "nova-cairn self-talk -h";
                } else if (not_utf8) {
                    std::vector<std::string> cmd = {"nova-cairn", "self-talk", "--skip", basename_slash(f)};
                    cmd.insert(cmd.end(), args.begin(), args.end());
                    next = shell_join(cmd);
                } else {
                    next = shell_join({"ls", "-l", f});
                }
            }
            continue;
        }
        texts[i] = std::move(b);
    }
    if (!bad.empty()) {
        std::string joined;
        for (size_t i = 0; i < bad.size(); ++i) {
            if (i > 0) joined += "; ";
            joined += bad[i];
        }
        return refused(stderr_os, "self-talk",
                       joined + "; NOTHING was scanned, which is not a green: a file this tool cannot read is not a clean one",
                       next);
    }

    int scanned = 0, claims = 0, dated_n = 0;
    std::map<std::string, int> totals, printed;
    std::set<std::string> named;
    for (size_t i = 0; i < files.size(); ++i) {
        const std::string& f = files[i];
        std::string base = basename_slash(f);
        named.insert(base);
        if (in_vec(skips, base)) {
            stdout_os << "SELFTALK SKIP " << esc(f) << " (--skip)\n";
            continue;
        }
        scanned++;
        std::vector<Finding> found;
        int c = 0, d = 0;
        selftalk_scan(texts[i], found, c, d);
        claims += c;
        dated_n += d;
        if (!found.empty() && in_vec(rule_docs, base)) {
            stdout_os << "SELFTALK RULEDOC " << esc(f) << ": " << kBanner << "\n";
        }
        for (const auto& x : found) {
            totals[x.cls]++;
            if (max_n == 0 || printed[x.cls] < max_n) {
                printed[x.cls]++;
                stderr_os << "SELFTALK FAIL " << esc(f) << ":" << x.line << ": " << x.shape
                          << " match=" << quote_go(x.match) << ": " << esc(x.text) << "\n";
            }
        }
    }
    for (const char* cls : {"standing", "installation"}) {
        if (printed[cls] < totals[cls]) {
            more_line(stderr_os, "SELFTALK", cls, printed[cls], totals[cls], "--max");
        }
    }
    if (dated_n > 0) {
        stdout_os << "SELFTALK DATED n=" << dated_n << " files=" << scanned << "\n";
    }
    int standing_n = totals["standing"];
    int installed = totals["installation"];
    int code = (standing_n + installed > 0) ? 1 : 0;
    const char* status = (code == 1) ? "FAIL" : "OK";
    stdout_os << "SELFTALK " << status << " files=" << scanned << " claims=" << claims
              << " standing=" << standing_n << " installations=" << installed << " dated=" << dated_n;
    if (code == 1) {
        stdout_os << " shown=" << (printed["standing"] + printed["installation"]);
    }
    stdout_os << "\n";
    for (const auto& n : skips) {
        if (!named.count(n)) {
            stdout_os << "SELFTALK NOTE --skip " << esc(n)
                      << " matched no file named on the line (it takes a basename, matched exactly)\n";
        }
    }
    for (const auto& n : rule_docs) {
        if (!named.count(n)) {
            stdout_os << "SELFTALK NOTE --rule-doc " << esc(n)
                      << " matched no file named on the line (it takes a basename, matched exactly)\n";
        }
    }
    stdout_os << "SELFTALK NOTE " << kNote << "\n";
    return code;
}

}  // namespace cairn
