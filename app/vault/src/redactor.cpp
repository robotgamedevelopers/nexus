#include "nexus/vault/redactor.h"
#include "nexus/vault/crypto.h"
#include "common/pem_scan.h"

#include <algorithm>
#include <array>
#include <tuple>

namespace nexus::app::vault {
namespace {

bool is_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool is_word_token_char(unsigned char c) noexcept {
    return is_alnum(c) || c == '-' || c == '_';
}

bool is_token_char(unsigned char c) noexcept {
    return is_word_token_char(c) || c == '.' || c == '+' || c == '/' || c == '=' || c == '~';
}

bool is_upper_alnum(unsigned char c) noexcept {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

void wipe_prefix(std::string& s, std::size_t n) {
    if (n > 0) {
        wipe_memory(s.data(), n);
        s.erase(0, n);
    }
}

void wipe_str(std::string& s) { wipe_prefix(s, s.size()); }


template <typename Pred>
bool all_chars(std::string_view s, std::size_t pos, std::size_t len, Pred pred) {
    for (std::size_t k = 0; k < len; ++k) {
        if (!pred(static_cast<unsigned char>(s[pos + k]))) return false;
    }
    return true;
}

void append_u16_hex(std::string& out, std::uint16_t u, const char* hex) {
    out.append({'\\', 'u', hex[(u >> 12) & 0xF], hex[(u >> 8) & 0xF], hex[(u >> 4) & 0xF], hex[u & 0xF]});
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
        if (is_word_token_char(c) || c == '.' || c == '~') {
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
    return pos <= hay.size() && pem_scan::ci_starts_with(hay.substr(pos), lower_needle);
}

bool at_boundary(std::string_view s, std::size_t pos) {
    return pos == 0 || !is_word_token_char(static_cast<unsigned char>(s[pos - 1]));
}

// Returns total length to replace at s[pos], plus replacement label; 0 if no structural secret starts here.
std::size_t match_structural(std::string_view s, std::size_t pos, std::string& repl) {
    // 1. PEM / PGP Private Keys (shared pem_scan.h)
    if (s[pos] == '-') {
        bool closed = false;
        if (const std::size_t n = pem_scan::scan_pem_span(s, pos, closed); n > 0) {
            repl.assign("[REDACTED:PRIVATE_KEY]");
            return n;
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

    auto match_pfx = [&](std::string_view pfx, std::size_t min_len, auto pred, std::string_view label) -> std::size_t {
        if (!at_boundary(s, pos) || pos + pfx.size() > s.size() || s.substr(pos, pfx.size()) != pfx) return 0;
        std::size_t end = pos + pfx.size();
        while (end < s.size() && pred(static_cast<unsigned char>(s[end]))) ++end;
        if (end - (pos + pfx.size()) < min_len) return 0;
        repl.assign(label);
        return end - pos;
    };

    // 3. Anthropic, OpenAI, Stripe keys
    for (std::string_view pfx : {"sk-ant-", "sk-proj-", "sk-live-", "sk_test_", "rk_live_"}) {
        if (std::size_t n = match_pfx(pfx, 10, is_word_token_char, "[REDACTED:API_KEY]")) return n;
    }

    // 4. GitHub tokens
    if (std::size_t n = match_pfx("github_pat_", 20, is_word_token_char, "[REDACTED:GITHUB_TOKEN]")) return n;
    for (std::string_view pfx : {"ghp_", "gho_", "ghu_", "ghs_", "ghr_"}) {
        if (std::size_t n = match_pfx(pfx, 16, is_alnum, "[REDACTED:GITHUB_TOKEN]")) return n;
    }

    // 5. Slack tokens
    for (std::string_view pfx : {"xoxb-", "xoxp-", "xoxa-", "xoxr-", "xoxs-"}) {
        if (std::size_t n = match_pfx(pfx, 10, is_word_token_char, "[REDACTED:SLACK_TOKEN]")) return n;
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

bool might_start_structural(char c) noexcept {
    return c == '-' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

void replace_exact_all_into(std::string_view text, std::string_view needle, std::string_view repl, std::string& out) {
    out.clear();
    std::size_t pos = 0;
    for (std::size_t hit; (hit = text.find(needle, pos)) != std::string_view::npos; pos = hit + needle.size()) {
        out.append(text.data() + pos, hit - pos);
        out.append(repl.data(), repl.size());
    }
    out.append(text.data() + pos, text.size() - pos);
}

} // namespace

Redactor::NeedleTable::~NeedleTable() {
    for (auto& r : rules) wipe_str(r.needle);
}

Redactor::Redactor(RedactorConfig cfg) : cfg_(cfg), table_(std::make_shared<NeedleTable>()) {}

Redactor::~Redactor() { clear(); }

std::shared_ptr<const Redactor::NeedleTable> Redactor::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return table_;
}

void Redactor::add_secret(std::string_view name, const SecretBytes& value) { add_secret_view(name, value.view_utf8()); }

void Redactor::add_secret_view(std::string_view name, std::string_view value) {
    if (name.empty() || value.size() < cfg_.min_secret_len) return;
    const std::string tag = "<" + std::string(name) + ">";
    std::vector<Candidate> added;
    auto add_cand = [&](std::string n, bool keep = true) {
        if (keep && (n.size() >= cfg_.min_secret_len || n == value)) added.push_back({std::move(n), tag});
        else wipe_str(n);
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
        for (char& ch : b64u) ch = (ch == '+') ? '-' : (ch == '/' ? '_' : ch);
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
    wipe_str(work);
    wipe_str(tmp);
    wipe_str(repl);
}

void Redactor::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    table_ = std::make_shared<NeedleTable>();
}

void Redactor::scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                               std::string& out) const {
    std::string_view cur = input;
    // Pass 1: registered exact secrets and their encoded representations, longest first (lazy copy on hit).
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

    // Pass 2: linear-time structural key & token scanner (no backtracking regex, zero-copy when clean).
    std::size_t i = 0, copied = 0;
    bool any_hit = false;
    while (i < cur.size()) {
        const std::size_t hit_len = might_start_structural(cur[i]) ? match_structural(cur, i, scratch.repl) : 0;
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
    auto check_prefix = [&](std::string_view needle) {
        for (std::size_t k = std::min(needle.size() - 1, tail.size()); k > hold; --k) {
            if (tail.substr(tail.size() - k) == needle.substr(0, k)) {
                hold = k;
                break;
            }
        }
    };
    for (const auto& rule : tbl.rules) check_prefix(rule.needle);
    if (!cfg_.scrub_structural_keys) return hold;
    const std::size_t begin_pos = tail.rfind("-----BEGIN ");
    if (begin_pos != std::string_view::npos) {
        bool closed = false;
        const std::size_t span = pem_scan::scan_pem_span(tail, begin_pos, closed);
        if (!closed && (span == 0 || begin_pos + span == tail.size())) {
            hold = std::max(hold, tail.size() - begin_pos);
        }
    }
    check_prefix("-----BEGIN ");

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
    if (tok_len > 0) hold = std::max(hold, std::min<std::size_t>(tok_len, 16384));

    std::size_t url_tail = tail.size();
    while (url_tail > 0 && static_cast<unsigned char>(tail[url_tail - 1]) > ' ' &&
           tail[url_tail - 1] != '"' && tail[url_tail - 1] != '\'' &&
           tail[url_tail - 1] != '<' && tail[url_tail - 1] != '>') --url_tail;
    const std::string_view u = tail.substr(url_tail);
    if (u.find("://") != std::string_view::npos || (!u.empty() && u.back() == ':') ||
        (u.size() >= 2 && u.substr(u.size() - 2) == ":/")) {
        hold = std::max(hold, std::min<std::size_t>(u.size(), 16384));
    }
    return std::min(hold, tail.size());
}

StreamRedactor::StreamRedactor(const Redactor& redactor) : redactor_(redactor) {}

StreamRedactor::~StreamRedactor() { wipe_str(buffer_); }

std::string StreamRedactor::feed(std::string_view chunk) {
    if (pem_.active) {
        buffer_.append(chunk.data(), chunk.size());
        chunk = {};
        std::size_t drop = 0;
        const bool still_in_pem = pem_.consume(buffer_, drop);
        wipe_prefix(buffer_, drop);
        if (still_in_pem) return {};
    }
    if (swallowing_secret_token_) {
        while (!chunk.empty() && is_token_char(static_cast<unsigned char>(chunk.front()))) chunk.remove_prefix(1);
        if (chunk.empty()) return {};
        swallowing_secret_token_ = false;
    }
    buffer_.append(chunk.data(), chunk.size());
    const auto tbl = redactor_.snapshot();
    const std::size_t max_lit = tbl->rules.empty() ? 0 : tbl->rules.front().needle.size();
    const std::size_t window = std::max<std::size_t>(16384, max_lit);
    const std::size_t tail_scan_len = std::min<std::size_t>(buffer_.size(), window);
    const std::string_view tail_view(buffer_.data() + (buffer_.size() - tail_scan_len), tail_scan_len);
    std::size_t emit_len = buffer_.size() - redactor_.max_holdback_len_with(*tbl, tail_view);
    bool forced = false;
    if (emit_len == 0) {
        if (buffer_.size() < window) return {};
        emit_len = buffer_.size();
        forced = true;
    } else if (buffer_.size() >= window && (buffer_.size() - emit_len) == 16384 &&
               is_token_char(static_cast<unsigned char>(buffer_[emit_len - 1]))) {
        emit_len = buffer_.size();
        forced = true;
    }
    const std::string_view slice(buffer_.data(), emit_len);
    const std::size_t pb = slice.rfind("-----BEGIN ");
    bool pem_closed = false;
    const bool opens_pem = (pb != std::string_view::npos &&
        pem_scan::scan_pem_span(slice, pb, pem_closed) == slice.size() - pb && !pem_closed);
    RedactScratch scratch;
    std::string out;
    redactor_.scrub_into_with(*tbl, slice, scratch, out);
    if (opens_pem) {
        pem_.enter();
    } else if (forced && out == slice) {
        std::size_t ts = slice.size();
        while (ts > 0 && is_token_char(static_cast<unsigned char>(slice[ts - 1]))) --ts;
        if (slice.size() - ts >= 16384) {
            redactor_.scrub_into_with(*tbl, slice.substr(0, ts), scratch, out);
            out.append("[REDACTED:TOKEN]");
            swallowing_secret_token_ = true;
        }
    } else if (emit_len > 0 && is_token_char(static_cast<unsigned char>(buffer_[emit_len - 1])) && out != slice) {
        while (emit_len < buffer_.size() && is_token_char(static_cast<unsigned char>(buffer_[emit_len]))) ++emit_len;
        swallowing_secret_token_ = (emit_len == buffer_.size());
    }
    wipe_prefix(buffer_, emit_len);
    return out;
}

std::string StreamRedactor::finish() {
    swallowing_secret_token_ = false;
    if (pem_.active) {
        std::size_t drop = 0;
        const bool all_pem = pem_.finish(buffer_, drop);
        wipe_prefix(buffer_, drop);
        if (all_pem) return {};
    }
    if (buffer_.empty()) return {};
    std::string out = redactor_.scrub(buffer_);
    wipe_str(buffer_);
    return out;
}

} // namespace nexus::app::vault
