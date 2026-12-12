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

std::vector<std::size_t> TranscriptFind::find(std::string_view text, std::string_view query, bool exact) {
    std::vector<std::size_t> at;
    if (query.empty() || query.size() > text.size()) return at;
    for (std::size_t i = 0; i + query.size() <= text.size();) {
        std::size_t k = 0;
        while (k < query.size() && (exact ? text[i + k] == query[k] : fold(text[i + k]) == fold(query[k]))) ++k;
        if (k == query.size()) {
            at.push_back(i);
            i += query.size();
        } else {
            ++i;
        }
    }
    return at;
}

void TranscriptFind::configure(FindOptions options) {
    if (options == options_) return;
    if (options.caseSensitive != options_.caseSensitive) forget(); // folded units cannot recover case
    if (options.caseSensitive != options_.caseSensitive || options.oldestFirst != options_.oldestFirst) {
        fresh_ = true;
        held_.reset();
        generation_ = ~std::uint64_t(0);
    }
    options_ = options;
}

void TranscriptFind::setQuery(std::string_view query) {
    if (query.size() > kMaxQueryBytes) {
        std::size_t n = kMaxQueryBytes;     // the cut falls before a character's first byte
        while (n > 0 && (static_cast<unsigned char>(query[n]) & 0xC0) == 0x80) --n;
        query = query.substr(0, n);
    }
    if (query == query_) return;
    query_ = std::string(query);
    ++querySerial_;
    fresh_ = true;
    held_.reset();
    generation_ = ~std::uint64_t(0);    // count again at the next refresh
}

void TranscriptFind::refresh(const std::vector<Entry>& entries, std::uint64_t generation, const Units& units, bool force,
                             std::size_t budget) {
    if (!force && !pending_ && generation == generation_ && entries.size() == counted_) return;
    generation_ = generation;
    counted_ = entries.size();
    const auto before = cursor_;
    matches_.clear();
    capped_ = false;
    // Kept entries the transcript no longer holds go once there are many more than it holds (an empty count, as the
    // bar opening makes, keeps them).
    if (!entries.empty() && kept_.size() > 2 * entries.size() + 64) {
        std::unordered_map<std::uint64_t, Kept> still;
        for (const Entry& e : entries) {
            if (const auto k = kept_.find(e.origin); e.origin != 0 && k != kept_.end()) still.emplace(k->first, std::move(k->second));
        }
        kept_ = std::move(still);
    }
    // The units of entries from the server not yet made, starting at the chosen end, within the budget.
    const auto made = [&](const Entry& e) {
        const auto k = kept_.find(e.origin);
        return k != kept_.end() && k->second.kind == e.kind && k->second.size == e.text.size();
    };
    pending_ = false;
    std::size_t spent = 0;      // an entry past the whole budget is made alone, in a call of its own
    for (std::size_t j = 0; j < entries.size(); ++j) {
        const auto i = options_.oldestFirst ? j : entries.size() - 1 - j;
        const Entry& e = entries[i];
        if (e.origin == 0 || made(e)) continue;
        if (budget != SIZE_MAX && (budget == 0 || (spent > 0 && spent + e.text.size() > budget))) {
            pending_ = true;
            break;
        }
        spent += e.text.size();
        Kept& k = kept_[e.origin];
        k = Kept{e.kind, e.text.size(), units(i), 0, 0};
        if (!options_.caseSensitive) for (auto& unit : k.units)
            for (char& c : unit) c = fold(c);
    }
    if (query_.empty()) {
        cursor_.reset();
        held_.reset();
        return;
    }
    // The query folded once; a kept entry's units are kept folded, so counting them is a plain search (the same
    // matches find() gives: folding keeps every byte's place).
    std::string folded = query_;
    if (!options_.caseSensitive) for (char& c : folded) c = fold(c);
    const auto counted = [&](const std::vector<std::string>& list) {
        std::uint32_t n = 0;
        for (const auto& unit : list) n += static_cast<std::uint32_t>(find(unit, query_, options_.caseSensitive).size());
        return n;
    };
    const auto countedFolded = [&](const std::vector<std::string>& list) {
        std::uint32_t n = 0;
        for (const std::string_view unit : list) {
            for (std::size_t at = unit.find(folded); at != std::string_view::npos; at = unit.find(folded, at + folded.size())) ++n;
        }
        return n;
    };
    for (std::size_t i = 0; i < entries.size() && !capped_; ++i) {
        const Entry& e = entries[i];
        std::uint32_t n = 0;
        if (e.origin == 0) {
            n = counted(units(i));
        } else {
            if (!made(e)) continue;     // not made yet (pending): counted once it is
            Kept& k = kept_[e.origin];
            if (k.query != querySerial_) {
                k.count = countedFolded(k.units);
                k.query = querySerial_;
            }
            n = k.count;
        }
        for (std::uint32_t ordinal = 0; ordinal < n; ++ordinal) {
            if (matches_.size() == kMaxMatches) {
                capped_ = true;
                break;
            }
            matches_.push_back(FindMatch{e.origin, i, ordinal});
        }
    }
    if (matches_.empty()) {
        cursor_.reset();
        held_.reset();
        return;
    }
    if (fresh_ || !held_) {
        cursor_ = options_.oldestFirst ? 0 : matches_.size() - 1;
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
    if (!cursor_ || (!options_.wrap && *cursor_ + 1 == matches_.size())) return;
    cursor_ = (*cursor_ + 1) % matches_.size();
    held_ = matches_[*cursor_];
}

void TranscriptFind::previous() {
    if (!cursor_ || (!options_.wrap && *cursor_ == 0)) return;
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
