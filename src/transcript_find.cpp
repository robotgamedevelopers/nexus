#include "transcript_find.h"

#include <algorithm>

namespace nexus {

namespace {

char fold(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

// Whether `a` stands after `b` in the transcript: by the server's index when both have one, else by place.
bool after(const FindMatch& a, const FindMatch& b) {
    if (a.origin && b.origin)
        return a.origin != b.origin ? a.origin > b.origin : a.ordinal > b.ordinal;
    return a.entry != b.entry ? a.entry > b.entry : a.ordinal > b.ordinal;
}

bool same(const FindMatch& a, const FindMatch& b) {
    if (a.ordinal != b.ordinal) return false;
    return a.origin || b.origin ? a.origin == b.origin : a.entry == b.entry;
}

} // namespace

std::vector<std::size_t> TranscriptFind::find(std::string_view text, std::string_view query) {
    std::vector<std::size_t> at;
    if (query.empty() || query.size() > text.size()) return at;
    for (std::size_t i = 0; i + query.size() <= text.size();) {
        std::size_t k = 0;
        while (k < query.size() && fold(text[i + k]) == fold(query[k])) ++k;
        if (k == query.size()) {
            at.push_back(i);
            i += query.size();
        } else {
            ++i;
        }
    }
    return at;
}

void TranscriptFind::setQuery(std::string_view query) {
    if (query.size() > kMaxQueryBytes) {
        std::size_t n = kMaxQueryBytes;     // the cut falls before a character's first byte
        while (n > 0 && (static_cast<unsigned char>(query[n]) & 0xC0) == 0x80) --n;
        query = query.substr(0, n);
    }
    if (query == query_) return;
    query_ = std::string(query);
    fresh_ = true;
    held_.reset();
    generation_ = ~std::uint64_t(0);    // count again at the next refresh
}

void TranscriptFind::refresh(const std::vector<Entry>& entries, std::uint64_t generation, const Units& units, bool force) {
    if (!force && generation == generation_ && entries.size() == counted_) return;
    generation_ = generation;
    counted_ = entries.size();
    const auto before = cursor_;
    matches_.clear();
    capped_ = false;
    if (query_.empty()) {
        cursor_.reset();
        held_.reset();
        return;
    }
    for (std::size_t i = 0; i < entries.size() && !capped_; ++i) {
        std::uint32_t ordinal = 0;
        for (const auto& unit : units(i)) {
            for (std::size_t n = find(unit, query_).size(); n > 0; --n) {
                if (matches_.size() == kMaxMatches) {
                    capped_ = true;
                    break;
                }
                matches_.push_back(FindMatch{entries[i].origin, i, ordinal++});
            }
            if (capped_) break;
        }
    }
    if (matches_.empty()) {
        cursor_.reset();
        held_.reset();
        return;
    }
    if (fresh_ || !held_) {
        cursor_ = matches_.size() - 1;
        fresh_ = false;
    } else if (keepOrdinal) {
        cursor_ = std::min(before.value_or(0), matches_.size() - 1);
    } else {
        const auto it = std::find_if(matches_.begin(), matches_.end(), [&](const FindMatch& m) { return same(m, *held_); });
        if (it != matches_.end()) {
            cursor_ = static_cast<std::size_t>(it - matches_.begin());
        } else {
            const auto later = std::find_if(matches_.begin(), matches_.end(), [&](const FindMatch& m) { return after(m, *held_); });
            cursor_ = later != matches_.end() ? static_cast<std::size_t>(later - matches_.begin()) : matches_.size() - 1;
        }
    }
    held_ = matches_[*cursor_];
}

void TranscriptFind::next() {
    if (!cursor_) return;
    cursor_ = (*cursor_ + 1) % matches_.size();
    held_ = matches_[*cursor_];
}

void TranscriptFind::previous() {
    if (!cursor_) return;
    cursor_ = (*cursor_ + matches_.size() - 1) % matches_.size();
    held_ = matches_[*cursor_];
}

std::uint32_t TranscriptFind::matchesIn(std::size_t entry) const {
    const auto lo = std::lower_bound(matches_.begin(), matches_.end(), entry,
        [](const FindMatch& m, std::size_t e) { return m.entry < e; });
    auto hi = lo;
    while (hi != matches_.end() && hi->entry == entry) ++hi;
    return static_cast<std::uint32_t>(hi - lo);
}

} // namespace nexus
