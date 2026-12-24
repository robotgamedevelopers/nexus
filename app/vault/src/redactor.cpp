#include "nexus/vault/redactor.h"
#include "nexus/vault/crypto.h"
#include "common/json_needle.h"
#include "common/pem_scan.h"
#include "common/structural_scan.h"

#include <algorithm>
#include <array>
#include <tuple>

namespace nexus::app::vault {
namespace {

using structural_scan::ci_match;
using structural_scan::is_alnum;
using structural_scan::is_token_char;
using structural_scan::is_word_token_char;
using structural_scan::match_structural;
using structural_scan::might_start_structural;

void wipe_prefix(std::string& s, std::size_t n) {
    if (n > 0) {
        wipe_memory(s.data(), n);
        s.erase(0, n);
    }
}

void wipe_str(std::string& s) { wipe_prefix(s, s.size()); }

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

void replace_exact_all_into(std::string_view text, std::string_view needle, std::string_view repl, std::string& out,
                            std::vector<std::size_t>* cuts) {
    RedactionCutMap map(cuts);
    out.clear();
    std::size_t pos = 0;
    for (std::size_t hit; (hit = text.find(needle, pos)) != std::string_view::npos; pos = hit + needle.size()) {
        out.append(text.data() + pos, hit - pos);
        map.replace(hit, needle.size(), out.size(), repl.size());
        out.append(repl.data(), repl.size());
    }
    out.append(text.data() + pos, text.size() - pos);
    map.copy_through(text.size());
}

// The longest token, authorization header or URL held back whole at the end of the text.
constexpr std::size_t kMaxTokenHold = 16384;

// How much of the end of `tail` may be the beginning of a token, an authorization header or a URL with a password.
std::size_t structural_holdback(std::string_view tail) {
    // Hold back trailing active structural token characters so split tokens/JWTs/Discord/Bearer aren't sliced
    std::size_t tok_tail = tail.size();
    while (tok_tail > 0 && is_token_char(static_cast<unsigned char>(tail[tok_tail - 1]))) --tok_tail;
    // Include preceding "Bearer " / "Basic " even when chunk splits right after the space, or one of several
    std::size_t scheme_end = tok_tail;
    while (scheme_end > 0 && tail[scheme_end - 1] == ' ') --scheme_end;
    if (scheme_end < tok_tail) {
        for (std::string_view scheme : {"bearer", "basic"}) {
            if (scheme_end >= scheme.size() && ci_match(tail, scheme_end - scheme.size(), scheme)) {
                tok_tail = scheme_end - scheme.size();
                break;
            }
        }
    }
    const std::size_t tok_len = tail.size() - tok_tail;
    std::size_t hold = std::min(tok_len, kMaxTokenHold);

    std::size_t url_tail = tail.size();
    while (url_tail > 0 && static_cast<unsigned char>(tail[url_tail - 1]) > ' ' &&
           tail[url_tail - 1] != '"' && tail[url_tail - 1] != '\'' &&
           tail[url_tail - 1] != '<' && tail[url_tail - 1] != '>') --url_tail;
    const std::string_view u = tail.substr(url_tail);
    if (u.find("://") != std::string_view::npos || (!u.empty() && u.back() == ':') ||
        (u.size() >= 2 && u.substr(u.size() - 2) == ":/")) {
        hold = std::max(hold, std::min(u.size(), kMaxTokenHold));
    }
    return hold;
}

} // namespace

Redactor::NeedleTable::~NeedleTable() { for (auto& r : rules) wipe_str(r.needle); }

Redactor::Redactor(RedactorConfig cfg) : cfg_(cfg), table_(std::make_shared<NeedleTable>()) {}

Redactor::~Redactor() { clear(); }

std::shared_ptr<const Redactor::NeedleTable> Redactor::snapshot() const { std::lock_guard<std::mutex> lk(mu_); return table_; }

void Redactor::add_secret(std::string_view name, const SecretBytes& value) { add_secret_view(name, value.view_utf8()); }

void Redactor::add_secret_view(std::string_view name, std::string_view value) {
    if (name.empty() || value.size() < cfg_.min_secret_len) return;
    const std::string tag = "<" + std::string(name) + ">";
    std::vector<Candidate> added;
    auto add_cand = [&](std::string n) {
        if (n.size() >= cfg_.min_secret_len || n == value) added.push_back({std::move(n), tag});
        else wipe_str(n);
    };
    add_cand(std::string(value));
    for (const auto& [hc, na, up] : std::array<std::tuple<bool, bool, bool>, 4>{
             {{false, false, false}, {true, false, false}, {false, true, false}, {false, true, true}}}) {
        add_cand(common::json_escape_needle(value, hc, na, up));
    }
    if (cfg_.expand_base64) {
        add_cand(crypto::base64_encode(value.data(), value.size(), true));
        std::string b64_raw = crypto::base64_encode(value.data(), value.size(), false);
        std::string b64u = b64_raw;
        for (char& ch : b64u) ch = (ch == '+') ? '-' : (ch == '/' ? '_' : ch);
        add_cand(std::move(b64_raw));
        add_cand(std::move(b64u));
    }
    if (cfg_.expand_hex) add_cand(crypto::hex_encode(value.data(), value.size()));
    if (cfg_.expand_url_encoded) {
        add_cand(url_encode(value, true));
        add_cand(url_encode(value, false));
    }
    std::lock_guard<std::mutex> lk(mu_);
    auto next = std::make_shared<NeedleTable>();
    next->rules = table_->rules;
    // A needle the table already has (the same secret added again, or an encoding equal to the value itself) is wiped
    // and dropped here, never left to an erase that would free its bytes unwiped.
    bool grew = false;
    for (auto& c : added) {
        const bool known = std::any_of(next->rules.begin(), next->rules.end(),
                                       [&](const Candidate& r) { return r.needle == c.needle; });
        if (known) {
            wipe_str(c.needle);
            continue;
        }
        next->rules.push_back(std::move(c));
        grew = true;
    }
    if (!grew) return;  // `next`, a copy of the table, is wiped as it goes (~NeedleTable)
    std::sort(next->rules.begin(), next->rules.end(), [](const Candidate& a, const Candidate& b) {
        if (a.needle.size() != b.needle.size()) return a.needle.size() > b.needle.size();
        return a.needle < b.needle;
    });
    table_ = std::move(next);
}

RedactScratch::~RedactScratch() { wipe_str(work); wipe_str(tmp); wipe_str(repl); }

void Redactor::clear() { std::lock_guard<std::mutex> lk(mu_); table_ = std::make_shared<NeedleTable>(); }

void Redactor::scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                               std::string& out, std::vector<std::size_t>* cuts) const {
    std::string_view cur = input;
    // Pass 1: registered exact secrets and their encoded representations, longest first (lazy copy on hit).
    for (const auto& rule : tbl.rules) {
        if (!rule.needle.empty() && cur.find(rule.needle) != std::string_view::npos) {
            replace_exact_all_into(cur, rule.needle, rule.replacement, scratch.tmp, cuts);
            scratch.work.swap(scratch.tmp);
            cur = scratch.work;
        }
    }
    if (!cfg_.scrub_structural_keys) {
        out.assign(cur.data(), cur.size());
        return;
    }

    // Pass 2: linear-time structural key & token scanner (no backtracking regex, zero-copy when clean).
    RedactionCutMap map(cuts);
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
            map.replace(i, hit_len, out.size(), scratch.repl.size());
            out.append(scratch.repl);
            i += hit_len;
            copied = i;
            continue;
        }
        ++i;
    }
    map.copy_through(cur.size());
    if (!any_hit) out.assign(cur.data(), cur.size());
    else out.append(cur.data() + copied, cur.size() - copied);
}

void Redactor::scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const { scrub_into_with(*snapshot(), input, scratch, out); }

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
    return std::min(std::max(hold, structural_holdback(tail)), tail.size());
}

// Moves `cut`, the point up to which `text` is let go, back until it falls inside no registered secret that is there
// whole and inside no token, authorization header, URL or private key: what is held back for one secret must not split another.
std::size_t Redactor::whole_cut_with(const NeedleTable& tbl, std::string_view text, std::size_t cut) const {
    // Each step back can put the cut inside another one, so again until it stands still. A chain this long is one secret
    // repeated over itself; the cut then stands where one begins, as when the whole text is scrubbed from there.
    constexpr int kMaxSteps = 16;
    std::size_t before = text.size();
    for (int step = 0; step < kMaxSteps && cut > 0 && cut < text.size() && cut != before; ++step) {
        before = cut;
        if (cfg_.scrub_structural_keys) {
            // Asked with the first held character, which says whether the word before it goes on: a word that has ended
            // is let go at once. A token too long to hold is feed()'s: it drops the rest of one.
            const std::size_t end = cut + 1;
            const std::size_t from = end - std::min(end, kMaxTokenHold);
            const std::size_t back = structural_holdback(text.substr(from, end - from));
            if (back > 1 && text.size() - end + back <= kMaxTokenHold) cut = end - back;
            // A private key is kept whole too, but one with no end yet only while it is short: feed() drops a long one's
            // body as it comes.
            const std::size_t begin = text.substr(0, cut).rfind("-----BEGIN ");
            bool closed = false;
            if (begin != std::string_view::npos && begin + pem_scan::scan_pem_span(text, begin, closed) > cut &&
                (closed || text.size() - begin <= kMaxTokenHold)) {
                cut = begin;
            }
        }
        for (const auto& rule : tbl.rules) {
            const std::size_t reach = rule.needle.size() - 1;
            const std::size_t from = cut - std::min(cut, reach);
            const std::size_t at = text.substr(from, cut - from + reach).find(rule.needle);
            if (at != std::string_view::npos) cut = from + at;
        }
    }
    return cut;
}

StreamRedactor::StreamRedactor(const Redactor& redactor) : redactor_(redactor) {}

StreamRedactor::~StreamRedactor() { wipe_str(buffer_); }

std::string StreamRedactor::feed(std::string_view chunk) {
    if (pem_.active) {
        buffer_.append(chunk.data(), chunk.size());
        chunk = {};
        std::size_t drop = 0;
        const bool still_in_pem = pem_.consume(buffer_, drop);
        cuts_.consume(drop, {});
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
    } else {
        // Never forced: what is held here may be the beginning of a secret, and must not go with the rest.
        emit_len = redactor_.whole_cut_with(*tbl, buffer_, emit_len);
        if (emit_len == 0) return {};
    }
    const std::string_view slice(buffer_.data(), emit_len);
    const std::size_t pb = slice.rfind("-----BEGIN ");
    bool pem_closed = false;
    const bool opens_pem = (pb != std::string_view::npos &&
        pem_scan::scan_pem_span(slice, pb, pem_closed) == slice.size() - pb && !pem_closed);
    RedactScratch scratch;
    std::string out;
    auto mapped = cuts_.prefix(emit_len);
    redactor_.scrub_into_with(*tbl, slice, scratch, out, mapped.empty() ? nullptr : &mapped);
    // Whether what ends this piece was redacted. A replacement ends in '>' or ']', never in a token character, so a last
    // token character that came through says the piece's end is ordinary text, whatever was redacted before it.
    const bool end_kept = !out.empty() && out.back() == slice.back();
    if (opens_pem) {
        pem_.enter();
    } else if (forced && end_kept) {
        std::size_t ts = slice.size();
        while (ts > 0 && is_token_char(static_cast<unsigned char>(slice[ts - 1]))) --ts;
        if (slice.size() - ts >= 16384) {
            ts = redactor_.whole_cut_with(*tbl, slice, ts);
            mapped = cuts_.prefix(ts);
            redactor_.scrub_into_with(*tbl, slice.substr(0, ts), scratch, out, mapped.empty() ? nullptr : &mapped);
            out.append("[REDACTED:TOKEN]");
            swallowing_secret_token_ = true;
        }
    } else if (emit_len > 0 && is_token_char(static_cast<unsigned char>(buffer_[emit_len - 1])) && !end_kept) {
        // A token redacted at the end of the piece goes on in what was held back or comes next: the rest is dropped.
        while (emit_len < buffer_.size() && is_token_char(static_cast<unsigned char>(buffer_[emit_len]))) ++emit_len;
        swallowing_secret_token_ = (emit_len == buffer_.size());
    }
    cuts_.consume(emit_len, mapped, out.size());
    wipe_prefix(buffer_, emit_len);
    return out;
}

std::string StreamRedactor::finish() {
    swallowing_secret_token_ = false;
    if (pem_.active) {
        std::size_t drop = 0;
        const bool all_pem = pem_.finish(buffer_, drop);
        cuts_.consume(drop, {});
        wipe_prefix(buffer_, drop);
        if (all_pem) return {};
    }
    if (buffer_.empty()) return {};
    auto mapped = cuts_.prefix(buffer_.size());
    RedactScratch scratch;
    std::string out;
    redactor_.scrub_into_with(*redactor_.snapshot(), buffer_, scratch, out, mapped.empty() ? nullptr : &mapped);
    cuts_.consume(buffer_.size(), mapped, out.size());
    wipe_str(buffer_);
    return out;
}

} // namespace nexus::app::vault
