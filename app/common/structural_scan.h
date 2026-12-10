#pragma once

#include "common/pem_scan.h"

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
    bool strict_min_len = true;
};

// Canonical structural secret matcher shared by vault::Redactor, edges::Redactor, and drivers::StructuralTurnRedactor.
// Returns total length to replace at s[pos], setting `repl`; returns 0 if no structural secret starts at pos.
inline std::size_t match_structural(std::string_view s, std::size_t pos, std::string& repl,
                                    const StructuralOptions& opts = {}) {
    if (pos >= s.size()) return 0;

    // 1. PEM / PGP Private Keys (shared pem_scan.h: handles PGP PRIVATE KEY BLOCK, lone CR, JSON \n, armor headers)
    if (s[pos] == '-') {
        bool closed = false;
        if (const std::size_t n = pem_scan::scan_pem_span(s, pos, closed); n > 0) {
            repl.assign(opts.pem_label);
            return n;
        }
    }

    // 2. age / NXKEY secret keys (case-insensitive for Bech32 age secret keys)
    const std::size_t age_min = opts.strict_min_len ? 16u : 3u;
    for (std::string_view pfx : {"age-secret-key-pq-1", "age-secret-key-1", "age-secret-key-", "nxkey-secret-v2-"}) {
        if (ci_match(s, pos, pfx)) {
            std::size_t end = pos + pfx.size();
            while (end < s.size() && is_token_char(static_cast<unsigned char>(s[end]))) ++end;
            if (end - (pos + pfx.size()) >= age_min) {
                repl.assign("[REDACTED:PRIVATE_KEY]");
                return end - pos;
            }
        }
    }

    auto match_pfx = [&](std::string_view pfx, std::size_t min_len, auto pred, std::string_view label) -> std::size_t {
        if (!at_boundary(s, pos) || pos + pfx.size() > s.size() || s.substr(pos, pfx.size()) != pfx) return 0;
        std::size_t end = pos + pfx.size();
        while (end < s.size() && pred(static_cast<unsigned char>(s[end]))) ++end;
        if (end - (pos + pfx.size()) < min_len) return 0;
        repl.assign(label);
        return end - pos;
    };

    // 3. Anthropic, OpenAI, Stripe keys
    const std::size_t api_min = opts.strict_min_len ? 10u : 6u;
    for (std::string_view pfx : {"sk-ant-", "sk-proj-", "sk-live-", "sk_test_", "rk_live_"}) {
        if (std::size_t n = match_pfx(pfx, api_min, is_word_token_char, "[REDACTED:API_KEY]")) return n;
    }

    // 4. GitHub & GitLab tokens
    if (std::size_t n = match_pfx("github_pat_", opts.strict_min_len ? 20u : 3u, is_word_token_char, "[REDACTED:GITHUB_TOKEN]")) return n;
    const std::size_t gh_min = opts.strict_min_len ? 16u : 3u;
    for (std::string_view pfx : {"ghp_", "gho_", "ghu_", "ghs_", "ghr_"}) {
        if (std::size_t n = match_pfx(pfx, gh_min, is_alnum, "[REDACTED:GITHUB_TOKEN]")) return n;
    }
    if (std::size_t n = match_pfx("glpat-", opts.strict_min_len ? 10u : 3u, is_word_token_char, "[REDACTED:GITLAB_TOKEN]")) return n;

    // 5. Slack tokens
    for (std::string_view pfx : {"xoxb-", "xoxp-", "xoxa-", "xoxr-", "xoxs-"}) {
        if (std::size_t n = match_pfx(pfx, 10u, is_word_token_char, "[REDACTED:SLACK_TOKEN]")) return n;
    }

    // 6. AWS Access Keys (AKIA / ASIA + 16 upper-alnum)
    if (at_boundary(s, pos) && pos + 20 <= s.size() &&
        (s.substr(pos, 4) == "AKIA" || s.substr(pos, 4) == "ASIA") &&
        all_chars(s, pos + 4, 16, is_upper_alnum) &&
        (pos + 20 == s.size() || !is_word_token_char(static_cast<unsigned char>(s[pos + 20])))) {
        repl.assign("[REDACTED:AWS_ACCESS_KEY]");
        return 20;
    }

    // 7. Google API key (AIza + 35)
    if (at_boundary(s, pos) && pos + 39 <= s.size() && s.substr(pos, 4) == "AIza" &&
        all_chars(s, pos + 4, 35, is_word_token_char)) {
        repl.assign("[REDACTED:GOOGLE_API_KEY]");
        return 39;
    }

    auto scan_word = [&](std::size_t p) {
        while (p < s.size() && is_word_token_char(static_cast<unsigned char>(s[p]))) ++p;
        return p;
    };

    // 8. JWTs (eyJ...\.eyJ...\....)
    if (at_boundary(s, pos) && pos + 24 <= s.size() && s.substr(pos, 3) == "eyJ") {
        const std::size_t p1 = scan_word(pos + 3);
        const std::size_t p2 = (p1 - pos >= 11 && p1 + 5 < s.size() && s.substr(p1, 4) == ".eyJ") ? scan_word(p1 + 4) : 0;
        const std::size_t p3 = (p2 > 0 && p2 - p1 >= 12 && p2 + 1 < s.size() && s[p2] == '.') ? scan_word(p2 + 1) : 0;
        if (p3 > 0 && p3 - (p2 + 1) >= 6) {
            repl.assign("[REDACTED:JWT]");
            return p3 - pos;
        }
    }

    // 9. Discord Bot tokens ([MN][A-Za-z0-9_-]{23,28}\.[A-Za-z0-9_-]{6}\.[A-Za-z0-9_-]{25,})
    if (at_boundary(s, pos) && pos + 58 <= s.size() && (s[pos] == 'M' || s[pos] == 'N')) {
        const std::size_t p1 = scan_word(pos + 1);
        const std::size_t p2 = (p1 - pos >= 24 && p1 - pos <= 29 && p1 < s.size() && s[p1] == '.') ? scan_word(p1 + 1) : 0;
        const std::size_t p3 = (p2 > 0 && p2 - (p1 + 1) == 6 && p2 < s.size() && s[p2] == '.') ? scan_word(p2 + 1) : 0;
        if (p3 > 0 && p3 - (p2 + 1) >= 25) {
            repl.assign("[REDACTED:DISCORD_TOKEN]");
            return p3 - pos;
        }
    }

    // 10. HTTP Bearer / Basic credential headers
    const std::size_t auth_min = opts.strict_min_len ? 8u : 6u;
    for (std::string_view scheme : {"bearer ", "basic "}) {
        if (at_boundary(s, pos) && ci_match(s, pos, scheme)) {
            std::size_t tok_start = pos + scheme.size();
            while (tok_start < s.size() && s[tok_start] == ' ') ++tok_start;
            std::size_t tok_end = tok_start;
            while (tok_end < s.size() && is_token_char(static_cast<unsigned char>(s[tok_end]))) ++tok_end;
            if (tok_end - tok_start >= auth_min) {
                repl.assign(s.data() + pos, tok_start - pos);
                repl.append("[REDACTED:AUTH_TOKEN]");
                return tok_end - pos;
            }
        }
    }

    // 11. URL credentials: scheme://user:secret@host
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

inline std::string scrub_structural(std::string_view input, const StructuralOptions& opts = {}) {
    std::string out;
    out.reserve(input.size());
    std::string repl;
    for (std::size_t i = 0; i < input.size();) {
        if (might_start_structural(input[i])) {
            if (const std::size_t n = match_structural(input, i, repl, opts); n > 0) {
                out.append(repl);
                i += n;
                continue;
            }
        }
        out.push_back(input[i]);
        ++i;
    }
    return out;
}

inline bool contains_structural_secret(std::string_view input) noexcept {
    if (pem_scan::contains_private_key_marker(input)) return true;
    StructuralOptions opts;
    opts.strict_min_len = false;
    std::string repl;
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (might_start_structural(input[i]) && match_structural(input, i, repl, opts) > 0) return true;
    }
    return false;
}

// Streaming holdback helper: returns true if a trailing word could be the start of a structural secret.
inline bool could_be_secret_word(std::string_view word) noexcept {
    if (word.empty()) return false;
    if (word.find("://") != std::string_view::npos || word.back() == ':' ||
        (word.size() >= 2 && word.substr(word.size() - 2) == ":/")) {
        return true;
    }
    static constexpr std::string_view kMarkers[] = {
        "-----begin", "bearer", "basic", "age-secret-key-", "nxkey-secret-v2-",
        "sk-ant-", "sk-proj-", "sk-live-", "sk_test_", "rk_live_",
        "github_pat_", "ghp_", "gho_", "ghu_", "ghs_", "ghr_", "glpat-",
        "xoxb-", "xoxp-", "xoxa-", "xoxr-", "xoxs-",
        "akia", "asia", "aiza", "eyj",
    };
    for (std::string_view m : kMarkers) {
        const std::size_t n = std::min(word.size(), m.size());
        if (pem_scan::ci_starts_with(m, word.substr(0, n)) || pem_scan::ci_starts_with(word, m)) return true;
    }
    return false;
}

} // namespace nexus::app::structural_scan
