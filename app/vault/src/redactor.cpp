#include "nexus/vault/redactor.h"
#include "nexus/vault/crypto.h"

#include <algorithm>
#include <array>
#include <mutex>
#include <tuple>

namespace nexus::app::vault {
namespace {

bool is_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool is_upper_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool is_word_token_char(unsigned char c) noexcept {
    return is_alnum(c) || c == '-' || c == '_';
}

bool is_token_char(unsigned char c) noexcept {
    return is_word_token_char(c) || c == '.' || c == '+' || c == '/' || c == '=' || c == '~';
}

void append_u16_hex(std::string& out, std::uint16_t u, const char* hex) {
    out.append("\\u");
    for (int sh = 12; sh >= 0; sh -= 4) out.push_back(hex[(u >> sh) & 0xFu]);
}

std::string json_escape_needle(std::string_view s, bool hex_ctrl, bool esc_non_ascii, bool upper) {
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    static constexpr std::string_view kCtrl = "\b\f\n\r\t";
    static constexpr std::string_view kEsc = "bfnrt";
    std::string out;
    out.reserve(s.size() + 8);
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == '"' || c == '\\') {
            out.append({'\\', static_cast<char>(c)});
            ++i;
        } else if (c < 0x20u) {
            const std::size_t ci = hex_ctrl ? std::string_view::npos : kCtrl.find(static_cast<char>(c));
            if (ci != std::string_view::npos) out.append({'\\', kEsc[ci]});
            else append_u16_hex(out, c, hex);
            ++i;
        } else if (esc_non_ascii && c >= 0xC0u) {
            const std::size_t len = (c < 0xE0u) ? 2 : (c < 0xF0u ? 3 : (c < 0xF8u ? 4 : 0));
            if (len == 0 || i + len > s.size()) {
                out.push_back(static_cast<char>(c));
                ++i;
                continue;
            }
            std::uint32_t cp = c & ((1u << (7 - len)) - 1u);
            for (std::size_t k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
            if (cp <= 0xFFFFu) {
                append_u16_hex(out, static_cast<std::uint16_t>(cp), hex);
            } else {
                cp -= 0x10000u;
                append_u16_hex(out, static_cast<std::uint16_t>(0xD800u + (cp >> 10)), hex);
                append_u16_hex(out, static_cast<std::uint16_t>(0xDC00u + (cp & 0x3FFu)), hex);
            }
            i += len;
        } else {
            out.push_back(static_cast<char>(c));
            ++i;
        }
    }
    return out;
}

std::string url_encode(std::string_view s, bool upper) {
    const char* hex = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (is_word_token_char(c) || c == '.' || c == '~') out.push_back(static_cast<char>(c));
        else out.append({'%', hex[(c >> 4) & 0xF], hex[c & 0xF]});
    }
    return out;
}

bool ci_match(std::string_view hay, std::size_t pos, std::string_view lower_needle) {
    if (pos + lower_needle.size() > hay.size()) return false;
    for (std::size_t i = 0; i < lower_needle.size(); ++i) {
        const char c = hay[pos + i];
        if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c) != lower_needle[i]) return false;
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
            const std::size_t end_tail =
                (end_hdr != std::string_view::npos) ? s.find("PRIVATE KEY-----", end_hdr) : std::string_view::npos;
            if (end_tail != std::string_view::npos) {
                repl.assign("[REDACTED:PRIVATE_KEY]");
                return (end_tail + 16) - pos;
            }
            // Unclosed PEM private key in input buffer still scrubs to end
            repl.assign("[REDACTED:PRIVATE_KEY]");
            return s.size() - pos;
        }
    }

    // 2-5. Prefixed secret keys & tokens (age/NXKEY, Anthropic/OpenAI/Stripe, GitHub, Slack)
    auto try_prefixes = [&](std::initializer_list<std::string_view> pfxs, bool (*pred)(unsigned char) noexcept,
                            std::size_t min_len, bool ci, const char* label) -> std::size_t {
        for (std::string_view pfx : pfxs) {
            const bool hit = ci ? ci_match(s, pos, pfx)
                                : (at_boundary(s, pos) && pos + pfx.size() <= s.size() && s.substr(pos, pfx.size()) == pfx);
            if (hit) {
                std::size_t end = pos + pfx.size();
                while (end < s.size() && pred(static_cast<unsigned char>(s[end]))) ++end;
                if (end - (pos + pfx.size()) >= min_len) {
                    repl.assign(label);
                    return end - pos;
                }
            }
        }
        return 0;
    };
    if (std::size_t n = try_prefixes({"age-secret-key-pq-1", "age-secret-key-1", "nxkey-secret-v2-"},
                                     is_token_char, 16, true, "[REDACTED:PRIVATE_KEY]")) return n;
    if (std::size_t n = try_prefixes({"sk-ant-", "sk-proj-", "sk-live-", "sk_test_", "rk_live_"},
                                     is_word_token_char, 10, false, "[REDACTED:API_KEY]")) return n;
    if (std::size_t n = try_prefixes({"github_pat_"}, is_word_token_char, 20, false, "[REDACTED:GITHUB_TOKEN]")) return n;
    if (std::size_t n = try_prefixes({"ghp_", "gho_", "ghu_", "ghs_", "ghr_"},
                                     is_alnum, 16, false, "[REDACTED:GITHUB_TOKEN]")) return n;
    if (std::size_t n = try_prefixes({"xoxb-", "xoxp-", "xoxa-", "xoxr-", "xoxs-"},
                                     is_word_token_char, 10, false, "[REDACTED:SLACK_TOKEN]")) return n;

    // 6. AWS Access Keys (AKIA / ASIA + 16 upper-alnum)
    if (at_boundary(s, pos) && pos + 20 <= s.size() &&
        (s.substr(pos, 4) == "AKIA" || s.substr(pos, 4) == "ASIA") &&
        std::all_of(s.begin() + pos + 4, s.begin() + pos + 20,
                    [](char c) { return is_upper_alnum(static_cast<unsigned char>(c)); }) &&
        (pos + 20 == s.size() || !is_word_token_char(static_cast<unsigned char>(s[pos + 20])))) {
        repl.assign("[REDACTED:AWS_ACCESS_KEY]");
        return 20;
    }

    // 7. Google API key (AIza + 35)
    if (at_boundary(s, pos) && pos + 39 <= s.size() && s.substr(pos, 4) == "AIza" &&
        std::all_of(s.begin() + pos + 4, s.begin() + pos + 39,
                    [](char c) { return is_word_token_char(static_cast<unsigned char>(c)); })) {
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
        if (p1 - pos >= 11 && p1 + 5 < s.size() && s.substr(p1, 4) == ".eyJ") {
            const std::size_t p2 = scan_word(p1 + 4);
            if (p2 - p1 >= 12 && p2 + 1 < s.size() && s[p2] == '.') {
                const std::size_t p3 = scan_word(p2 + 1);
                if (p3 - (p2 + 1) >= 6) { repl.assign("[REDACTED:JWT]"); return p3 - pos; }
            }
        }
    }
    // 9. Discord Bot tokens ([MN][A-Za-z0-9_-]{23,28}\.[A-Za-z0-9_-]{6}\.[A-Za-z0-9_-]{25,})
    if (at_boundary(s, pos) && pos + 58 <= s.size() && (s[pos] == 'M' || s[pos] == 'N')) {
        const std::size_t p1 = scan_word(pos + 1);
        if (p1 - pos >= 24 && p1 - pos <= 29 && p1 < s.size() && s[p1] == '.') {
            const std::size_t p2 = scan_word(p1 + 1);
            if (p2 - (p1 + 1) == 6 && p2 < s.size() && s[p2] == '.') {
                const std::size_t p3 = scan_word(p2 + 1);
                if (p3 - (p2 + 1) >= 25) { repl.assign("[REDACTED:DISCORD_TOKEN]"); return p3 - pos; }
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
    return std::string_view("-aAbBegMnNrsx").find(c) != std::string_view::npos;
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

Redactor::NeedleTable::~NeedleTable() {
    for (auto& r : rules)
        if (!r.needle.empty()) wipe_memory(r.needle.data(), r.needle.size());
}

Redactor::Redactor(RedactorConfig cfg) : cfg_(cfg), table_(std::make_shared<NeedleTable>()) {}

Redactor::~Redactor() { clear(); }

std::shared_ptr<const Redactor::NeedleTable> Redactor::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return table_;
}

void Redactor::add_secret(std::string_view name, const SecretBytes& value) {
    add_secret_view(name, value.view_utf8());
}

void Redactor::add_secret_view(std::string_view name, std::string_view value) {
    if (name.empty() || value.size() < cfg_.min_secret_len) return;
    const std::string tag = "<" + std::string(name) + ">";
    std::vector<Candidate> added;
    auto add_cand = [&](std::string n, bool keep = true) {
        if (keep && (n.size() >= cfg_.min_secret_len || n == value)) {
            added.push_back({std::move(n), tag});
        } else if (!n.empty()) {
            wipe_memory(n.data(), n.size());
        }
    };
    add_cand(std::string(value));
    for (const auto& [hc, na, up] : std::array<std::tuple<bool, bool, bool>, 4>{
             {{false, false, false}, {true, false, false}, {false, true, false}, {false, true, true}}}) {
        std::string j = json_escape_needle(value, hc, na, up);
        const bool diff = (j != value);
        add_cand(std::move(j), diff);
    }
    if (cfg_.expand_base64) {
        std::string b64_pad = crypto::base64_encode(value.data(), value.size(), true);
        std::string b64_raw = crypto::base64_encode(value.data(), value.size(), false);
        std::string b64u = b64_raw;
        for (char& c : b64u) c = (c == '+') ? '-' : (c == '/' ? '_' : c);
        const bool raw_diff = (b64_raw != b64_pad);
        const bool u_diff = (b64u != b64_raw);
        add_cand(std::move(b64_pad));
        add_cand(std::move(b64_raw), raw_diff);
        add_cand(std::move(b64u), u_diff);
    }
    if (cfg_.expand_hex) add_cand(crypto::hex_encode(value.data(), value.size()));
    if (cfg_.expand_url_encoded) {
        std::string u_up = url_encode(value, true);
        std::string u_lo = url_encode(value, false);
        const bool up_diff = (u_up != value);
        const bool lo_diff = (u_lo != u_up && u_lo != value);
        add_cand(std::move(u_up), up_diff);
        add_cand(std::move(u_lo), lo_diff);
    }
    std::lock_guard<std::mutex> lk(mu_);
    auto next = std::make_shared<NeedleTable>();
    next->rules = table_->rules;
    for (auto& c : added) next->rules.push_back(std::move(c));
    std::sort(next->rules.begin(), next->rules.end(), [](const Candidate& a, const Candidate& b) {
        if (a.needle.size() != b.needle.size()) return a.needle.size() > b.needle.size();
        return a.needle < b.needle;
    });
    next->rules.erase(std::unique(next->rules.begin(), next->rules.end(),
                                  [](const Candidate& a, const Candidate& b) { return a.needle == b.needle; }),
                      next->rules.end());
    table_ = std::move(next);
}

RedactScratch::~RedactScratch() {
    if (!work.empty()) wipe_memory(work.data(), work.size());
    if (!tmp.empty()) wipe_memory(tmp.data(), tmp.size());
    if (!repl.empty()) wipe_memory(repl.data(), repl.size());
}

void Redactor::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    table_ = std::make_shared<NeedleTable>();
}

void Redactor::scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                               std::string& out) const {
    std::string_view cur = input;
    for (const auto& rule : tbl.rules) {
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
    std::size_t i = 0;
    std::size_t copied = 0;
    bool any_hit = false;
    while (i < cur.size()) {
        if (might_start_structural(cur[i])) {
            const std::size_t hit_len = match_structural(cur, i, scratch.repl);
            if (hit_len > 0) {
                if (!any_hit) out.clear();
                any_hit = true;
                out.append(cur.data() + copied, i - copied);
                out.append(scratch.repl);
                i += hit_len;
                copied = i;
                continue;
            }
        }
        ++i;
    }
    if (!any_hit) out.assign(cur.data(), cur.size());
    else out.append(cur.data() + copied, cur.size() - copied);
}

void Redactor::scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const {
    const auto tbl = snapshot();
    scrub_into_with(*tbl, input, scratch, out);
}

std::string Redactor::scrub(std::string_view input) const {
    RedactScratch scratch;
    std::string out;
    scrub_into(input, scratch, out);
    return out;
}

std::size_t Redactor::max_holdback_len_with(const NeedleTable& tbl, std::string_view tail) const {
    std::size_t hold = 0;
    auto hold_prefix = [&](std::string_view needle) {
        for (std::size_t k = std::min(needle.size() - 1, tail.size()); k > hold; --k) {
            if (tail.substr(tail.size() - k) == needle.substr(0, k)) { hold = k; break; }
        }
    };
    for (const auto& rule : tbl.rules) hold_prefix(rule.needle);
    if (!cfg_.scrub_structural_keys) return hold;
    const std::size_t begin_pos = tail.rfind("-----BEGIN ");
    if (begin_pos != std::string_view::npos) {
        const std::size_t end_pos = tail.find("-----END ", begin_pos);
        if (end_pos == std::string_view::npos || tail.find("PRIVATE KEY-----", end_pos) == std::string_view::npos) {
            hold = std::max(hold, tail.size() - begin_pos);
        }
    }
    hold_prefix("-----BEGIN ");
    std::size_t tok_tail = tail.size();
    while (tok_tail > 0 && is_token_char(static_cast<unsigned char>(tail[tok_tail - 1]))) --tok_tail;
    if (tok_tail > 0 && tok_tail < tail.size() && tail[tok_tail - 1] == ' ') {
        for (std::string_view scheme : {"bearer", "basic"}) {
            if (tok_tail >= scheme.size() + 1 && ci_match(tail, tok_tail - 1 - scheme.size(), scheme)) {
                tok_tail -= (scheme.size() + 1);
                break;
            }
        }
    }
    const std::size_t tok_len = tail.size() - tok_tail;
    if (tok_len > 0 && tok_len <= 512) hold = std::max(hold, tok_len);
    return std::min(hold, tail.size());
}

StreamRedactor::StreamRedactor(const Redactor& redactor) : redactor_(redactor) {}

StreamRedactor::~StreamRedactor() {
    if (!buffer_.empty()) wipe_memory(buffer_.data(), buffer_.size());
    buffer_.clear();
}

std::string StreamRedactor::feed(std::string_view chunk) {
    buffer_.append(chunk.data(), chunk.size());
    const auto tbl = redactor_.snapshot();
    const std::size_t tail_scan_len = std::min<std::size_t>(buffer_.size(), 16384);
    const std::string_view tail_view(buffer_.data() + (buffer_.size() - tail_scan_len), tail_scan_len);
    const std::size_t hold = redactor_.max_holdback_len_with(*tbl, tail_view);
    const std::size_t emit_len = buffer_.size() - hold;
    if (emit_len == 0) return {};
    RedactScratch scratch;
    std::string out;
    redactor_.scrub_into_with(*tbl, std::string_view(buffer_.data(), emit_len), scratch, out);
    wipe_memory(buffer_.data(), emit_len);
    buffer_.erase(0, emit_len);
    return out;
}

std::string StreamRedactor::finish() {
    if (buffer_.empty()) return {};
    std::string out = redactor_.scrub(buffer_);
    wipe_memory(buffer_.data(), buffer_.size());
    buffer_.clear();
    return out;
}

} // namespace nexus::app::vault
