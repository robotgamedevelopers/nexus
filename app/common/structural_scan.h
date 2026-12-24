#pragma once

#include "common/pem_scan.h"
#include "common/redaction_cuts.h"

#include <algorithm>
#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::structural_scan {

inline bool is_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

inline bool is_upper_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

inline bool is_word_token_char(unsigned char c) noexcept {
    return is_alnum(c) || c == '-' || c == '_';
}

inline bool is_token_char(unsigned char c) noexcept {
    return is_word_token_char(c) || c == '.' || c == '+' || c == '/' || c == '=' || c == '~';
}

// What a secret with a shape of its own (a private key, a token, a password in a URL) looks like, and the one scanner
// that hides it: vault::Redactor, edges::Redactor and the drivers' own redactor, whole texts and streams alike.
//
// The scanner goes from left to right and decides about one position at a time, by one rule: a position is decided only
// when what is there cannot depend on text that has not come yet. A match that reads past the end of the text asked for
// more, so everything from there is held. So a text cut in pieces gives exactly what the whole text gives. A decision
// looks at most kMaxHold bytes ahead; a token or URL password still open there is hidden to its end, as it comes. What
// ordinary text can go with it: a run that long that begins as a JWT or a URL password does, and after a private key's
// marker what reads as the key's lines.
inline constexpr std::size_t kMaxHold = 16384;
inline constexpr std::string_view kKeyBegin = "-----BEGIN ";

struct StructuralOptions {
    std::string_view pem_label = "[REDACTED:PRIVATE_KEY]";
};

enum class TailChars { token, word, alnum };

struct PrefixRule {
    std::string_view prefix;
    std::size_t min_len;
    bool case_insensitive;
    TailChars tail;
    std::string_view label;
};

// Single canonical prefix rule table shared by match_structural().
inline constexpr PrefixRule kPrefixRules[] = {
    // age / NXKEY secret keys
    {"age-secret-key-pq-1", 3u, true, TailChars::token, "[REDACTED:PRIVATE_KEY]"},
    {"age-secret-key-1", 3u, true, TailChars::token, "[REDACTED:PRIVATE_KEY]"},
    {"age-secret-key-", 3u, true, TailChars::token, "[REDACTED:PRIVATE_KEY]"},
    {"nxkey-secret-v2-", 3u, true, TailChars::token, "[REDACTED:PRIVATE_KEY]"},
    // Anthropic, OpenAI, Stripe keys
    {"sk-ant-", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"sk-proj-", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"sk-live-", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"sk_test_", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"rk_live_", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    // xAI keys: 80 characters behind the prefix. Names begin with it too (xai-grok-releases), all shorter than 40.
    {"xai-", 40u, false, TailChars::word, "[REDACTED:API_KEY]"},
    // GitHub & GitLab tokens
    {"github_pat_", 3u, false, TailChars::word, "[REDACTED:GITHUB_TOKEN]"},
    {"ghp_", 3u, false, TailChars::alnum, "[REDACTED:GITHUB_TOKEN]"},
    {"gho_", 3u, false, TailChars::alnum, "[REDACTED:GITHUB_TOKEN]"},
    {"ghu_", 3u, false, TailChars::alnum, "[REDACTED:GITHUB_TOKEN]"},
    {"ghs_", 3u, false, TailChars::alnum, "[REDACTED:GITHUB_TOKEN]"},
    {"ghr_", 3u, false, TailChars::alnum, "[REDACTED:GITHUB_TOKEN]"},
    {"glpat-", 3u, false, TailChars::word, "[REDACTED:GITLAB_TOKEN]"},
    // Slack tokens
    {"xoxb-", 10u, false, TailChars::word, "[REDACTED:SLACK_TOKEN]"},
    {"xoxp-", 10u, false, TailChars::word, "[REDACTED:SLACK_TOKEN]"},
    {"xoxa-", 10u, false, TailChars::word, "[REDACTED:SLACK_TOKEN]"},
    {"xoxr-", 10u, false, TailChars::word, "[REDACTED:SLACK_TOKEN]"},
    {"xoxs-", 10u, false, TailChars::word, "[REDACTED:SLACK_TOKEN]"},
};

inline constexpr std::string_view kAuthSchemes[] = {"bearer ", "basic "};

// The characters that go on a secret longer than kMaxHold: dropped as they come.
enum class Rest { none, alnum, word, token, jwt, auth, userinfo };

inline bool goes_on(Rest rest, unsigned char c) noexcept {
    switch (rest) {
        case Rest::alnum: return is_alnum(c);
        case Rest::word: return is_word_token_char(c);
        case Rest::token: return is_token_char(c);
        case Rest::jwt: return is_word_token_char(c) || c == '.';
        case Rest::userinfo: return c > ' ' && c != '@' && c != '/' && c != '?' && c != '#';
        case Rest::none:
        case Rest::auth: break;
    }
    return false;
}

// The text from one position on, at most kMaxHold of it. Whoever reads past its end is told so, and it is remembered:
// what was then decided could change with more text.
class Ahead {
public:
    explicit Ahead(std::string_view text) : text_(text.substr(0, kMaxHold)) {}

    int at(std::size_t k, Rest rest = Rest::token) noexcept {
        if (k < text_.size()) return static_cast<unsigned char>(text_[k]);
        ran_off(rest);
        return -1;
    }
    bool starts(std::size_t from, std::string_view lower_or_exact, bool any_case = false,
                Rest rest = Rest::token) noexcept {
        for (std::size_t k = 0; k < lower_or_exact.size(); ++k) {
            int c = at(from + k, rest);
            if (c < 0) return false;
            if (any_case && c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != static_cast<unsigned char>(lower_or_exact[k])) return false;
        }
        return true;
    }
    // Where the characters of `kind` from `from` on end, at most `most` of them. A private key that begins there ends
    // them too: its marker is made of token characters, and nothing may eat it.
    std::size_t end_of(std::size_t from, Rest kind, std::size_t most = kMaxHold, Rest rest = Rest::none) noexcept {
        if (rest == Rest::none) rest = kind;
        std::size_t p = from;
        for (; p - from < most; ++p) {
            const int c = at(p, rest);
            if (c < 0 || !goes_on(kind, static_cast<unsigned char>(c))) break;
            if (c == '-' && (starts(p, kKeyBegin, false, rest) || begins_key_at_end(p))) break;
        }
        return p;
    }
    // The text ends inside what may be a key's first marker.
    bool begins_key_at_end(std::size_t p) const noexcept {
        const std::string_view left = text_.substr(p);
        return left.size() < kKeyBegin.size() && left == kKeyBegin.substr(0, left.size());
    }
    void ran_off(Rest rest) noexcept {
        if (open_ == Rest::none) open_ = rest;
    }
    Rest open() const noexcept { return open_; }
    std::string_view text() const noexcept { return text_; }

private:
    std::string_view text_;
    Rest open_ = Rest::none;
};

// A secret found at the start of the text asked about: `length` bytes, of which the first `keep` are shown and the rest
// is `label`. `rest` is what goes on it when it reached the end of that text.
struct Found {
    std::size_t length = 0;
    std::size_t keep = 0;
    std::string_view label;
    Rest rest = Rest::none;
    bool key = false;
};

inline bool begins_auth(Ahead& t, std::size_t at) noexcept {
    for (const std::string_view scheme : kAuthSchemes) {
        if (t.starts(at, scheme, true, Rest::auth)) return true;
    }
    return false;
}

// Where a private key's marker ends whose label begins at `from`, or 0. A label is words, and no two dashes together: so
// a text of many markers is read once.
inline std::size_t end_of_label(Ahead& t, std::size_t from) noexcept {
    std::size_t p = from;
    for (; p < kMaxHold - 64; ++p) {
        const int c = t.at(p);
        if (c < 0) return 0;
        if (c == '-' ? t.at(p + 1) == '-' : !(is_token_char(static_cast<unsigned char>(c)) || c == ' ')) break;
    }
    std::string_view label = t.text().substr(from, p - from);
    for (const std::string_view ending : {" BLOCK", "PRIVATE KEY"}) {
        if (label.size() >= ending.size() && label.substr(label.size() - ending.size()) == ending) label.remove_suffix(ending.size());
        else if (ending == "PRIVATE KEY") return 0;
    }
    return t.starts(p, "-----") ? p + 5 : 0;
}

// The length of the line break at `p`, or 0: also one escaped in JSON (backslash-n), and in JSON inside JSON.
inline std::size_t break_at(Ahead& t, std::size_t p) noexcept {
    const auto after_slashes = [&t](std::size_t q) {
        for (const std::size_t most = q + 16; q < most && t.at(q) == '\\';) ++q;
        return q;
    };
    const int c = t.at(p);
    if (c == '\n') return 1;
    if (c == '\r') return t.at(p + 1) == '\n' ? 2 : 1;
    if (c != '\\') return 0;
    const std::size_t q = after_slashes(p);
    if (t.at(q) == 'n') return q + 1 - p;
    if (t.at(q) != 'r') return 0;
    const std::size_t r = after_slashes(q + 1);
    return r > q + 1 && t.at(r) == 'n' ? r + 1 - p : q + 1 - p;
}

// A quote that ends a string in JSON: no key goes on behind it.
inline bool ends_string(Ahead& t, std::size_t p) noexcept {
    if (t.at(p) != '"') return false;
    const int c = t.at(p + 1);
    return c == ',' || c == '}' || c == ']';
}

// Where a key ends that is all in one line of less than kMaxHold, whatever stands for its line breaks there, or 0. `from`: behind its marker.
inline std::size_t end_in_line(Ahead& t, std::size_t from) noexcept {
    for (std::size_t p = from; t.at(p) >= 0; ++p) {
        if (break_at(t, p) > 0 || ends_string(t, p)) return 0;
        if (t.at(p) != '-') continue;
        if (t.starts(p, kKeyBegin)) return 0;
        if (t.starts(p, "-----END ")) {
            if (const std::size_t end = end_of_label(t, p + 9); end > 0) return end;
        }
    }
    return 0;
}

// The length of `","` at `p`, spaces and line breaks around the comma allowed, the quotes escaped or not; or 0.
inline std::size_t next_item(Ahead& t, std::size_t p) noexcept {
    const auto after_quote = [&t](std::size_t q) -> std::size_t {
        for (const std::size_t most = q + 16; q < most && t.at(q) == '\\';) ++q;
        return t.at(q) == '"' ? q + 1 : 0;
    };
    const auto after_space = [&t](std::size_t q) {
        for (const std::size_t most = q + 256; q < most; ++q) {
            const int c = t.at(q);
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        }
        return q;
    };
    const std::size_t closed = after_quote(p);
    if (closed == 0) return 0;
    const std::size_t comma = after_space(closed);
    if (t.at(comma) != ',') return 0;
    const std::size_t opened = after_quote(after_space(comma + 1));
    return opened == 0 ? 0 : opened - p;
}

inline std::size_t end_of_base64(Ahead& t, std::size_t p) noexcept {
    for (int c = t.at(p); c >= 0; c = t.at(++p)) {
        if (!(is_alnum(static_cast<unsigned char>(c)) || c == '+' || c == '/' || c == '=')) break;
    }
    return p;
}

// next_item() where a key is held as a JSON list of its lines: what follows is a key's next line, by itself or behind an
// empty one. Another item of a list that only names a marker is not.
inline std::size_t break_in_list(Ahead& t, std::size_t p) noexcept {
    const auto ends_key = [&t](std::size_t q) { return t.starts(q, "-----END ") && end_of_label(t, q + 9) > 0; };
    const std::size_t n = next_item(t, p);
    if (n == 0) return 0;
    const auto after_item = [&t](std::size_t q) {  // behind the item that ends at q, with a line break of its own or not
        const std::size_t own = t.at(q) == '\\' ? break_at(t, q) : 0;
        const std::size_t next = next_item(t, q + own);
        return next > 0 ? own + next : 0;
    };
    const std::size_t line = p + n + after_item(p + n);
    const std::size_t end = end_of_base64(t, line);
    if (t.at(end) == '"' && t.at(end + 1) == ':') return 0;  // a field's name
    if (end - line >= 24 || ends_key(line)) return line - p;
    const std::size_t last = end > line ? after_item(end) : 0;
    return last > 0 && ends_key(end + last) ? line - p : 0;
}

// What stands at a place inside a private key, up to and with its line break.
struct KeyLine {
    enum Kind { none, body, header, blank, closed } kind = none;
    std::size_t length = 0;
    bool goes_on = false;  // body that reached as far as a look ahead goes
    bool broken = true;    // with its whole line break
};

// `run`: the place is in the middle of a body line longer than kMaxHold. Keys come indented, quoted, in JSON (backslash-n
// for a break), in one line with spaces for breaks, or cut off by a quote: 24 base64 characters are a key's wherever they
// end. Fewer are, only when their line ends with them: "here" in "the -----BEGIN PRIVATE KEY----- here" is not.
inline KeyLine key_line(Ahead& t, bool run) noexcept {
    const auto after_spaces = [&t](std::size_t p) {
        for (int c = t.at(p); c == ' ' || c == '\t'; c = t.at(p)) ++p;
        return p;
    };
    std::size_t from = 0;
    if (!run) {
        for (int c = t.at(0); c == ' ' || c == '\t' || c == '>'; c = t.at(from)) ++from;
        if (t.at(from) == '-' && t.at(from + 1) != '-') ++from;  // a line taken out, in a diff
    }
    const auto line_break = [&t](std::size_t p) {
        const std::size_t n = break_at(t, p);
        if (n == 0) return break_in_list(t, p);
        return t.at(p) == '\\' ? n + break_in_list(t, p + n) : n;  // a list whose lines keep their own breaks
    };
    if (const std::size_t n = line_break(from); n > 0) return {KeyLine::blank, from + n};
    const std::size_t end = end_of_base64(t, from);
    const std::size_t next = after_spaces(end);
    if (t.starts(next, "-----END ")) {
        if (const std::size_t close = end_of_label(t, next + 9); close > 0) return {KeyLine::closed, close};
    }
    if (end > from) {
        // Where a look ahead ends, a break may be only its first half.
        if (const std::size_t n = line_break(next); n > 0) return {KeyLine::body, next + n, false, t.open() == Rest::none};
        if (run || end - from >= 24) return {KeyLine::body, end, end == kMaxHold, false};
    } else if (run) {
        return {KeyLine::body, 0, false, false};
    }
    for (const std::string_view name : {"proc-type:", "dek-info:", "version:", "comment:", "charset:", "messageid:", "hash:"}) {
        if (!t.starts(from, name, true)) continue;
        bool quoted = false;
        for (std::size_t p = from + name.size(); p < from + 1024; ++p) {
            if (const std::size_t n = break_at(t, p); n > 0) return {KeyLine::header, p + n};
            if (t.at(p) < 0 || ends_string(t, p)) break;
            if (t.at(p) == '"' && t.at(p - 1) != '\\') {
                // A quote with none before it, at the line's end, ends the JSON string the header stands in.
                if (!quoted && (t.at(p + 1) == '\n' || t.at(p + 1) == '\r')) break;
                quoted = true;
            }
        }
    }
    return {};
}

// `boundary`: no word character stands before. `scheme`: how many characters that can be a URL's scheme do.
inline Found match_structural(Ahead& t, bool boundary, std::size_t scheme, const StructuralOptions& opts) {
    const int first = t.at(0);
    if (first < 0) return {};

    // 1. A PEM or PGP private key: its first marker, "-----BEGIN <capitals> PRIVATE KEY[ BLOCK]-----". KeyBody reads on.
    if (first == '-') {
        if (!t.starts(0, kKeyBegin)) return {};
        const std::size_t end = end_of_label(t, kKeyBegin.size());
        if (end == 0) return {};
        const std::size_t closed = end_in_line(t, end);
        return {closed > 0 ? closed : end, 0, opts.pem_label, Rest::none, closed == 0};
    }

    // 2. The password in scheme://user:password@host, from the scheme's end: all before it is shown anyway.
    if (first == ':') {
        if (scheme < 2 || !t.starts(0, "://")) return {};
        std::size_t colon = 0;
        std::size_t p = 3;
        int c = t.at(p, Rest::userinfo);
        for (; c >= 0 && goes_on(Rest::userinfo, static_cast<unsigned char>(c)); c = t.at(++p, Rest::userinfo)) {
            if (c == ':' && colon == 0) colon = p;
        }
        if (c != '@' || colon == 0 || p <= colon + 1) return {};
        const int host = t.at(p + 1, Rest::userinfo);
        if (host != '[' && (host < 0 || !is_alnum(static_cast<unsigned char>(host)))) return {};
        // https://<token>:x-oauth-basic@host has its secret for a user name.
        Ahead user(t.text().substr(3, colon - 3));
        const bool token = match_structural(user, true, 0, opts).length > 0;
        return {p, token ? 3 : colon + 1, "[REDACTED:URL_CREDENTIAL]", Rest::none, false};
    }

    // 3. Tokens known by how they begin (kPrefixRules).
    for (const auto& rule : kPrefixRules) {
        if (!rule.case_insensitive && !boundary) continue;
        if (!t.starts(0, rule.prefix, rule.case_insensitive)) continue;
        const Rest kind = rule.tail == TailChars::token ? Rest::token
                          : rule.tail == TailChars::word ? Rest::word : Rest::alnum;
        const std::size_t end = t.end_of(rule.prefix.size(), kind);
        if (end - rule.prefix.size() >= rule.min_len) return {end, 0, rule.label, kind, false};
    }
    if (!boundary) return {};

    const auto run_of = [&t](std::size_t from, std::size_t n, auto&& is) {
        for (std::size_t k = 0; k < n; ++k) {
            const int c = t.at(from + k);
            if (c < 0 || !is(static_cast<unsigned char>(c))) return false;
        }
        return true;
    };
    // 4. AWS access keys (AKIA or ASIA and 16 more), and no longer.
    if ((t.starts(0, "AKIA") || t.starts(0, "ASIA")) && run_of(4, 16, is_upper_alnum)) {
        const int after = t.at(20);
        if (after < 0 || !is_word_token_char(static_cast<unsigned char>(after))) {
            return {20, 0, "[REDACTED:AWS_ACCESS_KEY]", Rest::none, false};
        }
    }
    // 5. Google API keys (AIza and 35 more).
    if (t.starts(0, "AIza") && run_of(4, 35, is_word_token_char)) {
        return {39, 0, "[REDACTED:GOOGLE_API_KEY]", Rest::none, false};
    }
    // 6. JWTs (eyJ....eyJ....signature).
    if (t.starts(0, "eyJ")) {
        const std::size_t p1 = t.end_of(3, Rest::word, kMaxHold, Rest::jwt);
        if (p1 >= 11 && t.starts(p1, ".eyJ")) {
            const std::size_t p2 = t.end_of(p1 + 4, Rest::word, kMaxHold, Rest::jwt);
            if (p2 - p1 >= 12 && t.at(p2) == '.') {
                const std::size_t p3 = t.end_of(p2 + 1, Rest::word);
                if (p3 - (p2 + 1) >= 6) return {p3, 0, "[REDACTED:JWT]", Rest::word, false};
            }
        }
    }
    // 7. Discord bot tokens ([MN] and 23 to 28, 6, and 25 or more characters, with dots between).
    if (first == 'M' || first == 'N') {
        const std::size_t p1 = t.end_of(1, Rest::word, 29);
        if (p1 >= 24 && p1 <= 29 && t.at(p1) == '.') {
            const std::size_t p2 = t.end_of(p1 + 1, Rest::word, 7);
            if (p2 - (p1 + 1) == 6 && t.at(p2) == '.') {
                const std::size_t p3 = t.end_of(p2 + 1, Rest::word);
                if (p3 - (p2 + 1) >= 25) return {p3, 0, "[REDACTED:DISCORD_TOKEN]", Rest::word, false};
            }
        }
    }
    // 8. An HTTP Bearer or Basic credential.
    for (const std::string_view scheme_name : kAuthSchemes) {
        if (!t.starts(0, scheme_name, true)) continue;
        std::size_t from = scheme_name.size();
        while (t.at(from, Rest::auth) == ' ') ++from;
        if (begins_auth(t, from)) return {};  // "Bearer Bearer <token>": the second one's to say
        const std::size_t end = t.end_of(from, Rest::token);
        if (end - from >= 6) return {end, from, "[REDACTED:AUTH_TOKEN]", Rest::token, false};
    }
    return {};
}

// The scanner's state between two pieces of a text, and its one loop.
class StructuralScan {
public:
    explicit StructuralScan(StructuralOptions opts = {}) : opts_(opts) {}

    bool inside() const noexcept { return in_key_ || rest_ != Rest::none; }

    // Appends to `out` what `text` gives and returns how much of it is decided: the rest waits for more, unless this is
    // the `last` of it. `cuts` hears how far the scan is, and the output with it.
    std::size_t run(std::string_view text, bool last, std::string& out, StreamRedactionCuts* cuts = nullptr) {
        const std::size_t base = out.size();
        std::size_t i = 0;
        std::size_t shown = 0;  // text[shown, i) goes to `out` as it is
        const auto show = [&] {
            out.append(text.data() + shown, i - shown);
            shown = i;
        };
        const auto skip = [&](std::size_t n) {
            if (n == 0) return;
            i += n;
            shown = i;
            scheme_ = 0;
            if (n > 1) {
                before_ = text[i - 2];
                escape_ = 0;
                code_ = 0;
            }
            passed(text[i - 1]);
        };
        for (;;) {
            if (cuts != nullptr) cuts->reached(i, out.size() - base + (i - shown));
            if (i >= text.size()) break;
            const std::string_view here = text.substr(i);
            const bool too_long = here.size() >= kMaxHold;
            Ahead t(here);
            if (in_key_) {
                show();
                const KeyLine line = key_line(t, run_);
                if (t.open() != Rest::none && !too_long) {
                    if (!last) break;
                    skip(here.size());  // the text ends in what may be a key's line
                    break;
                }
                if (line.kind == KeyLine::none || line.kind == KeyLine::closed || (line.kind == KeyLine::blank && blanks_ == 0)) in_key_ = false;
                if (line.kind == KeyLine::blank) --blanks_;
                if (line.kind == KeyLine::header) blanks_ = 1;
                if (line.kind == KeyLine::body) blanks_ = line.broken ? 0 : 1;
                run_ = line.goes_on;
                if (in_key_ || line.kind == KeyLine::closed) skip(line.length);
                continue;
            }
            const char c = here.front();
            if (rest_ != Rest::none) {
                show();
                const bool url = c == ':' && t.starts(0, "://");
                const bool stops = c == '-' ? t.starts(0, kKeyBegin) : url || ((c == 'b' || c == 'B') && !is_word_token_char(static_cast<unsigned char>(before_)) && begins_auth(t, 0));
                if (t.open() != Rest::none && !last) break;
                if (stops) {
                    rest_ = Rest::none;
                    if (url) scheme_ = 2;  // what was dropped ends in a URL's scheme
                    continue;
                }
                if (rest_ == Rest::auth && c != ' ') rest_ = Rest::token;
                if (rest_ == Rest::auth || goes_on(rest_, static_cast<unsigned char>(c))) skip(1);
                else rest_ = Rest::none;
                continue;
            }
            const bool boundary = !is_word_token_char(static_cast<unsigned char>(before_));
            if (may_begin(c, boundary)) {
                const Found f = match_structural(t, boundary, scheme_, opts_);
                if (t.open() != Rest::none && !too_long && !last) break;
                if (f.length > 0) {
                    show();
                    out.append(here.data(), f.keep);
                    out.append(f.label);
                    const bool cut_short = too_long && (f.length == kMaxHold || t.begins_key_at_end(f.length));
                    if (cut_short) rest_ = f.rest;
                    skip(cut_short ? std::min(f.length, all_but_open_end(t.text())) : f.length);
                    if (f.rest != Rest::none) scheme_ = 2;  // a URL's scheme may have ended the token
                    if (f.key) {
                        in_key_ = true;
                        run_ = false;
                        blanks_ = 2;  // the marker's own line break, and the empty line after it in a PGP key
                    }
                    continue;
                }
                if (t.open() != Rest::none && too_long) {
                    show();
                    out.append(t.open() == Rest::userinfo ? "://[REDACTED:URL_CREDENTIAL]" : "[REDACTED:TOKEN]");
                    rest_ = t.open();
                    skip(all_but_open_end(t.text()));
                    continue;
                }
            }
            if (scheme_ > 0 && (is_alnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.')) ++scheme_;
            else scheme_ = boundary && is_alnum(static_cast<unsigned char>(c)) && !(c >= '0' && c <= '9') ? 1 : 0;
            passed(c);
            ++i;
        }
        show();
        if (cuts != nullptr) {
            cuts->reached(i, out.size() - base);
            cuts->consumed(i);
        }
        return i;
    }

private:
    // The last character read is `c`. What a word may stand behind although it ends in a letter: an escaped line break
    // or tab (backslash-n), an escaped character (backslash-u003c), a terminal's colour code (ESC [ 32 m, ESC escaped too).
    void passed(char c) noexcept {
        const bool plain = before_ != '\\' && c != '\x1b' && escape_ == 0 && code_ == 0;
        if (plain) {
            before_ = c;
            return;
        }
        const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        const bool hex = (c >= '0' && c <= '9') || (lower >= 'a' && lower <= 'f');
        bool word_ends = false;
        if (code_ == 1) {
            code_ = c == '[' ? 2 : 0;
        } else if (code_ == 2 && c >= '@' && c <= '~') {
            code_ = 0;
            word_ends = true;
        }
        if (escape_ > 0 && hex) {
            escaped_ = (escaped_ << 4) | static_cast<std::uint32_t>(c <= '9' ? c - '0' : lower - 'a' + 10);
            if (++escape_ == 5) {
                escape_ = 0;
                word_ends = true;
                if (escaped_ == 0x1b) code_ = 1;
            }
        } else {
            escape_ = 0;
            if (before_ == '\\' && c == 'u') {
                escape_ = 1;
                escaped_ = 0;
            }
            if (before_ == '\\' && (c == 'n' || c == 'r' || c == 't' || c == 'f' || c == 'b')) word_ends = true;
        }
        if (c == '\x1b') code_ = 1;
        if (word_ends) scheme_ = 0;
        before_ = word_ends ? ' ' : c;
    }

    // How much of a look ahead goes when it is dropped: not what stands at its end if more text may make it a key's
    // marker, an auth scheme or the "://" of a URL. What is left is looked at again, one character at a time.
    static std::size_t all_but_open_end(std::string_view text) noexcept {
        for (std::size_t n = text.size() - std::min(text.size(), kKeyBegin.size() - 1); n < text.size(); ++n) {
            Ahead end(text.substr(n));
            const bool whole = end.starts(0, kKeyBegin) || end.starts(0, "://") || begins_auth(end, 0);
            if (!whole && end.open() != Rest::none) return n;
        }
        return text.size();
    }

    bool may_begin(char c, bool boundary) const noexcept {
        if (c == '-') return true;
        if (c == ':') return scheme_ >= 2;
        const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        if (lower < 'a' || lower > 'z') return false;
        return boundary || lower == 'a' || lower == 'n';  // age- and nxkey- keys count inside a word too
    }

    StructuralOptions opts_;
    bool in_key_ = false;       // between a private key's markers
    bool run_ = false;          // there, in a body line longer than kMaxHold
    int blanks_ = 0;            // there, how many empty lines may come next
    Rest rest_ = Rest::none;    // what goes on a secret longer than kMaxHold
    char before_ = ' ';         // the last character read
    int escape_ = 0;            // in backslash-u and four digits: 1 and the digits read
    std::uint32_t escaped_ = 0;
    int code_ = 0;              // in a colour code: 1 after ESC, 2 after its bracket
    std::size_t scheme_ = 0;    // how many characters before this one can be a URL's scheme
};

// The scanner over a text that comes in pieces: what feed() returns, all together and with finish(), is what one piece
// with the whole text would have given.
class StructuralStream {
public:
    explicit StructuralStream(StructuralOptions opts = {}) : opts_(opts), scan_(opts) {}
    ~StructuralStream() { drop_front(buf_.size()); }
    StructuralStream(const StructuralStream&) = delete;
    StructuralStream& operator=(const StructuralStream&) = delete;

    std::string feed(std::string_view chunk) {
        buf_.append(chunk.data(), chunk.size());
        std::string out;
        drop_front(scan_.run(buf_, false, out, &cuts_));
        return out;
    }
    std::string finish() {
        std::string out;
        drop_front(scan_.run(buf_, true, out, &cuts_));
        scan_ = StructuralScan(opts_);
        return out;
    }
    bool holds_input() const noexcept { return !buf_.empty() || scan_.inside(); }

    // Marks the end of the input so far, or `ahead` bytes further, in what comes next. false: nothing is held, and that
    // is the end of the output so far. take_cuts() gives where the marks fell in the output of the last feed() or
    // finish(); one inside something hidden falls behind its label.
    bool mark_cut() {
        if (buf_.empty()) return false;
        mark_ahead(0);
        return true;
    }
    void mark_ahead(std::size_t ahead) { cuts_.mark(buf_.size() + ahead); }
    std::vector<std::size_t> take_cuts() { return cuts_.take(); }

private:
    void drop_front(std::size_t n) {
        volatile char* p = buf_.data();
        for (std::size_t k = 0; k < n; ++k) p[k] = 0;  // it may hold a secret
        buf_.erase(0, n);
    }

    StructuralOptions opts_;
    std::string buf_;
    StreamRedactionCuts cuts_;
    StructuralScan scan_;
};

inline std::string scrub_structural(std::string_view input, const StructuralOptions& opts = {}) {
    std::string out;
    out.reserve(input.size());
    (void)StructuralScan(opts).run(input, true, out);
    return out;
}

inline bool contains_structural_secret(std::string_view input) {
    return pem_scan::contains_private_key_marker(input) || scrub_structural(input) != input;
}

} // namespace nexus::app::structural_scan
