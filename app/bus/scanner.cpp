#include "scanner_detail.h"
#include "traits.h"
#include "common/structural_scan.h"

#include <algorithm>
#include <array>

namespace nexus::app::bus {

namespace {

bool is_tok_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

bool is_upper_alnum(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
bool is_ident_boundary_before(std::string_view text, std::size_t pos) {
    return pos == 0 || !is_tok_char(text[pos - 1]);
}

// The first place at or after `start` that `needle` is found, remembered between calls whose starts only grow,
// so a scan that asks again from a little further on does not search the same text again (fable H17: a text
// of many prefixes, or of many "-----BEGIN " on one line, took time in the square of its length).
class NextFind {
public:
    std::size_t get(std::string_view text, std::string_view needle, std::size_t start) {
        if (!valid_ || start < from_ || (at_ != std::string_view::npos && start > at_)) {
            from_ = start;
            at_ = text.find(needle, start);
            valid_ = true;
        }
        return at_;
    }

private:
    bool valid_ = false;
    std::size_t from_ = 0;
    std::size_t at_ = std::string_view::npos;
};

void scan_prefix(std::string_view text, std::string_view prefix, std::string_view rule,
                 std::size_t min_tail, bool (*pred)(char), std::vector<ScanFinding>& out) {
    std::size_t pos = 0;
    // The last run of tail characters measured: every character of [run_from, run_end) passes pred and the one
    // at run_end does not. A later tail that starts inside it ends where it ends, so no character is read twice.
    std::size_t run_from = 1, run_end = 0;
    while (pos < text.size()) {
        const auto hit = text.find(prefix, pos);
        if (hit == std::string_view::npos) break;
        const std::size_t tail_start = hit + prefix.size();
        std::size_t end = tail_start;
        if (run_from <= tail_start && tail_start <= run_end) {
            end = run_end;
        } else {
            while (end < text.size() && pred(text[end])) ++end;
            run_from = tail_start;
            run_end = end;
        }
        if (end - tail_start >= min_tail && is_ident_boundary_before(text, hit)) {
            out.push_back(ScanFinding{std::string(rule), hit, end - hit});
            pos = end;
        } else {
            pos = hit + 1;
        }
    }
}

bool is_slack_tail(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; }
bool is_gh_tail(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

bool is_bearer_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-' || c == '+' || c == '/' || c == '=';
}

// Whether what a field named like a secret is set to is one, or a name, a call or a path that code sets it to, or a word.
bool looks_like_secret_value(std::string_view val) {
    while (!val.empty() && (val.front() == '=' || val.front() == '!')) val.remove_prefix(1);
    if (val.size() < 12) return false;
    constexpr std::string_view kCode = "()[]{}<>$`|\\&*";
    const bool code = val.find_first_of(kCode) != std::string_view::npos || val.find("::") != std::string_view::npos ||
                      val.find("//") != std::string_view::npos || val.find("->") != std::string_view::npos;
    if (code) {     // a credential written out inside it is still one
        std::size_t from = 0;
        for (std::size_t i = 0; i <= val.size(); ++i) {
            if (i < val.size() && is_bearer_char(val[i])) continue;
            if (structural_scan::looks_like_credential(val.substr(from, i - from))) return true;
            from = i + 1;
        }
        return false;
    }
    if (structural_scan::looks_like_credential(val, 12)) return true;
    // A password a person made: letters, digits and a sign no name has.
    const auto has = [&](auto pred) { return std::any_of(val.begin(), val.end(), pred); };
    return val.find_first_of("!@#%^?") != std::string_view::npos && has([](char c) { return c >= '0' && c <= '9'; }) &&
           has([](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
}

void scan_pem_keys(std::string_view text, std::vector<ScanFinding>& out) {
    std::size_t pos = 0;
    constexpr std::string_view kBegin = "-----BEGIN ";
    constexpr std::string_view kPriv = "PRIVATE KEY-----";
    constexpr std::string_view kEndPrefix = "-----END ";
    NextFind next_priv, next_nl;
    while (pos < text.size()) {
        const auto hit = text.find(kBegin, pos);
        if (hit == std::string_view::npos) break;
        const auto header_end = next_priv.get(text, kPriv, hit + kBegin.size());
        const auto nl = next_nl.get(text, "\n", hit);
        if (header_end == std::string_view::npos || (nl != std::string_view::npos && header_end > nl)) {
            pos = hit + kBegin.size();
            continue;
        }
        std::size_t span_end = text.size();
        if (const auto end_hdr = text.find(kEndPrefix, header_end + kPriv.size()); end_hdr != std::string_view::npos) {
            if (const auto tail = text.find("-----", end_hdr + kEndPrefix.size()); tail != std::string_view::npos) {
                span_end = tail + 5;
            }
        }
        out.push_back(ScanFinding{"pem_private_key", hit, span_end - hit});
        pos = span_end;
    }
}

char ascii_tolower_ch(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::size_t find_ci(std::string_view hay, std::string_view lower_needle, std::size_t from) noexcept {
    if (lower_needle.empty()) return from <= hay.size() ? from : std::string_view::npos;
    if (hay.size() < lower_needle.size() || from > hay.size() - lower_needle.size()) return std::string_view::npos;
    const char first = lower_needle[0];
    const std::size_t limit = hay.size() - lower_needle.size();
    for (std::size_t i = from; i <= limit; ++i) {
        if (ascii_tolower_ch(hay[i]) != first) continue;
        bool eq = true;
        for (std::size_t j = 1; j < lower_needle.size(); ++j) {
            if (ascii_tolower_ch(hay[i + j]) != lower_needle[j]) {
                eq = false;
                break;
            }
        }
        if (eq) return i;
    }
    return std::string_view::npos;
}

void scan_bearer_and_kv(std::string_view text, std::vector<ScanFinding>& out) {
    // "bearer <token>"
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto hit = find_ci(text, "bearer ", pos);
        if (hit == std::string_view::npos) break;
        std::size_t tstart = hit + 7;
        while (tstart < text.size() && text[tstart] == ' ') ++tstart;
        std::size_t tend = tstart;
        while (tend < text.size() && is_bearer_char(text[tend])) ++tend;
        if (tend > tstart && structural_scan::looks_like_credential(text.substr(tstart, tend - tstart))) {
            out.push_back(ScanFinding{"bearer_token", tstart, tend - tstart});
        }
        pos = std::max(hit + 7, tend);
    }

    static constexpr std::array<std::pair<const char*, const char*>, 12> kFields{{
        {"access_token", "kv_access_token"},
        {"access-token", "kv_access_token"},
        {"api_key", "kv_api_key"},
        {"bot_token", "kv_bot_token"},
        {"client_secret", "kv_client_secret"},
        {"client-secret", "kv_client_secret"},
        {"oauth_token", "kv_oauth_token"},
        {"oauth-token", "kv_oauth_token"},
        {"password", "kv_password"},
        {"refresh_token", "kv_refresh_token"},
        {"refresh-token", "kv_refresh_token"},
        {"secret", "kv_secret"},
    }};
    for (const auto& [name, rule] : kFields) {
        const std::string_view key_sv(name);
        std::size_t fpos = 0;
        while (fpos < text.size()) {
            const auto hit = find_ci(text, key_sv, fpos);
            if (hit == std::string_view::npos) break;
            if (hit > 0 && is_tok_char(text[hit - 1])) {
                fpos = hit + key_sv.size();
                continue;
            }
            std::size_t p = hit + key_sv.size();
            while (p < text.size() && text[p] == ' ') ++p;
            if (p >= text.size() || (text[p] != '=' && text[p] != ':')) {
                fpos = hit + key_sv.size();
                continue;
            }
            ++p;
            while (p < text.size() && (text[p] == ' ' || text[p] == '"' || text[p] == '\'')) ++p;
            std::size_t vend = p;
            while (vend < text.size() && static_cast<unsigned char>(text[vend]) > 0x20 &&
                   text[vend] != '"' && text[vend] != '\'' && text[vend] != ',' && text[vend] != ';') {
                ++vend;
            }
            const auto val = text.substr(p, vend - p);
            if (looks_like_secret_value(val) && val.rfind("[REDACTED", 0) != 0 && val != "<redacted>") {
                out.push_back(ScanFinding{rule, p, vend - p});
            }
            fpos = std::max(hit + key_sv.size(), vend);
        }
    }
}

} // namespace

void BuiltinSecretScanner::add_known_secret(std::string rule_name, std::string secret_value) {
    if (secret_value.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    known_.emplace_back(std::move(rule_name), std::move(secret_value));
}

ScanResult BuiltinSecretScanner::scan(std::string_view text, SecretPolicy policy) const {
    ScanScratch scratch;
    ScanResult res;
    scan_into(text, policy, scratch, res);
    return res;
}

void BuiltinSecretScanner::scan_into(std::string_view text, SecretPolicy policy,
                                     ScanScratch& scratch, ScanResult& res) const {
    res.clean = true;
    res.findings.clear();
    res.redacted_text.clear();
    if (text.empty()) return;

    scratch.raw.clear();
    auto& raw = scratch.raw;
    scan_prefix(text, "sk-ant-", "anthropic_api_key", 10, is_tok_char, raw);
    scan_prefix(text, "sk-", "api_key", 20, is_tok_char, raw);
    scan_prefix(text, "AKIA", "aws_access_key", 16, is_upper_alnum, raw);
    scan_prefix(text, "ASIA", "aws_session_key", 16, is_upper_alnum, raw);
    scan_prefix(text, "ghp_", "github_token", 16, is_gh_tail, raw);
    scan_prefix(text, "gho_", "github_token", 16, is_gh_tail, raw);
    scan_prefix(text, "ghu_", "github_token", 16, is_gh_tail, raw);
    scan_prefix(text, "ghs_", "github_token", 16, is_gh_tail, raw);
    scan_prefix(text, "ghr_", "github_token", 16, is_gh_tail, raw);
    scan_prefix(text, "github_pat_", "github_token", 20, is_gh_tail, raw);
    scan_prefix(text, "xoxb-", "slack_token", 10, is_slack_tail, raw);
    scan_prefix(text, "xoxp-", "slack_token", 10, is_slack_tail, raw);
    scan_prefix(text, "xoxa-", "slack_token", 10, is_slack_tail, raw);
    scan_prefix(text, "xoxr-", "slack_token", 10, is_slack_tail, raw);
    scan_prefix(text, "xoxs-", "slack_token", 10, is_slack_tail, raw);
    scan_prefix(text, "AGE-SECRET-KEY-1", "age_secret_key", 20, is_upper_alnum, raw);
    scan_prefix(text, "NXKEY-SECRET-V2-", "nexus_pq_secret_key", 16, is_bearer_char, raw);
    scan_pem_keys(text, raw);
    scan_bearer_and_kv(text, raw);

    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const auto& [rule, val] : known_) {
            std::size_t pos = 0;
            while (pos < text.size()) {
                const auto hit = text.find(val, pos);
                if (hit == std::string_view::npos) break;
                raw.push_back(ScanFinding{rule, hit, val.size()});
                pos = hit + val.size();
            }
        }
    }

    if (raw.empty()) {
        res.clean = true;
        if (policy == SecretPolicy::Redact) res.redacted_text.assign(text.data(), text.size());
        return;
    }

    std::sort(raw.begin(), raw.end(), [](const ScanFinding& a, const ScanFinding& b) {
        return a.offset < b.offset || (a.offset == b.offset && a.length > b.length);
    });
    for (const auto& f : raw) {
        if (!res.findings.empty()) {
            auto& prev = res.findings.back();
            const std::size_t prev_end = prev.offset + prev.length;
            if (f.offset < prev_end) {
                const std::size_t new_end = std::max(prev_end, f.offset + f.length);
                prev.length = new_end - prev.offset;
                continue;
            }
        }
        res.findings.push_back(f);
    }

    res.clean = false;
    if (policy == SecretPolicy::Redact) {
        std::size_t cursor = 0;
        for (const auto& f : res.findings) {
            res.redacted_text.append(text.substr(cursor, f.offset - cursor));
            res.redacted_text.append("[REDACTED:").append(f.rule).append("]");
            cursor = f.offset + f.length;
        }
        res.redacted_text.append(text.substr(cursor));
    }
}

namespace detail {

void scan_prefix(std::string_view text, std::string_view prefix, std::string_view rule, std::size_t min_tail,
                 bool (*pred)(char), std::vector<ScanFinding>& out) {
    ::nexus::app::bus::scan_prefix(text, prefix, rule, min_tail, pred, out);
}

void scan_pem_keys(std::string_view text, std::vector<ScanFinding>& out) {
    ::nexus::app::bus::scan_pem_keys(text, out);
}

} // namespace detail

} // namespace nexus::app::bus
