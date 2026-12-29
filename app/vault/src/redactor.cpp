#include "nexus/vault/redactor.h"
#include "nexus/vault/crypto.h"
#include "common/json_needle.h"
#include "common/pem_scan.h"
#include "common/structural_scan.h"

#include <algorithm>
#include <functional>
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

struct WipeGuard {
    explicit WipeGuard(std::string& s) : target(s) {}
    ~WipeGuard() { wipe_str(target); }
    WipeGuard(const WipeGuard&) = delete;
    WipeGuard& operator=(const WipeGuard&) = delete;
    std::string& target;
};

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

} // namespace

Redactor::NeedleTable::~NeedleTable() { for (auto& r : rules) wipe_str(r.needle); }

Redactor::Redactor(RedactorConfig cfg) : cfg_(cfg), table_(std::make_shared<NeedleTable>()) {}

Redactor::~Redactor() { clear(); }

std::shared_ptr<const Redactor::NeedleTable> Redactor::snapshot() const { std::lock_guard<std::mutex> lk(mu_); return table_; }

void Redactor::add_secret(std::string_view name, const SecretBytes& value, std::string_view scope) {
    add_secret_view(name, value.view_utf8(), scope);
}

void Redactor::add_candidates(std::string_view name, std::string_view value, std::vector<Candidate>& added) const {
    if (name.empty() || value.size() < cfg_.min_secret_len) return;
    const std::string tag = "<" + std::string(name) + ">";
    auto add_cand = [&](std::string n) {
        if (n.size() >= cfg_.min_secret_len || n == value) added.push_back({std::move(n), tag, {}, {}, 0, false});
        else wipe_str(n);
    };
    add_cand(std::string(value));
    for (const auto& [hc, na, up] : std::array<std::tuple<bool, bool, bool>, 4>{
             {{false, false, false}, {true, false, false}, {false, true, false}, {false, true, true}}}) {
        std::string esc = common::json_escape_needle(value, hc, na, up);
        if (esc.find('/') != std::string::npos) {
            std::string slash;
            slash.reserve(esc.size() * 2);
            for (char ch : esc) {
                if (ch == '/') slash.push_back('\\');
                slash.push_back(ch);
            }
            add_cand(std::move(slash));
        }
        add_cand(std::move(esc));
    }
    auto to_url_alphabet = [](std::string s) {
        for (char& ch : s) ch = (ch == '+') ? '-' : (ch == '/' ? '_' : ch);
        return s;
    };
    if (cfg_.expand_base64) {
        add_cand(crypto::base64_encode(value.data(), value.size(), true));
        std::string b64_raw = crypto::base64_encode(value.data(), value.size(), false);
        std::string b64u = to_url_alphabet(b64_raw);
        add_cand(std::move(b64_raw));
        add_cand(std::move(b64u));
        for (std::size_t lead = 0; lead < 3; ++lead) {
            std::string shifted;
            shifted.reserve(lead + value.size());
            shifted.append(lead, '\0');
            shifted.append(value.data(), value.size());
            std::string enc = crypto::base64_encode(shifted.data(), shifted.size(), false);
            const std::size_t first = lead == 0 ? 0 : 4;
            const std::size_t last = (shifted.size() / 3) * 4;
            if (last > first) {
                std::string core = enc.substr(first, last - first);
                std::string core_url = to_url_alphabet(core);
                add_cand(std::move(core));
                add_cand(std::move(core_url));
            }
            wipe_str(shifted);
            wipe_str(enc);
        }
    }
    if (cfg_.expand_hex) {
        std::string hex = crypto::hex_encode(value.data(), value.size());
        std::string upper = hex;
        for (char& ch : upper) ch = (ch >= 'a' && ch <= 'f') ? static_cast<char>(ch - 'a' + 'A') : ch;
        add_cand(std::move(hex));
        add_cand(std::move(upper));
    }
    if (cfg_.expand_url_encoded) {
        add_cand(url_encode(value, true));
        add_cand(url_encode(value, false));
    }
}

void Redactor::add_secret_view(std::string_view name, std::string_view value, std::string_view scope) {
    if (name.empty() || (value.size() < cfg_.min_secret_len && scope.empty())) return;
    std::vector<Candidate> added;
    add_candidates(name, value, added);  // none of one too short to scrub: it still takes the old one's place
    add_rules(std::move(added), name, value, scope, {});
}

void Redactor::set_secret_views(std::string_view name, const std::vector<std::string_view>& values) {
    std::vector<Candidate> added;
    for (const std::string_view value : values) add_candidates(name, value, added);
    add_rules(std::move(added), {}, {}, {}, "<" + std::string(name) + ">");
}

void Redactor::add_exact(std::string_view name, const SecretBytes& value) {
    if (name.empty() || value.empty()) return;
    std::vector<Candidate> added;
    added.push_back({std::string(value.view_utf8()), "<" + std::string(name) + ">", {}, {}, 0, false});
    add_rules(std::move(added), {}, {}, {}, {});
}

void Redactor::add_rules(std::vector<Candidate> added, std::string_view name, std::string_view value, std::string_view scope,
                         const std::string& instead_of) {
    std::lock_guard<std::mutex> lk(mu_);
    auto next = std::make_shared<NeedleTable>();
    const std::string seat(scope);
    const std::string of = seat.empty() ? std::string() : seat + "/" + std::string(name);
    const std::uint64_t now = ++adds_;
    if (!of.empty()) current_[of] = now;
    // The same value given again is the new one: its old rules go.
    std::vector<std::uint64_t> gone;
    struct Replaced {
        std::size_t bytes = 0, rules = 0;
        std::string of;
    };
    std::map<std::uint64_t, Replaced, std::greater<>> replaced;    // this seat's, newest first
    if (!of.empty()) {
        for (const Candidate& c : table_->rules) {
            if (c.of == of && c.raw && c.needle == value) gone.push_back(c.added);
        }
        for (const Candidate& c : table_->rules) {
            if (c.scope != seat || current_[c.of] == c.added || std::find(gone.begin(), gone.end(), c.added) != gone.end()) continue;
            Replaced& r = replaced[c.added];
            r.bytes += c.needle.size();
            ++r.rules;
            r.of = c.of;
        }
        std::map<std::string, std::size_t> of_name;
        std::size_t bytes = 0, rules = 0;
        bool full = false;
        for (const auto& [number, r] : replaced) {
            full = full || bytes + r.bytes > kReplacedBytes || rules + r.rules > kReplacedRules;
            if (full || ++of_name[r.of] > kReplacedValues) {
                gone.push_back(number);
                continue;
            }
            bytes += r.bytes;
            rules += r.rules;
        }
    }
    next->rules.reserve(table_->rules.size() + added.size());  // never moved: a move of a short needle leaves its bytes
    bool shrank = false;
    for (const Candidate& c : table_->rules) {
        if (!instead_of.empty() && c.scope.empty() && c.replacement == instead_of &&
            std::none_of(added.begin(), added.end(), [&](const Candidate& a) { return a.needle == c.needle; })) {
            shrank = true;
            continue;
        }
        if (c.scope.empty() || std::find(gone.begin(), gone.end(), c.added) == gone.end()) next->rules.push_back(c);
    }
    // A needle this value's name has already (the same secret given again, an encoding equal to the value itself, or one of
    // an older value) stays the one rule, now the new value's; the copy is wiped here, never left to an erase that would
    // free its bytes unwiped.
    bool grew = false;
    for (auto& c : added) {
        const bool raw = c.needle == value;
        const auto known = std::find_if(next->rules.begin(), next->rules.end(),
                                        [&](const Candidate& r) { return r.of == of && r.needle == c.needle; });
        if (known != next->rules.end()) {
            if (known->added != now) known->raw = false;
            known->added = now;
            known->raw = known->raw || raw;
            wipe_str(c.needle);
            continue;
        }
        c.scope = seat;
        c.of = of;
        c.added = now;
        c.raw = raw;
        next->rules.push_back(std::move(c));
        grew = true;
    }
    if (of.empty() && !grew && !shrank) return;    // `next`, a copy of the table, is wiped as it goes (~NeedleTable)
    std::sort(next->rules.begin(), next->rules.end(), [](const Candidate& a, const Candidate& b) {
        if (a.needle.size() != b.needle.size()) return a.needle.size() > b.needle.size();
        if (a.needle != b.needle) return a.needle < b.needle;
        return a.of != b.of ? a.of < b.of : a.added > b.added;
    });
    for (std::size_t r = 0; r < next->rules.size(); ++r) {
        const std::string& needle = next->rules[r].needle;
        if (needle.size() < 2) continue;
        next->by_first[static_cast<unsigned char>(needle[0])].push_back(r);
    }
    table_ = std::move(next);
}

RedactScratch::~RedactScratch() { wipe_str(work); wipe_str(tmp); wipe_str(repl); }

void Redactor::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    table_ = std::make_shared<NeedleTable>();
    current_.clear();
}

void Redactor::scrub_into_with(const NeedleTable& tbl, std::string_view input, RedactScratch& scratch,
                               std::string& out, std::vector<std::size_t>* cuts, bool at_end, bool shapes,
                               std::string_view before) const {
    std::string_view cur = input;
    // Pass 1: registered exact secrets and their encoded representations, longest first (lazy copy on hit).
    for (const auto& rule : tbl.rules) {
        if (!rule.needle.empty() && cur.find(rule.needle) != std::string_view::npos) {
            replace_exact_all_into(cur, rule.needle, rule.replacement, scratch.tmp, cuts);
            scratch.work.swap(scratch.tmp);
            cur = scratch.work;
        }
    }
    if (!cfg_.scrub_structural_keys || !shapes) {
        out.assign(cur.data(), cur.size());
        return;
    }

    // Pass 2: linear-time structural key & token scanner (no backtracking regex, zero-copy when clean).
    structural_scan::StructuralOptions opts;
    opts.before = before;
    RedactionCutMap map(cuts);
    std::size_t i = 0, copied = 0;
    bool any_hit = false;
    while (i < cur.size()) {
        const std::size_t hit_len = might_start_structural(cur[i]) ? match_structural(cur, i, scratch.repl, opts, at_end) : 0;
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

std::string Redactor::scrub_known(std::string_view input) const {
    RedactScratch scratch;
    std::string out;
    scrub_into_with(*snapshot(), input, scratch, out, nullptr, true, false);
    return out;
}

std::size_t Redactor::max_holdback_len_with(const NeedleTable& tbl, std::string_view tail, bool shapes) const {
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
    if (!cfg_.scrub_structural_keys || !shapes) return hold;
    const std::size_t begin_pos = tail.rfind("-----BEGIN ");
    if (begin_pos != std::string_view::npos) {
        bool closed = false;
        const std::size_t span = pem_scan::scan_pem_span(tail, begin_pos, closed);
        std::size_t blen = 0;
        if (span == 0) {
            // Not a private key. Hold only while its begin line is still unfinished.
            if (pem_scan::next_line_break(tail, begin_pos, blen) == std::string_view::npos)
                hold = std::max(hold, tail.size() - begin_pos);
        } else if (!closed) {
            const std::string_view rest = tail.substr(begin_pos + span);
            if (begin_pos + span == tail.size() ||
                (pem_scan::next_line_break(rest, 0, blen) == std::string_view::npos &&
                 pem_scan::could_continue_body(rest, true))) {
                hold = std::max(hold, tail.size() - begin_pos);
            }
        }
    }
    check_prefix("-----BEGIN ");

    // Hold back trailing active structural token characters so split tokens/JWTs/Discord/Bearer aren't sliced
    std::size_t tok_tail = tail.size();
    while (tok_tail > 0 && is_token_char(static_cast<unsigned char>(tail[tok_tail - 1]))) --tok_tail;
    // Include preceding Bearer or Basic and every blank after it, a run of spaces or tabs.
    std::size_t blank = tok_tail;
    while (blank > 0 && (tail[blank - 1] == ' ' || tail[blank - 1] == '\t')) --blank;
    if (blank < tok_tail) {
        for (std::string_view scheme : {"bearer", "basic"}) {
            if (blank >= scheme.size() && ci_match(tail, blank - scheme.size(), scheme)) {
                tok_tail = blank - scheme.size();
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

StreamRedactor::StreamRedactor(const Redactor& redactor, bool shapes)
    : redactor_(redactor), shapes_(shapes && redactor.cfg_.scrub_structural_keys) {}

void StreamRedactor::gave(std::string_view out) {
    constexpr std::size_t kLast = 64;
    gave_.append(out.substr(out.size() - std::min(out.size(), kLast)));
    if (gave_.size() > kLast) gave_.erase(0, gave_.size() - kLast);
}

std::string StreamRedactor::scrub_slice(const Redactor::NeedleTable& tbl, std::string_view slice, std::vector<std::size_t>* cuts,
                                        bool at_end) const {
    RedactScratch scratch;
    std::string out;
    redactor_.scrub_into_with(tbl, slice, scratch, out, cuts, at_end, shapes_, gave_);
    return out;
}

StreamRedactor::~StreamRedactor() { wipe_str(buffer_); wipe_str(swallow_hold_); }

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
    const auto tbl = redactor_.snapshot();
    auto blocks_swallow = [&](std::string_view rest) {
        if (rest.empty()) return false;
        for (const std::size_t r : tbl->by_first[static_cast<unsigned char>(rest[0])]) {
            const std::string& needle = tbl->rules[r].needle;
            const std::size_t k = std::min(needle.size(), rest.size());
            if (rest.substr(0, k) != std::string_view(needle).substr(0, k)) continue;
            if (k == needle.size()) return true;
            for (char ch : needle) {
                if (!is_token_char(static_cast<unsigned char>(ch))) return true;
            }
        }
        return false;
    };
    // A partial needle stays swallowed until the next byte can decide. A whole needle, or a
    // non-token character, leaves the swallow. Anything still held is dropped in finish().
    std::string carried;
    WipeGuard carried_wipe{carried};
    auto walk_swallow = [&](std::string raw) -> bool {
        WipeGuard raw_wipe{raw};
        std::string kept;
        WipeGuard kept_wipe{kept};
        auto classify = [&](bool& exact, bool& longer) {
            exact = false;
            longer = false;
            if (kept.empty()) return;
            for (const std::size_t r : tbl->by_first[static_cast<unsigned char>(kept[0])]) {
                const std::string& needle = tbl->rules[r].needle;
                if (kept.size() > needle.size()) continue;
                if (std::string_view(needle).substr(0, kept.size()) != std::string_view(kept)) continue;
                if (kept.size() == needle.size()) exact = true;
                else longer = true;
            }
        };
        for (std::size_t i = 0; i < raw.size(); ++i) {
            const auto ch = static_cast<unsigned char>(raw[i]);
            if (!is_token_char(ch)) {
                // A held prefix is emitted only when the bytes that follow still begin a needle.
                // Bytes that do not are dropped from the front, one at a time, as on a token.
                const std::string_view follows(raw.data() + i, raw.size() - i);
                bool keep = false;
                while (!keep) {
                    if (!kept.empty() || !follows.empty()) {
                        const unsigned char key = static_cast<unsigned char>(kept.empty() ? follows[0] : kept[0]);
                        for (const std::size_t r : tbl->by_first[key]) {
                            const std::string& needle = tbl->rules[r].needle;
                            const std::size_t avail = kept.size() + follows.size();
                            const std::size_t k = std::min(needle.size(), avail);
                            bool matched = k > 0;
                            for (std::size_t n = 0; matched && n < k; ++n) {
                                const char c = n < kept.size() ? kept[n] : follows[n - kept.size()];
                                if (c != needle[n]) matched = false;
                            }
                            if (matched) {
                                keep = true;
                                break;
                            }
                        }
                    }
                    if (keep || kept.empty()) break;
                    wipe_prefix(kept, 1);
                }
                if (keep) {
                    carried.assign(kept);
                    carried.append(follows.data(), follows.size());
                } else {
                    wipe_str(kept);
                    carried.assign(follows.data(), follows.size());
                }
                wipe_str(swallow_hold_);
                return false;
            }
            kept.push_back(raw[i]);
            // A failed continuation drops leading bytes until what remains starts a needle.
            for (;;) {
                bool exact = false, longer = false;
                classify(exact, longer);
                if (exact && !longer) {
                    carried.assign(kept);
                    carried.append(raw.data() + i + 1, raw.size() - (i + 1));
                    wipe_str(swallow_hold_);
                    return false;
                }
                if (exact || longer || kept.empty()) break;
                wipe_prefix(kept, 1);
            }
        }
        swallow_hold_ = std::move(kept);
        return true;
    };
    if (swallowing_secret_token_) {
        std::string raw;
        WipeGuard raw_wipe{raw};
        raw.swap(swallow_hold_);
        raw.append(chunk.data(), chunk.size());
        if (walk_swallow(std::move(raw))) return {};
        swallowing_secret_token_ = false;
        chunk = carried;
    }
    buffer_.append(chunk.data(), chunk.size());
    const std::size_t max_lit = tbl->rules.empty() ? 0 : tbl->rules.front().needle.size();
    const std::size_t window = std::max<std::size_t>(16384, max_lit);
    const std::size_t tail_scan_len = std::min<std::size_t>(buffer_.size(), window);
    const std::string_view tail_view(buffer_.data() + (buffer_.size() - tail_scan_len), tail_scan_len);
    std::size_t emit_len = buffer_.size() - redactor_.max_holdback_len_with(*tbl, tail_view, shapes_);
    // A cut that lands inside a registered needle stays on the earlier side of it.
    auto pull_back = [&](std::size_t cut) {
        bool moved = true;
        while (moved && cut > 0) {
            moved = false;
            const std::string_view buf(buffer_);
            for (const auto& rule : tbl->rules) {
                const std::string& needle = rule.needle;
                if (needle.size() < 2 || needle.size() > buf.size()) continue;
                const std::size_t lo = cut > needle.size() ? cut - needle.size() + 1 : 0;
                std::size_t pos = lo;
                while (pos < cut) {
                    const std::size_t hit = buf.find(needle, pos);
                    if (hit == std::string_view::npos || hit >= cut) break;
                    if (hit + needle.size() > cut) {
                        cut = hit;
                        moved = true;
                        break;
                    }
                    pos = hit + 1;
                }
                if (moved) break;
            }
        }
        return cut;
    };
    // Longest proper prefix of a needle that is a suffix of the buffer.
    auto proper_prefix = [&]() {
        std::size_t best = 0;
        const std::string_view buf(buffer_);
        for (const auto& rule : tbl->rules) {
            const std::string& needle = rule.needle;
            if (needle.size() < 2) continue;
            const std::size_t maxk = std::min(needle.size() - 1, buf.size());
            for (std::size_t k = maxk; k > best; --k) {
                if (buf[buf.size() - k] != needle[0]) continue;
                if (buf.substr(buf.size() - k) == std::string_view(needle).substr(0, k)) {
                    best = k;
                    break;
                }
            }
        }
        return best;
    };
    emit_len = pull_back(emit_len);
    bool forced = false;
    if (emit_len == 0) {
        if (buffer_.size() < window) return {};
        forced = true;
    } else if (buffer_.size() >= window && (buffer_.size() - emit_len) == 16384 &&
               is_token_char(static_cast<unsigned char>(buffer_[emit_len - 1]))) {
        forced = true;
    }
    if (forced) {
        const std::size_t pref = proper_prefix();
        const std::size_t cut = pull_back(buffer_.size() - pref);
        emit_len = cut > 0 ? cut : buffer_.size();
    }
    const std::string_view slice(buffer_.data(), emit_len);
    const std::size_t pb = slice.rfind("-----BEGIN ");
    bool pem_closed = false;
    const bool at_end = emit_len == buffer_.size();
    const bool opens_pem = (shapes_ && pb != std::string_view::npos &&
        pem_scan::scan_pem_span(slice, pb, pem_closed, at_end) == slice.size() - pb && !pem_closed);
    auto mapped = cuts_.prefix(emit_len);
    std::string out = scrub_slice(*tbl, slice, mapped.empty() ? nullptr : &mapped, at_end);
    auto blocked_token = [&](std::size_t at) {
        if (at >= buffer_.size()) return false;
        return blocks_swallow(std::string_view(buffer_.data() + at, buffer_.size() - at));
    };
    auto swallow_rest = [&]() {
        while (emit_len < buffer_.size() && is_token_char(static_cast<unsigned char>(buffer_[emit_len])) &&
               !blocked_token(emit_len)) {
            ++emit_len;
        }
        if (emit_len < buffer_.size() && is_token_char(static_cast<unsigned char>(buffer_[emit_len]))) {
            const std::string_view rest(buffer_.data() + emit_len, buffer_.size() - emit_len);
            bool whole = false;
            for (const std::size_t r : tbl->by_first[static_cast<unsigned char>(rest[0])]) {
                const std::string& needle = tbl->rules[r].needle;
                if (rest.size() < needle.size()) continue;
                if (rest.substr(0, needle.size()) == needle) {
                    whole = true;
                    break;
                }
            }
            if (!whole && blocks_swallow(rest)) {
                cuts_.deliver_past(emit_len);
                std::string suffix(rest);
                WipeGuard suffix_wipe{suffix};
                wipe_memory(buffer_.data() + emit_len, suffix.size());
                buffer_.resize(emit_len);
                if (!walk_swallow(std::move(suffix))) buffer_.append(carried);
            }
        }
        swallowing_secret_token_ = !swallow_hold_.empty() || emit_len == buffer_.size();
    };
    if (opens_pem) {
        pem_.enter();
    } else if (shapes_ && forced && out == slice) {
        std::size_t ts = buffer_.size();
        while (ts > 0 && is_token_char(static_cast<unsigned char>(buffer_[ts - 1]))) --ts;
        if (buffer_.size() - ts >= 16384) {
            const std::size_t keep = std::min(ts, slice.size());
            mapped = cuts_.prefix(keep);
            out = scrub_slice(*tbl, slice.substr(0, keep), mapped.empty() ? nullptr : &mapped, keep == buffer_.size());
            out.append("[REDACTED:TOKEN]");
            swallow_rest();
        }
        // Without the structural patterns, only whole values go: what follows one is the program's own output, and the
        // holdback already keeps a value split between two chunks whole.
    } else if (shapes_ && forced && emit_len > 0 &&
               is_token_char(static_cast<unsigned char>(buffer_[emit_len - 1]))) {
        swallow_rest();
    }
    cuts_.consume(emit_len, mapped, out.size());
    wipe_prefix(buffer_, emit_len);
    gave(out);
    return out;
}

std::string StreamRedactor::finish() {
    wipe_str(swallow_hold_);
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
    const auto tbl = redactor_.snapshot();
    std::string out = scrub_slice(*tbl, buffer_, mapped.empty() ? nullptr : &mapped, true);
    std::size_t best = 0;
    const std::string* label = nullptr;
    const std::string_view outv(out);
    for (const auto& rule : tbl->rules) {
        const std::string& needle = rule.needle;
        if (needle.size() < 2) continue;
        const std::size_t maxk = std::min(needle.size() - 1, outv.size());
        for (std::size_t k = maxk; k >= 6 && k > best; --k) {
            if (outv[outv.size() - k] != needle[0]) continue;
            if (outv.substr(outv.size() - k) == std::string_view(needle).substr(0, k)) {
                best = k;
                label = &rule.replacement;
                break;
            }
        }
    }
    if (label != nullptr) {
        const std::size_t tail_at = out.size() - best;
        wipe_memory(out.data() + tail_at, best);
        out.erase(tail_at);
        out.append(label->data(), label->size());
        for (std::size_t& cut : mapped) {
            if (cut > tail_at) cut = out.size();
        }
    }
    cuts_.consume(buffer_.size(), mapped, out.size());
    wipe_str(buffer_);
    return out;
}

} // namespace nexus::app::vault
