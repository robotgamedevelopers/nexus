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

inline bool is_env_name_char(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

inline bool might_start_structural(char c) noexcept {
    return c == '-' || c == '"' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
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
    {"sk-svcacct-", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"sk-live-", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"sk_live_", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"sk_test_", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"rk_live_", 6u, false, TailChars::word, "[REDACTED:API_KEY]"},
    {"whsec_", 12u, false, TailChars::word, "[REDACTED:API_KEY]"},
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
    {"xapp-", 10u, false, TailChars::word, "[REDACTED:SLACK_TOKEN]"},
    // Package registry, ML, and cloud provider tokens
    {"npm_", 16u, false, TailChars::alnum, "[REDACTED:NPM_TOKEN]"},
    {"pypi-", 16u, false, TailChars::word, "[REDACTED:PYPI_TOKEN]"},
    {"hf_", 16u, false, TailChars::alnum, "[REDACTED:HF_TOKEN]"},
    {"dop_v1_", 16u, false, TailChars::alnum, "[REDACTED:DO_TOKEN]"},
    {"doo_v1_", 16u, false, TailChars::alnum, "[REDACTED:DO_TOKEN]"},
};

inline constexpr std::string_view kAuthSchemes[] = {"bearer ", "basic "};
inline constexpr std::string_view kFixedShapeLeads[] = {"-----begin", "akia", "asia", "aiza", "eyj"};


// Classify POSIX uppercase environment variable names that carry secrets (secrets/no-env-print).
// Splits on '_' into segments so non-secret names (PATH, HOME, SSH_AUTH_SOCK, PUBLIC_KEY, TOKEN_COUNT,
// PASSWORD_FILE, HAS_KEY) are never falsely redacted.
inline bool is_secret_env_name(std::string_view name) noexcept {
    if (name.size() < 3 || name.size() > 128) return false;
    if (name[0] < 'A' || name[0] > 'Z') return false;
    std::size_t seg_count = 0;
    std::string_view last_seg;
    bool has_public = false;
    bool has_direct_secret = false;
    bool has_pat = false;
    bool has_private = false;
    bool has_private_mate = false;
    bool has_key = false;
    bool has_key_qualifier = false;

    std::size_t i = 0;
    while (i < name.size()) {
        while (i < name.size() && name[i] == '_') ++i;
        if (i >= name.size()) break;
        const std::size_t start = i;
        while (i < name.size() && name[i] != '_') {
            if (!is_env_name_char(static_cast<unsigned char>(name[i]))) return false;
            ++i;
        }
        const std::string_view seg = name.substr(start, i - start);
        last_seg = seg;
        ++seg_count;

        if (seg == "PUBLIC" || seg == "PUB") {
            has_public = true;
        } else if (seg == "SECRET" || seg == "SECRETS" || seg == "PASSWORD" || seg == "PASSWD" ||
                   seg == "PASS" || seg == "TOKEN" || seg == "TOKENS" || seg == "APIKEY" ||
                   seg == "CREDENTIAL" || seg == "CREDENTIALS" || seg == "CREDS" || seg == "BEARER" ||
                   seg == "JWT" || seg == "PRIVKEY" || seg == "DSN" || seg == "COOKIE" ||
                   seg == "COOKIES") {
            has_direct_secret = true;
        } else if (seg == "PAT") {
            has_pat = true;
        } else if (seg == "PRIVATE") {
            has_private = true;
            has_key_qualifier = true;
        }

        if (seg == "KEY") {
            has_key = true;
            has_private_mate = true;
        } else if (seg == "PEM" || seg == "CERT" || seg == "SIGNING") {
            has_private_mate = true;
        }

        if (seg == "API" || seg == "ACCESS" || seg == "SECRET" || seg == "SIGNING" ||
            seg == "ENCRYPTION" || seg == "ENCRYPT" || seg == "MASTER" || seg == "AUTH" ||
            seg == "SESSION" || seg == "SSH" || seg == "AGE" || seg == "SOPS" || seg == "VAULT" ||
            seg == "CLIENT" || seg == "APP" || seg == "BOT" || seg == "WEBHOOK" ||
            seg == "SERVICE" || seg == "ADMIN" || seg == "ROOT" || seg == "DB" ||
            seg == "DATABASE" || seg == "REDIS" || seg == "OPENAI" || seg == "ANTHROPIC" ||
            seg == "CLAUDE" || seg == "STRIPE" || seg == "AWS" || seg == "GCP" || seg == "AZURE" ||
            seg == "GOOGLE" || seg == "GITHUB" || seg == "GITLAB" || seg == "DISCORD" ||
            seg == "SLACK" || seg == "MOX" || seg == "BSKY" || seg == "BLUESKY" ||
            seg == "NEXUS" || seg == "NOVA") {
            has_key_qualifier = true;
        }
    }
    if (seg_count == 0 || has_public) return false;
    if (last_seg == "PATH" || last_seg == "DIR" || last_seg == "FILE" || last_seg == "FILES" ||
        last_seg == "SOCK" || last_seg == "PORT" || last_seg == "HOST" || last_seg == "HOSTNAME" ||
        last_seg == "USER" || last_seg == "USERNAME" || last_seg == "NAME" || last_seg == "COUNT" ||
        last_seg == "LEN" || last_seg == "LENGTH" || last_seg == "SIZE" || last_seg == "TIMEOUT" ||
        last_seg == "TTL" || last_seg == "MODE" || last_seg == "TYPE" || last_seg == "FORMAT" ||
        last_seg == "ENABLED" || last_seg == "ENABLE" || last_seg == "DISABLE" ||
        last_seg == "DISABLED" || last_seg == "DEBUG" || last_seg == "VERSION" ||
        last_seg == "PUBLIC" || last_seg == "PUB" || last_seg == "FINGERPRINT" ||
        last_seg == "ID" || last_seg == "IDS" || last_seg == "PREFIX" || last_seg == "SUFFIX" ||
        last_seg == "HEADER" || last_seg == "FIELD" || last_seg == "LABEL" || last_seg == "URL") {
        return false;
    }
    return has_direct_secret || (has_pat && seg_count >= 2) || (has_private && has_private_mate) ||
           (has_key && has_key_qualifier);
}

inline bool is_already_redacted_value(std::string_view val) noexcept {
    if (val.size() >= 2 && ((val.front() == '"' && val.back() == '"') ||
                            (val.front() == '\'' && val.back() == '\''))) {
        val = val.substr(1, val.size() - 2);
    } else if (val.size() >= 4 && val.substr(0, 2) == "\\\"" && val.substr(val.size() - 2) == "\\\"") {
        val = val.substr(2, val.size() - 4);
    }
    if (val.empty()) return true;
    if (val.size() >= 11 && val.substr(0, 10) == "[REDACTED:" && val.back() == ']') return true;
    if (val.size() >= 3 && val.front() == '<' && val.back() == '>') {
        for (std::size_t i = 1; i + 1 < val.size(); ++i) {
            if (!is_word_token_char(static_cast<unsigned char>(val[i]))) return false;
        }
        return true;
    }
    return false;
}

inline bool at_env_assignment_boundary(std::string_view s, std::size_t pos) noexcept {
    if (pos == 0) return true;
    const char prev = s[pos - 1];
    if (prev == '\n' || prev == '\r' || prev == '"') return true;
    if (pos >= 2 && s[pos - 2] == '\\' && (prev == 'n' || prev == 'r')) return true;
    if (prev != ' ' && prev != '\t') return false;
    const std::size_t limit = (pos > 64) ? (pos - 64) : 0;
    std::size_t line_start = pos;
    while (line_start > limit) {
        const char ch = s[line_start - 1];
        if (ch == '\n' || ch == '\r' || ch == '"') break;
        if (line_start >= 2 && s[line_start - 2] == '\\' && (ch == 'n' || ch == 'r')) break;
        --line_start;
    }
    std::string_view prefix = s.substr(line_start, pos - line_start);
    while (!prefix.empty() && (prefix.front() == ' ' || prefix.front() == '\t')) prefix.remove_prefix(1);
    if (prefix.empty()) return true;
    while (!prefix.empty() && (prefix.back() == ' ' || prefix.back() == '\t')) prefix.remove_suffix(1);
    return prefix == "export" || prefix == "declare -x" || prefix == "declare -rx" ||
           prefix == "declare -xr" || prefix == "typeset -x";
}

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
        if (at_boundary(s, pos) && ci_match(s, pos, scheme)) {
            std::size_t tok_start = pos + scheme.size();
            while (tok_start < s.size() && s[tok_start] == ' ') ++tok_start;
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

    // 9. Environment-dump assignments: VAR_NAME=value (env, printenv, export -p, declare -x, .env, JSON stdout)
    if (s[pos] >= 'A' && s[pos] <= 'Z' && at_env_assignment_boundary(s, pos)) {
        std::size_t eq = pos;
        while (eq < s.size() && is_env_name_char(static_cast<unsigned char>(s[eq])) && (eq - pos) <= 128) ++eq;
        if (eq < s.size() && s[eq] == '=' && is_secret_env_name(s.substr(pos, eq - pos))) {
            const std::size_t val_start = eq + 1;
            if (val_start < s.size()) {
                std::size_t val_end = val_start;
                if (s[val_start] == '"' || s[val_start] == '\'') {
                    const char q = s[val_start];
                    std::size_t p = val_start + 1;
                    while (p < s.size() && s[p] != '\n' && s[p] != '\r') {
                        if (q == '"' && s[p] == '\\' && p + 1 < s.size() && s[p + 1] != '\n' && s[p + 1] != '\r') {
                            p += 2;
                            continue;
                        }
                        if (s[p] == q) {
                            ++p;
                            break;
                        }
                        ++p;
                    }
                    val_end = p;
                } else if (val_start + 1 < s.size() && s[val_start] == '\\' && s[val_start + 1] == '"') {
                    std::size_t p = val_start + 2;
                    while (p < s.size() && s[p] != '\n' && s[p] != '\r') {
                        if (s[p] == '\\' && p + 1 < s.size()) {
                            if (s[p + 1] == '"') {
                                p += 2;
                                break;
                            }
                            if (s[p + 1] == 'n' || s[p + 1] == 'r') break;
                            p += 2;
                            continue;
                        }
                        if (s[p] == '"') break;
                        ++p;
                    }
                    val_end = p;
                } else {
                    std::size_t p = val_start;
                    while (p < s.size() && s[p] != '\n' && s[p] != '\r' && s[p] != '"') {
                        if (s[p] == '\\' && p + 1 < s.size() && (s[p + 1] == 'n' || s[p + 1] == 'r')) break;
                        ++p;
                    }
                    val_end = p;
                }
                if (val_end > val_start && !is_already_redacted_value(s.substr(val_start, val_end - val_start))) {
                    repl.assign(s.data() + pos, val_start - pos);
                    repl.append("[REDACTED:ENV_SECRET]");
                    return val_end - pos;
                }
            }
        }
    }

    // 10. JSON-encoded environment-dump pairs: "VAR_NAME": "value"
    if (s[pos] == '"' && pos + 6 < s.size() && s[pos + 1] >= 'A' && s[pos + 1] <= 'Z') {
        std::size_t k_end = pos + 1;
        while (k_end < s.size() && is_env_name_char(static_cast<unsigned char>(s[k_end])) &&
               (k_end - (pos + 1)) <= 128) {
            ++k_end;
        }
        if (k_end < s.size() && s[k_end] == '"' && is_secret_env_name(s.substr(pos + 1, k_end - (pos + 1)))) {
            std::size_t p = k_end + 1;
            while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
            if (p < s.size() && s[p] == ':') {
                ++p;
                while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
                if (p < s.size() && s[p] == '"') {
                    const std::size_t val_open = p;
                    ++p;
                    while (p < s.size() && s[p] != '\n' && s[p] != '\r') {
                        if (s[p] == '\\' && p + 1 < s.size()) {
                            p += 2;
                            continue;
                        }
                        if (s[p] == '"') break;
                        ++p;
                    }
                    if (p < s.size() && s[p] == '"') {
                        const std::string_view raw_val = s.substr(val_open + 1, p - (val_open + 1));
                        if (!raw_val.empty() && !is_already_redacted_value(raw_val)) {
                            repl.assign(s.data() + pos, (val_open + 1) - pos);
                            repl.append("[REDACTED:ENV_SECRET]\"");
                            return (p + 1) - pos;
                        }
                    }
                }
            }
        }
    }

    return 0;
}

inline std::string scrub_structural(std::string_view input, const StructuralOptions& opts = {},
                                    std::vector<std::size_t>* cuts = nullptr) {
    RedactionCutMap map(cuts);
    std::string out;
    out.reserve(input.size());
    std::string repl;
    for (std::size_t i = 0; i < input.size();) {
        if (might_start_structural(input[i])) {
            if (const std::size_t n = match_structural(input, i, repl, opts); n > 0) {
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


// Streaming holdback for incomplete environment-dump lines or JSON secret-key pairs (capped at 4096 bytes).
inline std::size_t env_tail_holdback_len(std::string_view tail) noexcept {
    if (tail.empty()) return 0;
    const std::size_t max_scan = std::min<std::size_t>(tail.size(), 4096u);
    const std::size_t min_start = tail.size() - max_scan;
    std::size_t line_start = tail.size();
    while (line_start > min_start) {
        const char ch = tail[line_start - 1];
        if (ch == '\n' || ch == '\r') break;
        if (line_start >= 2 && tail[line_start - 2] == '\\' && (ch == 'n' || ch == 'r')) break;
        --line_start;
    }
    const std::string_view line = tail.substr(line_start);
    if (line.empty()) return 0;

    // 1. Line has an in-progress secret env assignment (VAR_NAME=value...)
    for (std::size_t eq = line.find('='); eq != std::string_view::npos; eq = line.find('=', eq + 1)) {
        if (eq == 0) continue;
        std::size_t var_start = eq;
        while (var_start > 0 && is_env_name_char(static_cast<unsigned char>(line[var_start - 1]))) --var_start;
        if (var_start < eq && is_secret_env_name(line.substr(var_start, eq - var_start)) &&
            at_env_assignment_boundary(tail, line_start + var_start)) {
            return tail.size() - (line_start + var_start);
        }
    }

    // 2. Line has an in-progress JSON secret-env pair ("VAR_NAME": "val...) — scan left-to-right so
    // an opening quote on an uppercase value never preempts its enclosing secret key pair.
    for (std::size_t q = line.find('"'); q != std::string_view::npos; ) {
        if (q + 1 < line.size() && line[q + 1] >= 'A' && line[q + 1] <= 'Z') {
            std::size_t k_end = q + 1;
            while (k_end < line.size() && is_env_name_char(static_cast<unsigned char>(line[k_end])) &&
                   (k_end - (q + 1)) <= 128) {
                ++k_end;
            }
            if (k_end == line.size()) {
                return tail.size() - (line_start + q);
            }
            if (line[k_end] == '"' && is_secret_env_name(line.substr(q + 1, k_end - (q + 1)))) {
                std::size_t p = k_end + 1;
                while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
                if (p == line.size()) return tail.size() - (line_start + q);
                if (line[p] == ':') {
                    ++p;
                    while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
                    if (p == line.size()) return tail.size() - (line_start + q);
                    if (line[p] == '"') {
                        ++p;
                        bool closed = false;
                        while (p < line.size()) {
                            if (line[p] == '\\' && p + 1 < line.size()) {
                                p += 2;
                                continue;
                            }
                            if (line[p] == '"') {
                                closed = true;
                                break;
                            }
                            ++p;
                        }
                        if (!closed) return tail.size() - (line_start + q);
                        if (p + 1 == line.size()) return 0u;
                        q = line.find('"', p + 1);
                        continue;
                    }
                }
            }
        }
        q = line.find('"', q + 1);
    }

    // 3. Line ends with an uppercase env-name prefix that may be split before '='
    if (is_env_name_char(static_cast<unsigned char>(line.back()))) {
        std::size_t var_start = line.size();
        while (var_start > 0 && is_env_name_char(static_cast<unsigned char>(line[var_start - 1]))) --var_start;
        if (var_start < line.size() && line[var_start] >= 'A' && line[var_start] <= 'Z' &&
            (line.size() - var_start) <= 128 && at_env_assignment_boundary(tail, line_start + var_start)) {
            return tail.size() - (line_start + var_start);
        }
    }
    if (line.back() == '"') return 1u;
    return 0;
}

} // namespace nexus::app::structural_scan
