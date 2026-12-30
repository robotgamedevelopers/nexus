#pragma once

#include "common/pem_scan.h"
#include "common/redaction_cuts.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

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

template <typename Pred>
inline bool all_chars(std::string_view s, std::size_t pos, std::size_t len, Pred pred) noexcept {
    if (pos + len > s.size()) return false;
    for (std::size_t i = 0; i < len; ++i) {
        if (!pred(static_cast<unsigned char>(s[pos + i]))) return false;
    }
    return true;
}

inline bool ci_match(std::string_view hay, std::size_t pos, std::string_view lower_needle) noexcept {
    return pos <= hay.size() && pem_scan::ci_starts_with(hay.substr(pos), lower_needle);
}

inline bool at_boundary(std::string_view s, std::size_t pos) noexcept {
    return pos == 0 || !is_word_token_char(static_cast<unsigned char>(s[pos - 1]));
}

inline bool might_start_structural(char c) noexcept {
    return c == '-' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

struct StructuralOptions {
    std::string_view pem_label = "[REDACTED:PRIVATE_KEY]";
    // What came just before the text, for a stream that gave it on already: a header's name may be in it.
    std::string_view before = {};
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

// ---- Whether a word is a credential, or a word -----------------------------------------------------------------------
//
// "Bearer" and "basic" are English, and `password = config.database_password` is code. What follows them counts as a
// credential when it looks like one: made by a machine, not of words, names, dates or a path.

// One run with nothing between its characters. `min_run`: how long one of letters and digits mixed must be.
inline bool credential_run(std::string_view run, std::size_t min_run) noexcept {
    std::size_t upper = 0, lower = 0, digits = 0, turns = 0;
    int last = 0;
    for (const char ch : run) {
        const int kind = ch >= '0' && ch <= '9' ? 1 : ch >= 'A' && ch <= 'Z' ? 2 : 3;
        ++(kind == 1 ? digits : kind == 2 ? upper : lower);
        turns += last != 0 && kind != last ? 1u : 0u;
        last = kind;
    }
    if (run.size() >= 40u) return true;     // no word is
    if (run.size() >= min_run && digits >= 2u && upper + lower > 0u) return true;
    // Letters alone: a name in camel case turns from one case to the other twice a word, a made one every second letter.
    return run.size() >= 16u && digits == 0u && upper > 0u && lower > 0u && turns * 5u >= run.size() * 2u;
}

inline bool is_uuid(std::string_view t) noexcept {
    if (t.size() != 36u) return false;
    for (std::size_t i = 0; i < t.size(); ++i) {
        const char c = t[i];
        const bool dash = i == 8u || i == 13u || i == 18u || i == 23u;
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (dash ? c != '-' : !hex) return false;
    }
    return true;
}

// Whether `tok`, of token characters, is a credential by its look.
inline bool looks_like_credential(std::string_view tok, std::size_t min_run = 16u) noexcept {
    if (is_uuid(tok)) return true;
    // Base64 has '/' and '+' in it; without a '+' or a '=' at its end, '/' is a path's.
    const bool base64 = tok.find('+') != std::string_view::npos || (!tok.empty() && tok.back() == '=');
    const auto apart = [&](char c) { return !is_alnum(static_cast<unsigned char>(c)) && !(base64 && (c == '/' || c == '+')); };
    std::size_t chars = 0, digits = 0, turns = 0, from = 0;
    int last = 0;
    bool letters = false, long_number = false;
    for (std::size_t i = 0; i <= tok.size(); ++i) {
        if (i < tok.size() && !apart(tok[i])) {
            const char ch = tok[i];
            const int kind = ch >= '0' && ch <= '9' ? 1 : ch >= 'A' && ch <= 'Z' ? 2 : 3;
            ++chars;
            digits += kind == 1 ? 1u : 0u;
            letters = letters || kind != 1;
            turns += last != 0 && kind != last ? 1u : 0u;
            last = kind;
            continue;
        }
        const std::string_view run = tok.substr(from, i - from);
        if (credential_run(run, min_run)) return true;
        long_number = long_number || (run.size() >= 16u && std::all_of(run.begin(), run.end(), [](char c) { return c >= '0' && c <= '9'; }));
        from = i + 1u;
    }
    if (long_number && letters) return true;
    // Cut up by '-' and '_', as base64url is: letters, digits and cases still turn far more often than in names and dates.
    return chars >= 20u && digits > 0u && turns * 5u >= chars * 2u;
}

// Basic's credential is base64 of "name:password": whether `tok` is that, in plain characters.
inline bool is_basic_credential(std::string_view tok) noexcept {
    std::size_t end = tok.size();
    while (end > 0 && tok[end - 1] == '=' && tok.size() - end < 2u) --end;
    if (end < 8u || end % 4u == 1u) return false;
    unsigned int bits = 0, have = 0;
    bool colon = false;
    for (const char c : tok.substr(0, end)) {
        unsigned int v = 0;
        if (c >= 'A' && c <= 'Z') v = static_cast<unsigned int>(c - 'A');
        else if (c >= 'a' && c <= 'z') v = static_cast<unsigned int>(c - 'a') + 26u;
        else if (c >= '0' && c <= '9') v = static_cast<unsigned int>(c - '0') + 52u;
        else if (c == '+' || c == '-') v = 62u;
        else if (c == '/' || c == '_') v = 63u;
        else return false;
        bits = ((bits << 6u) | v) & 0xFFFFu;
        have += 6u;
        if (have < 8u) continue;
        have -= 8u;
        const unsigned int byte = (bits >> have) & 0xFFu;
        if (byte < 0x20u || byte > 0x7Eu) return false;
        colon = colon || byte == ':';
    }
    return colon;
}

// Whether the text up to `pos` ends with the name of an authorization header and what stands between it and its value, as in
// a request, in JSON, in a command line or in code.
inline bool after_authorization(std::string_view s, std::size_t pos, std::string_view before) {
    constexpr std::size_t kFar = 48u;
    constexpr std::string_view kName = "authorization";
    std::string held;
    if (pos < kFar && !before.empty()) held.assign(before.substr(before.size() - std::min(before.size(), kFar - pos)));
    held.append(s.substr(pos - std::min(pos, kFar), std::min(pos, kFar)));
    std::size_t e = held.size();
    const auto skip = [&](std::string_view these) {
        while (e > 0 && these.find(held[e - 1]) != std::string_view::npos) --e;
    };
    skip(" \t\"'`\\([{>");
    if (e == 0 || (held[e - 1] != ':' && held[e - 1] != '=' && held[e - 1] != ',')) return false;
    --e;
    skip(" \t\"'`\\)]");
    return e >= kName.size() && ci_match(held, e - kName.size(), kName);
}

inline constexpr std::string_view kAuthSchemes[] = {"bearer ", "basic "};
inline constexpr std::string_view kFixedShapeLeads[] = {"-----begin", "akia", "asia", "aiza", "eyj"};

// Canonical structural secret matcher shared by vault::Redactor, edges::Redactor, and drivers::StructuralTurnRedactor.
// Returns total length to replace at s[pos], setting `repl`; returns 0 if no structural secret starts at pos.
inline std::size_t match_structural(std::string_view s, std::size_t pos, std::string& repl,
                                    const StructuralOptions& opts = {}, bool at_end = true) {
    if (pos >= s.size()) return 0;

    // 1. PEM / PGP Private Keys (shared pem_scan.h: handles PGP PRIVATE KEY BLOCK, lone CR, JSON \n, armor headers)
    if (s[pos] == '-') {
        bool closed = false;
        if (const std::size_t n = pem_scan::scan_pem_span(s, pos, closed, at_end); n > 0) {
            repl.assign(opts.pem_label);
            return n;
        }
    }

    // 2. Prefix-based secret rules (single canonical table kPrefixRules)
    for (const auto& rule : kPrefixRules) {
        if (pos + rule.prefix.size() > s.size()) continue;
        if (rule.case_insensitive) {
            if (!ci_match(s, pos, rule.prefix)) continue;
        } else {
            if (!at_boundary(s, pos) || s.substr(pos, rule.prefix.size()) != rule.prefix) continue;
        }
        std::size_t end = pos + rule.prefix.size();
        while (end < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[end]);
            const bool ok = (rule.tail == TailChars::token)
                                ? is_token_char(c)
                                : (rule.tail == TailChars::word ? is_word_token_char(c) : is_alnum(c));
            if (!ok) break;
            ++end;
        }
        if (end - (pos + rule.prefix.size()) >= rule.min_len) {
            repl.assign(rule.label);
            return end - pos;
        }
    }

    // 3. AWS Access Keys (AKIA / ASIA + 16 upper-alnum)
    if (at_boundary(s, pos) && pos + 20 <= s.size() &&
        (s.substr(pos, 4) == "AKIA" || s.substr(pos, 4) == "ASIA") &&
        all_chars(s, pos + 4, 16, is_upper_alnum) &&
        (pos + 20 == s.size() || !is_word_token_char(static_cast<unsigned char>(s[pos + 20])))) {
        repl.assign("[REDACTED:AWS_ACCESS_KEY]");
        return 20;
    }

    // 4. Google API key (AIza + 35)
    if (at_boundary(s, pos) && pos + 39 <= s.size() && s.substr(pos, 4) == "AIza" &&
        all_chars(s, pos + 4, 35, is_word_token_char)) {
        repl.assign("[REDACTED:GOOGLE_API_KEY]");
        return 39;
    }

    auto scan_word = [&](std::size_t p) {
        while (p < s.size() && is_word_token_char(static_cast<unsigned char>(s[p]))) ++p;
        return p;
    };

    // 5. JWTs (eyJ...\.eyJ...\....)
    if (at_boundary(s, pos) && pos + 24 <= s.size() && s.substr(pos, 3) == "eyJ") {
        const std::size_t p1 = scan_word(pos + 3);
        const std::size_t p2 = (p1 - pos >= 11 && p1 + 5 < s.size() && s.substr(p1, 4) == ".eyJ") ? scan_word(p1 + 4) : 0;
        const std::size_t p3 = (p2 > 0 && p2 - p1 >= 12 && p2 + 1 < s.size() && s[p2] == '.') ? scan_word(p2 + 1) : 0;
        if (p3 > 0 && p3 - (p2 + 1) >= 6) {
            repl.assign("[REDACTED:JWT]");
            return p3 - pos;
        }
    }

    // 6. Discord Bot tokens ([MN][A-Za-z0-9_-]{23,28}\.[A-Za-z0-9_-]{6}\.[A-Za-z0-9_-]{25,})
    if (at_boundary(s, pos) && pos + 58 <= s.size() && (s[pos] == 'M' || s[pos] == 'N')) {
        const std::size_t p1 = scan_word(pos + 1);
        const std::size_t p2 = (p1 - pos >= 24 && p1 - pos <= 29 && p1 < s.size() && s[p1] == '.') ? scan_word(p1 + 1) : 0;
        const std::size_t p3 = (p2 > 0 && p2 - (p1 + 1) == 6 && p2 < s.size() && s[p2] == '.') ? scan_word(p2 + 1) : 0;
        if (p3 > 0 && p3 - (p2 + 1) >= 25) {
            repl.assign("[REDACTED:DISCORD_TOKEN]");
            return p3 - pos;
        }
    }

    // 7. HTTP Bearer / Basic credentials: whatever an authorization header holds; elsewhere what looks like one
    for (std::string_view scheme : kAuthSchemes) {
        // The scheme word, then one or more blanks (space or tab), then the credential.
        const std::string_view word = scheme.substr(0, scheme.size() - 1);
        if (at_boundary(s, pos) && ci_match(s, pos, word) && pos + word.size() < s.size() &&
            (s[pos + word.size()] == ' ' || s[pos + word.size()] == '\t')) {
            std::size_t tok_start = pos + word.size();
            while (tok_start < s.size() && (s[tok_start] == ' ' || s[tok_start] == '\t')) ++tok_start;
            std::size_t tok_end = tok_start;
            while (tok_end < s.size() && is_token_char(static_cast<unsigned char>(s[tok_end]))) ++tok_end;
            const std::string_view tok = s.substr(tok_start, tok_end - tok_start);
            if (tok.size() >= 6u && (looks_like_credential(tok) || (word == "basic" && is_basic_credential(tok)) ||
                                     after_authorization(s, pos, opts.before))) {
                repl.assign(s.data() + pos, tok_start - pos);
                repl.append("[REDACTED:AUTH_TOKEN]");
                return tok_end - pos;
            }
        }
    }

    // 8. URL credentials: scheme://user:secret@host
    if (at_boundary(s, pos) && ((s[pos] >= 'a' && s[pos] <= 'z') || (s[pos] >= 'A' && s[pos] <= 'Z'))) {
        std::size_t sc = pos + 1;
        while (sc < s.size() && (is_alnum(static_cast<unsigned char>(s[sc])) || s[sc] == '+' || s[sc] == '-' || s[sc] == '.')) ++sc;
        if (sc - pos >= 2 && sc + 3 < s.size() && s.substr(sc, 3) == "://") {
            std::size_t p = sc + 3;
            std::size_t colon = std::string_view::npos;
            while (p < s.size()) {
                const unsigned char ch = static_cast<unsigned char>(s[p]);
                if (ch == '@' || ch == '/' || ch == '?' || ch == '#' || ch <= ' ') break;
                if (ch == ':' && colon == std::string_view::npos) colon = p;
                ++p;
            }
            if (p < s.size() && s[p] == '@' && colon != std::string_view::npos && p > colon + 1 &&
                p + 1 < s.size() && (is_alnum(static_cast<unsigned char>(s[p + 1])) || s[p + 1] == '[')) {
                repl.assign(s.data() + pos, (colon + 1) - pos);
                repl.append("[REDACTED:URL_CREDENTIAL]");
                return p - pos;
            }
        }
    }

    return 0;
}

inline std::string scrub_structural(std::string_view input, const StructuralOptions& opts = {},
                                    std::vector<std::size_t>* cuts = nullptr, bool at_end = true) {
    RedactionCutMap map(cuts);
    std::string out;
    out.reserve(input.size());
    std::string repl;
    for (std::size_t i = 0; i < input.size();) {
        if (might_start_structural(input[i])) {
            if (const std::size_t n = match_structural(input, i, repl, opts, at_end); n > 0) {
                map.replace(i, n, out.size(), repl.size());
                out.append(repl);
                i += n;
                continue;
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    map.copy_through(input.size());
    return out;
}

inline bool contains_structural_secret(std::string_view input) noexcept {
    if (pem_scan::contains_private_key_marker(input)) return true;
    std::string repl;
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (might_start_structural(input[i]) && match_structural(input, i, repl) > 0) return true;
    }
    return false;
}

// Streaming holdback helper derived directly from kPrefixRules, kAuthSchemes, kFixedShapeLeads,
// Discord [MN] token shape, and URL credential shape (zero separate hand-maintained marker list).
inline bool could_be_secret_word(std::string_view word) noexcept {
    if (word.empty()) return false;
    if (word.find("://") != std::string_view::npos || word.back() == ':' ||
        (word.size() >= 2 && word.substr(word.size() - 2) == ":/")) {
        return true;
    }
    auto matches_lead = [&](std::string_view m) noexcept {
        // Either may be the shorter. The leads are lower case, the word is as it was written.
        const std::size_t n = std::min(word.size(), m.size());
        return pem_scan::ci_starts_with(word.substr(0, n), m.substr(0, n));
    };
    for (const auto& rule : kPrefixRules) {
        if (matches_lead(rule.prefix)) return true;
    }
    for (std::string_view scheme : kAuthSchemes) {
        if (matches_lead(scheme.substr(0, scheme.size() - 1))) return true;
    }
    for (std::string_view m : kFixedShapeLeads) {
        if (matches_lead(m)) return true;
    }
    // Discord token shape: starts with 'M' or 'N' and contains only word-token chars or '.' (up to 2 dots)
    if ((word[0] == 'M' || word[0] == 'N') && word.size() <= 80) {
        int dots = 0;
        bool ok = true;
        for (char raw : word) {
            if (raw == '.') {
                if (++dots > 2) { ok = false; break; }
            } else if (!is_word_token_char(static_cast<unsigned char>(raw))) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

} // namespace nexus::app::structural_scan
