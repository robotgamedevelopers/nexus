#include "nexus/vault/redactor.h"
#include "nexus/vault/crypto.h"
#include "common/json_needle.h"

#include <algorithm>
#include <array>
#include <tuple>

namespace nexus::app::vault {
namespace {

using structural_scan::is_word_token_char;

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
    add_rules(std::move(added));
}

void Redactor::add_exact(std::string_view name, const SecretBytes& value) {
    if (name.empty() || value.empty()) return;
    std::vector<Candidate> added;
    added.push_back({std::string(value.view_utf8()), "<" + std::string(name) + ">"});
    add_rules(std::move(added));
}

void Redactor::add_rules(std::vector<Candidate> added) {
    std::lock_guard<std::mutex> lk(mu_);
    auto next = std::make_shared<NeedleTable>();
    next->rules = table_->rules;
    for (auto& c : added) {
        if (!c.needle.empty()) next->rules.push_back(std::move(c));
    }
    std::sort(next->rules.begin(), next->rules.end(), [](const Candidate& a, const Candidate& b) {
        const auto fa = static_cast<unsigned char>(a.needle.front()), fb = static_cast<unsigned char>(b.needle.front());
        if (fa != fb) return fa < fb;
        if (a.needle.size() != b.needle.size()) return a.needle.size() > b.needle.size();
        return a.needle < b.needle;
    });
    next->rules.erase(std::unique(next->rules.begin(), next->rules.end(),
                                  [](const Candidate& a, const Candidate& b) { return a.needle == b.needle; }),
                      next->rules.end());
    next->first_with.fill(0);
    for (const auto& r : next->rules) ++next->first_with[static_cast<unsigned char>(r.needle.front()) + std::size_t{1}];
    for (std::size_t b = 1; b < next->first_with.size(); ++b) next->first_with[b] += next->first_with[b - 1];
    table_ = std::move(next);
}

RedactScratch::~RedactScratch() { wipe_str(work); }

void Redactor::clear() { std::lock_guard<std::mutex> lk(mu_); table_ = std::make_shared<NeedleTable>(); }

// The first pass. At each place the values that begin with its byte are tried, the longest first; one that the text ends
// inside may still be there, so the place waits. Inside a value the search goes on: another may begin there and end later.
// `covered` is how much of the text from there on belongs to a value already named. Returns how much of it is decided.
std::size_t Redactor::hide_values(const NeedleTable& tbl, std::string_view text, bool last, std::size_t& covered,
                                  std::string& out, StreamRedactionCuts* cuts) {
    std::size_t i = 0;
    std::size_t shown = 0;  // text[shown, i) goes out as it is
    for (bool waits = false;;) {
        if (cuts != nullptr) cuts->reached(i, out.size() + (i - shown));
        if (i >= text.size()) break;
        const std::string_view here = text.substr(i);
        const auto byte = static_cast<unsigned char>(here.front());
        const Candidate* found = nullptr;
        for (std::size_t r = tbl.first_with[byte]; r < tbl.first_with[byte + std::size_t{1}]; ++r) {
            const std::string_view needle = tbl.rules[r].needle;
            if (needle.size() > here.size()) {
                waits = !last && needle.substr(0, here.size()) == here;
                if (waits) break;
            } else if (here.substr(0, needle.size()) == needle) {
                found = &tbl.rules[r];
                break;
            }
        }
        if (waits) break;
        if (found != nullptr && found->needle.size() > covered) {
            if (covered == 0) {
                out.append(text.data() + shown, i - shown);
                shown = i;
                out.append(found->replacement);
            }
            covered = found->needle.size();
        }
        ++i;
        if (covered > 0) {
            --covered;
            shown = i;
        }
    }
    out.append(text.data() + shown, i - shown);
    if (cuts != nullptr) cuts->consumed(i);
    return i;
}

void Redactor::scrub_into(std::string_view input, RedactScratch& scratch, std::string& out) const {
    out.clear();
    std::size_t covered = 0;
    const auto table = snapshot();
    if (!cfg_.scrub_structural_keys) {
        (void)hide_values(*table, input, true, covered, out, nullptr);
        return;
    }
    wipe_str(scratch.work);
    (void)hide_values(*table, input, true, covered, scratch.work, nullptr);
    (void)structural_scan::StructuralScan().run(scratch.work, true, out);
}

std::string Redactor::scrub(std::string_view input) const {
    RedactScratch scratch;
    std::string out;
    scrub_into(input, scratch, out);
    return out;
}

StreamRedactor::StreamRedactor(const Redactor& redactor) : redactor_(redactor) {}

StreamRedactor::~StreamRedactor() { wipe_str(buffer_); }

std::string StreamRedactor::pass(std::string_view chunk, bool last) {
    buffer_.append(chunk.data(), chunk.size());
    std::string named;
    wipe_prefix(buffer_, Redactor::hide_values(*redactor_.snapshot(), buffer_, last, covered_, named, &cuts_));
    if (!redactor_.cfg_.scrub_structural_keys) return named;
    for (const std::size_t at : cuts_.take()) structural_.mark_ahead(at);
    std::string out = structural_.feed(named);
    wipe_str(named);
    return out;
}

std::string StreamRedactor::feed(std::string_view chunk) { return pass(chunk, false); }

std::string StreamRedactor::finish() {
    std::string out = pass({}, true);
    if (redactor_.cfg_.scrub_structural_keys) {
        const std::vector<std::size_t> cuts = structural_.take_cuts();
        const std::size_t before = out.size();
        out += structural_.finish();
        finish_cuts_ = cuts;
        for (const std::size_t at : structural_.take_cuts()) finish_cuts_.push_back(before + at);
    }
    return out;
}

bool StreamRedactor::mark_cut() {
    if (!buffer_.empty()) {
        cuts_.mark(buffer_.size());
        return true;
    }
    return redactor_.cfg_.scrub_structural_keys && structural_.mark_cut();
}

std::vector<std::size_t> StreamRedactor::take_cuts() {
    if (!redactor_.cfg_.scrub_structural_keys) return cuts_.take();
    std::vector<std::size_t> result;
    result.swap(finish_cuts_);
    for (const std::size_t at : structural_.take_cuts()) result.push_back(at);
    return result;
}

} // namespace nexus::app::vault
