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

    // 7. HTTP Bearer / Basic credential headers
    for (std::string_view scheme : kAuthSchemes) {
        // The scheme word, then one or more blanks (space or tab), then the credential.
        const std::string_view word = scheme.substr(0, scheme.size() - 1);
        if (at_boundary(s, pos) && ci_match(s, pos, word) && pos + word.size() < s.size() &&
            (s[pos + word.size()] == ' ' || s[pos + word.size()] == '\t')) {
            std::size_t tok_start = pos + word.size();
            while (tok_start < s.size() && (s[tok_start] == ' ' || s[tok_start] == '\t')) ++tok_start;
            std::size_t tok_end = tok_start;
            while (tok_end < s.size() && is_token_char(static_cast<unsigned char>(s[tok_end]))) ++tok_end;
            if (tok_end - tok_start >= 6u) {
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
        const std::size_t n = std::min(word.size(), m.size());
        return pem_scan::ci_starts_with(m, word.substr(0, n)) || pem_scan::ci_starts_with(word, m);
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
