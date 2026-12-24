#pragma once

#include "common/pem_scan.h"
#include "common/redaction_cuts.h"

#include <algorithm>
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
// looks at most kMaxHold bytes ahead; what is still open there is hidden to its end, as it comes.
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

// Single canonical prefix rule table shared by match_structural() and could_be_secret_word().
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
enum class Rest { none, alnum, word, token, jwt, auth, userinfo, key_header };

inline bool goes_on(Rest rest, unsigned char c) noexcept {
    switch (rest) {
        case Rest::alnum: return is_alnum(c);
        case Rest::word: return is_word_token_char(c);
        case Rest::token: return is_token_char(c);
        case Rest::jwt: return is_word_token_char(c) || c == '.';
        case Rest::userinfo: return c > ' ' && c != '@' && c != '/' && c != '?' && c != '#';
        case Rest::none:
        case Rest::auth:
        case Rest::key_header: break;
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

// `boundary`: no word character stands before. `scheme`: how many characters that can be a URL's scheme do.
inline Found match_structural(Ahead& t, bool boundary, std::size_t scheme, const StructuralOptions& opts) {
    const int first = t.at(0);
    if (first < 0) return {};

    // 1. A PEM or PGP private key: its first marker. The body is read by pem_scan::PemStreamState.
    if (first == '-') {
        if (!t.starts(0, kKeyBegin)) return {};
        std::size_t blen = 0;
        const std::size_t brk = pem_scan::next_line_break(t.text(), 0, blen);
        const std::size_t end = pem_scan::find_marker_tail(t.text().substr(0, brk), kKeyBegin.size());
        if (end != std::string_view::npos) return {end, 0, opts.pem_label, Rest::none, true};
        if (brk == std::string_view::npos) t.ran_off(Rest::key_header);
        return {};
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
        return {p, colon + 1, "[REDACTED:URL_CREDENTIAL]", Rest::none, false};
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
        for (bool again = true; again;) {  // "Bearer Bearer <token>": the second is no token
            while (t.at(from, Rest::auth) == ' ') ++from;
            again = false;
            for (const std::string_view twice : kAuthSchemes) {
                if (!t.starts(from, twice, true, Rest::auth)) continue;
                from += twice.size();
                again = true;
            }
        }
        const std::size_t end = t.end_of(from, Rest::token);
        if (end - from >= 6) return {end, from, "[REDACTED:AUTH_TOKEN]", Rest::token, false};
    }
    return {};
}

// The scanner over a text that comes in pieces: what feed() returns, all together and with finish(), is what one piece
// with the whole text would have given.
class StructuralStream {
public:
    explicit StructuralStream(StructuralOptions opts = {}) : opts_(opts) {}
    ~StructuralStream() { drop_front(buf_.size()); }
    StructuralStream(const StructuralStream&) = delete;
    StructuralStream& operator=(const StructuralStream&) = delete;

    std::string feed(std::string_view chunk) {
        buf_.append(chunk.data(), chunk.size());
        return run(false);
    }
    std::string finish() {
        std::string out = run(true);
        before_ = ' ';
        scheme_ = 0;
        rest_ = Rest::none;
        key_opened_ = false;
        return out;
    }
    bool holds_input() const noexcept { return !buf_.empty() || pem_.active || rest_ != Rest::none; }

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

    std::string run(bool last) {
        std::string out;
        std::size_t i = 0;
        std::size_t shown = 0;  // buf_[shown, i) goes to `out` as it is
        const auto show = [&] {
            out.append(buf_, shown, i - shown);
            shown = i;
        };
        const auto skip = [&](std::size_t n) {
            i += n;
            shown = i;
            if (n > 1) before_ = buf_[i - 2];
            if (n > 0) passed(buf_[i - 1]);
            scheme_ = 0;
        };
        for (;;) {
            cuts_.reached(i, out.size() + (i - shown));
            if (i >= buf_.size() && !(last && pem_.active)) break;
            const std::string_view here = std::string_view(buf_).substr(i);
            if (pem_.active) {
                show();
                if (!key_body(here, last, skip)) break;
                continue;
            }
            const char c = here.front();
            if (rest_ != Rest::none) {
                show();
                if (c == '-') {
                    Ahead t(here);
                    if (t.starts(0, kKeyBegin)) {
                        rest_ = Rest::none;
                        continue;
                    }
                    if (t.open() != Rest::none && !last) break;
                }
                if (rest_ == Rest::auth && c != ' ') rest_ = Rest::token;
                if (c == ' ' ? rest_ == Rest::auth : goes_on(rest_, static_cast<unsigned char>(c))) skip(1);
                else rest_ = Rest::none;
                continue;
            }
            const bool boundary = !is_word_token_char(static_cast<unsigned char>(before_));
            if (may_begin(c, boundary)) {
                Ahead t(here);
                const Found f = match_structural(t, boundary, scheme_, opts_);
                const bool too_long = here.size() >= kMaxHold;
                if (t.open() != Rest::none && !too_long && !last) break;
                if (f.length > 0) {
                    show();
                    out.append(here.substr(0, f.keep));
                    out.append(f.label);
                    if (too_long && (f.length == kMaxHold || (f.rest != Rest::none && t.begins_key_at_end(f.length)))) rest_ = f.rest;
                    skip(f.length);
                    if (f.key) {
                        pem_.enter();
                        key_opened_ = true;
                    }
                    continue;
                }
                if (t.open() != Rest::none && too_long) {
                    show();
                    hide_long(t, out, skip);
                    continue;
                }
            }
            if (scheme_ > 0 && (is_alnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.')) ++scheme_;
            else scheme_ = boundary && is_alnum(static_cast<unsigned char>(c)) && !(c >= '0' && c <= '9') ? 1 : 0;
            passed(c);
            ++i;
        }
        show();
        cuts_.reached(i, out.size());
        cuts_.consumed(i);
        drop_front(i);
        return out;
    }

    // The last character read is `c`. The letter of an escaped line break or tab (backslash-n in JSON) is no part of the
    // word after it.
    void passed(char c) noexcept {
        const bool escaped = before_ == '\\' && (c == 'n' || c == 'r' || c == 't' || c == 'f' || c == 'b');
        if (escaped) scheme_ = 0;
        before_ = escaped ? ' ' : c;
    }

    bool may_begin(char c, bool boundary) const noexcept {
        if (c == '-') return true;
        if (c == ':') return scheme_ >= 2;
        const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        if (lower < 'a' || lower > 'z') return false;
        return boundary || lower == 'a' || lower == 'n';  // age- and nxkey- keys count inside a word too
    }

    // Still open after kMaxHold bytes: hidden, and what goes on it with it.
    template <typename Skip>
    void hide_long(const Ahead& t, std::string& out, Skip&& skip) {
        if (t.open() == Rest::key_header) {
            out.append(opts_.pem_label);
            pem_.enter();
            pem_.line_oversized = true;
            skip(kMaxHold - 32);  // the marker's end may be half there
            return;
        }
        if (t.open() == Rest::userinfo) out.append("://[REDACTED:URL_CREDENTIAL]");
        else out.append("[REDACTED:TOKEN]");
        rest_ = t.open();
        std::size_t n = kMaxHold;
        for (std::size_t back = 1; back < kKeyBegin.size(); ++back) {
            if (t.begins_key_at_end(kMaxHold - back)) n = kMaxHold - back;
        }
        skip(n);
    }

    // Reads on in a private key's body. false: it needs more text.
    template <typename Skip>
    bool key_body(std::string_view here, bool last, Skip&& skip) {
        if (!last) here = pem_scan::without_open_break(here);
        if (key_opened_) {
            if (here.empty() && !last) return false;
            std::size_t blen = 0;
            const bool at_break = pem_scan::next_line_break(here, 0, blen) == 0;
            key_opened_ = false;
            if (at_break) {
                skip(blen);
                return true;
            }
        }
        std::size_t drop = 0;
        const bool more = pem_.consume(here, drop);
        if (more && last) {
            std::size_t end = 0;
            (void)pem_.finish(here.substr(drop), end);
            drop += end;
        }
        skip(drop);
        return !more || last;
    }

    StructuralOptions opts_;
    std::string buf_;
    StreamRedactionCuts cuts_;
    pem_scan::PemStreamState pem_;
    bool key_opened_ = false;   // the marker is read, and not yet whether its line ends there
    Rest rest_ = Rest::none;    // what goes on a secret longer than kMaxHold
    char before_ = ' ';         // the last character read
    std::size_t scheme_ = 0;    // how many characters before this one can be a URL's scheme
};

inline std::string scrub_structural(std::string_view input, const StructuralOptions& opts = {}) {
    StructuralStream stream(opts);
    std::string out = stream.feed(input);
    out += stream.finish();
    return out;
}

inline bool contains_structural_secret(std::string_view input) {
    return pem_scan::contains_private_key_marker(input) || scrub_structural(input) != input;
}

} // namespace nexus::app::structural_scan
