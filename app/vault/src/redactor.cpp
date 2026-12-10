#include "nexus/vault/redactor.h"
#include "common/structural_scan.h"
#include "nexus/vault/crypto.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <tuple>

namespace nexus::app::vault {
namespace {

using structural_scan::ci_match;
using structural_scan::is_alnum;
using structural_scan::is_token_char;
using structural_scan::is_word_token_char;
using structural_scan::match_structural;
using structural_scan::might_start_structural;

void wipe_str(std::string& s) noexcept {
    if (!s.empty()) wipe_memory(s.data(), s.size());
    s.clear();
}

void wipe_prefix(std::string& s, std::size_t n) {
    if (n == 0) return;
    if (n >= s.size()) {
        wipe_str(s);
        return;
    }
    const std::size_t rem = s.size() - n;
    std::memmove(s.data(), s.data() + n, rem);
    wipe_memory(s.data() + rem, n);
    s.resize(rem);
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
    for (char raw : s) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (is_word_token_char(c) || c == '.' || c == '~') out.push_back(raw);
        else out.append({'%', hex[(c >> 4) & 0xF], hex[c & 0xF]});
    }
    return out;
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
        } else {
            wipe_str(n);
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
    next->max_literal_len = next->rules.empty() ? 0u : next->rules.front().needle.size();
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
    out.clear();
    if (input.empty()) return;

    scratch.work.assign(input.data(), input.size());
    for (const auto& rule : tbl.rules) {
        if (scratch.work.find(rule.needle) != std::string::npos) {
            replace_exact_all_into(scratch.work, rule.needle, rule.replacement, scratch.tmp);
            scratch.work.swap(scratch.tmp);
        }
    }
    if (!cfg_.scrub_structural_keys) {
        out.assign(scratch.work.data(), scratch.work.size());
        return;
    }

    out.reserve(scratch.work.size());
    const std::string_view sv(scratch.work);
    for (std::size_t i = 0; i < sv.size();) {
        if (might_start_structural(sv[i])) {
            if (const std::size_t n = match_structural(sv, i, scratch.repl); n > 0) {
                out.append(scratch.repl);
                i += n;
                continue;
            }
        }
        out.push_back(sv[i]);
        ++i;
    }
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
    if (tail.empty()) return 0;
    std::size_t hold = 0;
    auto check_prefix = [&](std::string_view needle) {
        if (needle.size() <= 1) return;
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

    std::size_t tok_tail = tail.size();
    while (tok_tail > 0 && is_token_char(static_cast<unsigned char>(tail[tok_tail - 1]))) --tok_tail;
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
    const std::size_t window = std::max<std::size_t>(16384, tbl->max_literal_len);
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
    const auto tbl = redactor_.snapshot();
    RedactScratch scratch;
    std::string out;
    redactor_.scrub_into_with(*tbl, buffer_, scratch, out);
    wipe_str(buffer_);
    return out;
}

} // namespace nexus::app::vault
