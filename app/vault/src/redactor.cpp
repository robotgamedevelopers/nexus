#include "nexus/vault/redactor.h"
#include "nexus/vault/crypto.h"

#include <algorithm>
#include <array>

namespace nexus::app::vault {
namespace {

bool is_token_char(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == '+' || c == '/' || c == '=' || c == '~';
}

bool is_word_token_char(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

bool is_b64url_char(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

bool is_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool is_upper_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

std::string url_encode(std::string_view s, bool upper) {
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        }
    }
    return out;
}

bool ci_match(std::string_view hay, std::size_t pos, std::string_view lower_needle) {
    if (pos + lower_needle.size() > hay.size()) return false;
    for (std::size_t i = 0; i < lower_needle.size(); ++i) {
        char c = hay[pos + i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != lower_needle[i]) return false;
    }
    return true;
}

bool at_boundary(std::string_view s, std::size_t pos) {
    return pos == 0 || !is_word_token_char(static_cast<unsigned char>(s[pos - 1]));
}

// Returns total length to replace at s[pos], plus replacement label; 0 if no structural secret starts here.
std::size_t match_structural(std::string_view s, std::size_t pos, std::string& repl) {
    // 1. PEM Private Keys: -----BEGIN ... PRIVATE KEY----- ... -----END ... PRIVATE KEY-----
    constexpr std::string_view kPemBegin = "-----BEGIN ";
    if (pos + kPemBegin.size() < s.size() && s.substr(pos, kPemBegin.size()) == kPemBegin) {
        const std::size_t line_end = s.find("PRIVATE KEY-----", pos + kPemBegin.size());
        const std::size_t nl = s.find('\n', pos + kPemBegin.size());
        if (line_end != std::string_view::npos && (nl == std::string_view::npos || line_end < nl)) {
            const std::size_t end_hdr = s.find("-----END ", line_end);
            if (end_hdr != std::string_view::npos) {
                const std::size_t end_tail = s.find("PRIVATE KEY-----", end_hdr);
                if (end_tail != std::string_view::npos) {
                    repl.assign("[REDACTED:PRIVATE_KEY]");
                    return (end_tail + 16) - pos;
                }
            }
            // Unclosed PEM private key in input buffer still scrubs to end
            repl.assign("[REDACTED:PRIVATE_KEY]");
            return s.size() - pos;
        }
    }

    // 2. age / NXKEY secret keys (case-insensitive for Bech32 age secret keys)
    for (std::string_view pfx : {"age-secret-key-pq-1", "age-secret-key-1", "nxkey-secret-v2-"}) {
        if (ci_match(s, pos, pfx)) {
            std::size_t end = pos + pfx.size();
            while (end < s.size() && is_token_char(static_cast<unsigned char>(s[end]))) ++end;
            if (end - (pos + pfx.size()) >= 16) {
                repl.assign("[REDACTED:PRIVATE_KEY]");
                return end - pos;
            }
        }
    }

    // 3. Anthropic, OpenAI, Stripe keys
    for (std::string_view pfx : {"sk-ant-", "sk-proj-", "sk-live-", "sk_test_", "rk_live_"}) {
        if (at_boundary(s, pos) && pos + pfx.size() <= s.size() && s.substr(pos, pfx.size()) == pfx) {
            std::size_t end = pos + pfx.size();
            while (end < s.size() && is_word_token_char(static_cast<unsigned char>(s[end]))) ++end;
            if (end - (pos + pfx.size()) >= 10) {
                repl.assign("[REDACTED:API_KEY]");
                return end - pos;
            }
        }
    }

    // 4. GitHub tokens
    if (at_boundary(s, pos) && pos + 11 <= s.size() && s.substr(pos, 11) == "github_pat_") {
        std::size_t end = pos + 11;
        while (end < s.size() && is_word_token_char(static_cast<unsigned char>(s[end]))) ++end;
        if (end - (pos + 11) >= 20) {
            repl.assign("[REDACTED:GITHUB_TOKEN]");
            return end - pos;
        }
    }
    for (std::string_view pfx : {"ghp_", "gho_", "ghu_", "ghs_", "ghr_"}) {
        if (at_boundary(s, pos) && pos + pfx.size() <= s.size() && s.substr(pos, pfx.size()) == pfx) {
            std::size_t end = pos + pfx.size();
            while (end < s.size() && is_alnum(static_cast<unsigned char>(s[end]))) ++end;
            if (end - (pos + pfx.size()) >= 16) {
                repl.assign("[REDACTED:GITHUB_TOKEN]");
                return end - pos;
            }
        }
    }

    // 5. Slack tokens
    for (std::string_view pfx : {"xoxb-", "xoxp-", "xoxa-", "xoxr-", "xoxs-"}) {
        if (at_boundary(s, pos) && pos + pfx.size() <= s.size() && s.substr(pos, pfx.size()) == pfx) {
            std::size_t end = pos + pfx.size();
            while (end < s.size() && is_word_token_char(static_cast<unsigned char>(s[end]))) ++end;
            if (end - (pos + pfx.size()) >= 10) {
                repl.assign("[REDACTED:SLACK_TOKEN]");
                return end - pos;
            }
        }
    }

    // 6. AWS Access Keys (AKIA / ASIA + 16 upper-alnum)
    if (at_boundary(s, pos) && pos + 20 <= s.size() &&
        (s.substr(pos, 4) == "AKIA" || s.substr(pos, 4) == "ASIA")) {
        bool ok = true;
        for (std::size_t k = 4; k < 20; ++k) {
            if (!is_upper_alnum(static_cast<unsigned char>(s[pos + k]))) {
                ok = false;
                break;
            }
        }
        if (ok && (pos + 20 == s.size() || !is_word_token_char(static_cast<unsigned char>(s[pos + 20])))) {
            repl.assign("[REDACTED:AWS_ACCESS_KEY]");
            return 20;
        }
    }

    // 7. Google API key (AIza + 35)
    if (at_boundary(s, pos) && pos + 39 <= s.size() && s.substr(pos, 4) == "AIza") {
        bool ok = true;
        for (std::size_t k = 4; k < 39; ++k) {
            if (!is_word_token_char(static_cast<unsigned char>(s[pos + k]))) {
                ok = false;
                break;
            }
        }
        if (ok) {
            repl.assign("[REDACTED:GOOGLE_API_KEY]");
            return 39;
        }
    }

    // 8. JWTs (eyJ...\.eyJ...\....)
    if (at_boundary(s, pos) && pos + 24 <= s.size() && s.substr(pos, 3) == "eyJ") {
        std::size_t p1 = pos + 3;
        while (p1 < s.size() && is_b64url_char(static_cast<unsigned char>(s[p1]))) ++p1;
        if (p1 - pos >= 11 && p1 + 5 < s.size() && s.substr(p1, 4) == ".eyJ") {
            std::size_t p2 = p1 + 4;
            while (p2 < s.size() && is_b64url_char(static_cast<unsigned char>(s[p2]))) ++p2;
            if (p2 - p1 >= 12 && p2 + 1 < s.size() && s[p2] == '.') {
                std::size_t p3 = p2 + 1;
                while (p3 < s.size() && is_b64url_char(static_cast<unsigned char>(s[p3]))) ++p3;
                if (p3 - (p2 + 1) >= 6) {
                    repl.assign("[REDACTED:JWT]");
                    return p3 - pos;
                }
            }
        }
    }

    // 9. Discord Bot tokens ([MN][A-Za-z0-9_-]{23,28}\.[A-Za-z0-9_-]{6}\.[A-Za-z0-9_-]{25,})
    if (at_boundary(s, pos) && pos + 58 <= s.size() && (s[pos] == 'M' || s[pos] == 'N')) {
        std::size_t p1 = pos + 1;
        while (p1 < s.size() && is_word_token_char(static_cast<unsigned char>(s[p1]))) ++p1;
        const std::size_t part1 = p1 - pos;
        if (part1 >= 24 && part1 <= 29 && p1 < s.size() && s[p1] == '.') {
            std::size_t p2 = p1 + 1;
            while (p2 < s.size() && is_word_token_char(static_cast<unsigned char>(s[p2]))) ++p2;
            if (p2 - (p1 + 1) == 6 && p2 < s.size() && s[p2] == '.') {
                std::size_t p3 = p2 + 1;
                while (p3 < s.size() && is_word_token_char(static_cast<unsigned char>(s[p3]))) ++p3;
                if (p3 - (p2 + 1) >= 25) {
                    repl.assign("[REDACTED:DISCORD_TOKEN]");
                    return p3 - pos;
                }
            }
        }
    }

    // 10. HTTP Bearer / Basic credential headers
    for (std::string_view scheme : {"bearer ", "basic "}) {
        if (at_boundary(s, pos) && ci_match(s, pos, scheme)) {
            std::size_t tok_start = pos + scheme.size();
            while (tok_start < s.size() && s[tok_start] == ' ') ++tok_start;
            std::size_t tok_end = tok_start;
            while (tok_end < s.size() && is_token_char(static_cast<unsigned char>(s[tok_end]))) ++tok_end;
            if (tok_end - tok_start >= 8) {
                repl.assign(s.data() + pos, tok_start - pos);
                repl.append("[REDACTED:AUTH_TOKEN]");
                return tok_end - pos;
            }
        }
    }

    return 0;
}

bool might_start_structural(char c) noexcept {
    switch (c) {
    case '-':
    case 'a':
    case 'A':
    case 'b':
    case 'B':
    case 'e':
    case 'g':
    case 'M':
    case 'n':
    case 'N':
    case 'r':
    case 's':
    case 'x':
        return true;
    default:
        return false;
    }
}

void replace_exact_all_into(std::string_view text, std::string_view needle, std::string_view repl, std::string& out) {
    out.clear();
    std::size_t pos = 0;
    std::size_t hit = text.find(needle, pos);
    while (hit != std::string_view::npos) {
        out.append(text.data() + pos, hit - pos);
        out.append(repl.data(), repl.size());
        pos = hit + needle.size();
        hit = text.find(needle, pos);
    }
    out.append(text.data() + pos, text.size() - pos);
}

} // namespace

Redactor::Redactor(RedactorConfig cfg) : cfg_(cfg) {}

void Redactor::add_secret(std::string_view name, const SecretBytes& value) {
    add_secret_view(name, value.view_utf8());
}

void Redactor::add_secret_view(std::string_view name, std::string_view value) {
    if (name.empty() || value.size() < cfg_.min_secret_len) return;
    const std::string tag = "<" + std::string(name) + ">";
    auto wipe_std_str = [](std::string& str) {
        if (!str.empty()) {
            wipe_memory(str.data(), str.size());
            str.clear();
        }
    };
    auto add_cand = [&](std::string n) {
        if (n.size() >= cfg_.min_secret_len || n == value) {
            rules_.push_back({std::move(n), tag, false});
        } else {
            wipe_std_str(n);
        }
    };
    add_cand(std::string(value));
    if (cfg_.expand_base64) {
        std::string b64_pad = crypto::base64_encode(value.data(), value.size(), true);
        std::string b64_raw = crypto::base64_encode(value.data(), value.size(), false);
        std::string b64u = b64_raw;
        for (char& c : b64u) {
            if (c == '+') c = '-';
            else if (c == '/') c = '_';
        }
        const bool raw_diff = (b64_raw != b64_pad);
        const bool u_diff = (b64u != b64_raw);
        add_cand(std::move(b64_pad));
        if (raw_diff) add_cand(std::move(b64_raw)); else wipe_std_str(b64_raw);
        if (u_diff) add_cand(std::move(b64u)); else wipe_std_str(b64u);
    }
    if (cfg_.expand_hex) {
        add_cand(crypto::hex_encode(value.data(), value.size()));
    }
    if (cfg_.expand_url_encoded) {
        std::string u_up = url_encode(value, true);
        std::string u_lo = url_encode(value, false);
        const bool lo_diff = (u_lo != u_up && u_lo != value);
        if (u_up != value) add_cand(std::move(u_up)); else wipe_std_str(u_up);
        if (lo_diff) add_cand(std::move(u_lo)); else wipe_std_str(u_lo);
    }
    rebuild_order();
}

RedactScratch::~RedactScratch() {
    if (!work.empty()) wipe_memory(work.data(), work.size());
    if (!tmp.empty()) wipe_memory(tmp.data(), tmp.size());
    if (!repl.empty()) wipe_memory(repl.data(), repl.size());
}

Redactor::~Redactor() { clear(); }

void Redactor::clear() {
    for (auto& r : rules_) {
        if (!r.needle.empty()) wipe_memory(r.needle.data(), r.needle.size());
        r.needle.clear();
    }
    rules_.clear();
    max_literal_len_ = 0;
}

void Redactor::rebuild_order() {
    std::sort(rules_.begin(), rules_.end(), [](const Candidate& a, const Candidate& b) {
        if (a.needle.size() != b.needle.size()) return a.needle.size() > b.needle.size();
        return a.needle < b.needle;
    });
    rules_.erase(std::unique(rules_.begin(), rules_.end(),
                             [](const Candidate& a, const Candidate& b) { return a.needle == b.needle; }),
                 rules_.end());
    max_literal_len_ = rules_.empty() ? 0 : rules_.front().needle.size();
}

void Redactor::scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const {
    std::string_view cur = input;
    // Pass 1: registered exact secrets and their encoded representations, longest first (lazy copy on hit).
    for (const auto& rule : rules_) {
        if (!rule.needle.empty() && cur.find(rule.needle) != std::string_view::npos) {
            replace_exact_all_into(cur, rule.needle, rule.replacement, scratch.tmp);
            scratch.work.swap(scratch.tmp);
            cur = scratch.work;
        }
    }
    if (!cfg_.scrub_structural_keys) {
        out.assign(cur.data(), cur.size());
        return;
    }

    // Pass 2: linear-time structural key & token scanner (no backtracking regex, zero-copy when clean).
    std::size_t i = 0;
    std::size_t copied = 0;
    bool any_hit = false;
    while (i < cur.size()) {
        if (might_start_structural(cur[i])) {
            const std::size_t hit_len = match_structural(cur, i, scratch.repl);
            if (hit_len > 0) {
                if (!any_hit) {
                    out.clear();
                    any_hit = true;
                }
                out.append(cur.data() + copied, i - copied);
                out.append(scratch.repl);
                i += hit_len;
                copied = i;
                continue;
            }
        }
        ++i;
    }
    if (!any_hit) {
        out.assign(cur.data(), cur.size());
    } else {
        out.append(cur.data() + copied, cur.size() - copied);
    }
}

std::string Redactor::scrub(std::string_view input) const {
    RedactScratch scratch;
    std::string out;
    scrub_into(input, scratch, out);
    return out;
}

std::size_t Redactor::max_holdback_len(std::string_view tail) const {
    std::size_t hold = 0;
    // Exact literal prefix holdback (matches tools/secrets/store_exec.go partialValueAtEnd semantics)
    for (const auto& rule : rules_) {
        const std::size_t max_k = std::min(rule.needle.size() - 1, tail.size());
        for (std::size_t k = max_k; k > hold; --k) {
            if (tail.substr(tail.size() - k) == std::string_view(rule.needle).substr(0, k)) {
                hold = k;
                break;
            }
        }
    }
    if (!cfg_.scrub_structural_keys) return hold;

    // Unclosed PEM block holdback
    const std::size_t begin_pos = tail.rfind("-----BEGIN ");
    if (begin_pos != std::string_view::npos) {
        const std::size_t end_pos = tail.find("-----END ", begin_pos);
        if (end_pos == std::string_view::npos || tail.find("PRIVATE KEY-----", end_pos) == std::string_view::npos) {
            hold = std::max(hold, tail.size() - begin_pos);
        }
    }

    // Partial "-----BEGIN " prefix or trailing token/bearer run
    static constexpr std::string_view kPemStart = "-----BEGIN ";
    for (std::size_t k = std::min(kPemStart.size() - 1, tail.size()); k > hold; --k) {
        if (tail.substr(tail.size() - k) == kPemStart.substr(0, k)) {
            hold = std::max(hold, k);
            break;
        }
    }

    // Hold back trailing active structural token characters so split tokens/JWTs/Discord/Bearer aren't sliced
    std::size_t tok_tail = tail.size();
    while (tok_tail > 0 && is_token_char(static_cast<unsigned char>(tail[tok_tail - 1]))) --tok_tail;
    // Include preceding "Bearer " / "Basic " even when chunk splits right after the space
    if (tok_tail > 0 && tail[tok_tail - 1] == ' ') {
        for (std::string_view scheme : {"bearer", "basic"}) {
            if (tok_tail >= scheme.size() + 1 && ci_match(tail, tok_tail - 1 - scheme.size(), scheme)) {
                tok_tail -= (scheme.size() + 1);
                break;
            }
        }
    }
    const std::size_t tok_len = tail.size() - tok_tail;
    if (tok_len > 0 && tok_len <= 16384) hold = std::max(hold, tok_len);
    return std::min(hold, tail.size());
}

StreamRedactor::StreamRedactor(const Redactor& redactor) : redactor_(redactor) {}

StreamRedactor::~StreamRedactor() {
    if (!buffer_.empty()) wipe_memory(buffer_.data(), buffer_.size());
    buffer_.clear();
}

std::string StreamRedactor::feed(std::string_view chunk) {
    if (swallowing_secret_token_) {
        while (!chunk.empty() && is_token_char(static_cast<unsigned char>(chunk.front()))) chunk.remove_prefix(1);
        if (chunk.empty()) return {};
        swallowing_secret_token_ = false;
    }
    buffer_.append(chunk.data(), chunk.size());
    const std::size_t tail_scan_len = std::min<std::size_t>(buffer_.size(), 16384);
    const std::string_view tail_view(buffer_.data() + (buffer_.size() - tail_scan_len), tail_scan_len);
    std::size_t emit_len = buffer_.size() - redactor_.max_holdback_len(tail_view);
    if (emit_len == 0) {
        if (buffer_.size() < 16384) return {};
        emit_len = buffer_.size();
    }
    const std::string_view slice(buffer_.data(), emit_len);
    std::string out = redactor_.scrub(slice);
    if (emit_len > 0 && is_token_char(static_cast<unsigned char>(buffer_[emit_len - 1])) && out != slice) {
        while (emit_len < buffer_.size() && is_token_char(static_cast<unsigned char>(buffer_[emit_len]))) ++emit_len;
        swallowing_secret_token_ = (emit_len == buffer_.size());
    }
    wipe_memory(buffer_.data(), emit_len);
    buffer_.erase(0, emit_len);
    return out;
}

std::string StreamRedactor::finish() {
    swallowing_secret_token_ = false;
    if (buffer_.empty()) return {};
    std::string out = redactor_.scrub(buffer_);
    wipe_memory(buffer_.data(), buffer_.size());
    buffer_.clear();
    return out;
}

} // namespace nexus::app::vault
