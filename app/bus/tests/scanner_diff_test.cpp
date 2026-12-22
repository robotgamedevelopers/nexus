// Fable H17: the linear scan_prefix and scan_pem_keys find exactly what the quadratic ones they replaced found.
// The old two are copied below unchanged (app/bus/scanner.cpp at v2 3a1bf82d7). Seeded random texts are drawn
// from adversarial alphabets: glued prefixes, tail characters, characters a tail stops at, separators that do
// and do not count as a boundary, and PEM header pieces split across lines. Every finding (rule, offset, length)
// must match, in order. Unit: no clock, no files, a fixed seed.
#include "scanner_detail.h"
#include "traits.h"

#include <cstdio>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

using nexus::app::bus::ScanFinding;

// ---- the old versions, verbatim ----------------------------------------------------------------------------

bool old_is_tok_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
}

bool old_is_ident_boundary_before(std::string_view text, std::size_t pos) {
    return pos == 0 || !old_is_tok_char(text[pos - 1]);
}

void old_scan_prefix(std::string_view text, std::string_view prefix, std::string_view rule,
                     std::size_t min_tail, bool (*pred)(char), std::vector<ScanFinding>& out) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto hit = text.find(prefix, pos);
        if (hit == std::string_view::npos) break;
        const std::size_t tail_start = hit + prefix.size();
        std::size_t end = tail_start;
        while (end < text.size() && pred(text[end])) ++end;
        if (end - tail_start >= min_tail && old_is_ident_boundary_before(text, hit)) {
            out.push_back(ScanFinding{std::string(rule), hit, end - hit});
            pos = end;
        } else {
            pos = hit + 1;
        }
    }
}

void old_scan_pem_keys(std::string_view text, std::vector<ScanFinding>& out) {
    std::size_t pos = 0;
    constexpr std::string_view kBegin = "-----BEGIN ";
    constexpr std::string_view kPriv = "PRIVATE KEY-----";
    constexpr std::string_view kEndPrefix = "-----END ";
    while (pos < text.size()) {
        const auto hit = text.find(kBegin, pos);
        if (hit == std::string_view::npos) break;
        const auto header_end = text.find(kPriv, hit + kBegin.size());
        const auto nl = text.find('\n', hit);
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

// ---- the tail predicates the scanner uses (one of them, the bearer set, has characters that are a boundary) --

bool is_upper_alnum(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
bool is_gh_tail(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }
bool is_slack_tail(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; }
bool is_bearer_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-' || c == '+' || c == '/' || c == '=';
}

struct PrefixCase {
    std::string_view prefix;
    bool (*pred)(char);
    std::vector<std::string> alphabet;
};

int g_checks = 0;
int g_failed = 0;

bool same(const std::vector<ScanFinding>& a, const std::vector<ScanFinding>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (a[i].rule != b[i].rule || a[i].offset != b[i].offset || a[i].length != b[i].length) return false;
    }
    return true;
}

std::string draw(std::mt19937& rng, const std::vector<std::string>& alphabet, std::size_t max_pieces) {
    std::uniform_int_distribution<std::size_t> count(0, max_pieces);
    std::uniform_int_distribution<std::size_t> pick(0, alphabet.size() - 1);
    std::string out;
    for (std::size_t i = count(rng); i > 0; --i) out += alphabet[pick(rng)];
    return out;
}

void report(const char* what, const std::string& text, std::size_t min_tail) {
    ++g_failed;
    if (g_failed <= 5) {
        std::fprintf(stderr, "CHECK FAILED: %s differs (min_tail %zu) on text of %zu bytes: \"%s\"\n", what, min_tail,
                     text.size(), text.size() <= 200 ? text.c_str() : "(long)");
    }
}

} // namespace

int main() {
    std::mt19937 rng(0x48313720u);  // fixed seed: the same texts every run

    const std::vector<PrefixCase> cases = {
        {"AKIA", is_upper_alnum, {"AKIA", "AKI", "A", "K", "I", "Z", "7", "x", "-", "_", " ", "\n", "/"}},
        {"sk-", old_is_tok_char, {"sk-", "s", "k", "-", "a", ".", "_", "9", " ", "/", "+", "\n"}},
        {"ghp_", is_gh_tail, {"ghp_", "gh", "p_", "_", "g", "x", "-", ".", " ", "0"}},
        {"xoxb-", is_slack_tail, {"xoxb-", "xox", "b-", "-", "x", "_", ".", " ", "Q"}},
        {"NXKEY-SECRET-V2-", is_bearer_char, {"NXKEY-SECRET-V2-", "NXKEY-", "/", "+", "=", "a", "-", " ", "\n", "."}},
    };
    const std::vector<std::string> pem_alphabet = {
        "-----BEGIN ", "PRIVATE KEY-----", "-----END ", "-----", "-", "BEGIN ", "PRIVATE KEY", "\n", "x", " ", "RSA ",
    };

    constexpr int kRounds = 4000;
    for (int round = 0; round < kRounds; ++round) {
        const std::size_t max_pieces = round % 10 == 0 ? 400 : 40;
        for (const auto& c : cases) {
            const std::string text = draw(rng, c.alphabet, max_pieces);
            const std::size_t min_tail = std::uniform_int_distribution<std::size_t>(0, 24)(rng);
            std::vector<ScanFinding> before, after;
            old_scan_prefix(text, c.prefix, "rule", min_tail, c.pred, before);
            nexus::app::bus::detail::scan_prefix(text, c.prefix, "rule", min_tail, c.pred, after);
            ++g_checks;
            if (!same(before, after)) report(std::string(c.prefix).c_str(), text, min_tail);
        }
        const std::string pem = draw(rng, pem_alphabet, max_pieces);
        std::vector<ScanFinding> before, after;
        old_scan_pem_keys(pem, before);
        nexus::app::bus::detail::scan_pem_keys(pem, after);
        ++g_checks;
        if (!same(before, after)) report("pem", pem, 0);
    }
    std::printf("app_bus_scanner_diff_test: %d texts compared, %d differ\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
