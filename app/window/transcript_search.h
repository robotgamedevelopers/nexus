#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::window {

// Supply only the units the transcript renderer displays, oldest entry first.
// Unit boundaries keep a hit within one drawable text fragment.
struct TranscriptSearchEntry {
    std::uint64_t id;
    template <std::size_t N>
    TranscriptSearchEntry(std::uint64_t id, const std::array<std::string_view, N>& units)
        : id(id), units_(units.data()), size_(N) {}

    TranscriptSearchEntry(std::uint64_t id, std::string_view text)
        : id(id), text_(text), size_(1) {}

    std::size_t size() const noexcept { return size_; }
    std::string_view unit(std::size_t i) const noexcept { return units_ ? units_[i] : text_; }

private:
    std::string_view text_;
    const std::string_view* units_ = nullptr;
    std::size_t size_ = 0;
};

struct TranscriptSearchHit {
    std::uint64_t entry_id;
    std::size_t unit;
    std::size_t offset;
    bool operator==(const TranscriptSearchHit& rhs) const noexcept {
        return entry_id == rhs.entry_id && unit == rhs.unit && offset == rhs.offset;
    }
    bool operator!=(const TranscriptSearchHit& rhs) const noexcept { return !(*this == rhs); }
};

class TranscriptSearch {
public:
    static constexpr std::size_t query_limit = 256;
    static constexpr std::size_t hit_limit = 100000;
    static constexpr std::size_t frame_budget = 48 * 1024;

    void set_query(std::string_view query) {
        if (query.size() > query_limit) {
            std::size_t end = query_limit;
            while (end > 0 && (static_cast<unsigned char>(query[end]) & 0xc0u) == 0x80u) --end;
            query = query.substr(0, end);
        }
        if (query == query_) return;
        query_ = query;
        folded_query_ = query;
        for (char& c : folded_query_) c = fold(c);
        revision_.reset();
        reset(0);
        held_.reset();
    }

    // A change to text, visibility, or display-unit order must change revision.
    // Each call scans newly available entries. A single oversized entry gets its own call.
    template <typename Entries>
    void refresh(const Entries& entries, std::uint64_t revision, std::size_t budget = frame_budget) {
        refresh(entries.size(), [&entries](std::size_t i) { return entries[i]; }, revision, budget);
    }

    template <typename EntryAt>
    void refresh(std::size_t count, EntryAt entry_at, std::uint64_t revision,
                 std::size_t budget = frame_budget) {
        if (revision_ != revision) {
            revision_ = revision;
            reset(query_.empty() ? 0 : count);
        }
        if (budget == 0 || !pending()) return;
        std::size_t spent = 0;
        do {
            const auto entry = entry_at(remaining_ - 1);
            std::size_t bytes = 0;
            for (std::size_t i = 0; i < entry.size(); ++i) bytes += entry.unit(i).size();
            if (spent > 0 && bytes > budget - spent) break;
            spent += std::max<std::size_t>(bytes, 1);
            --remaining_;
            append_hits(entry);
        } while (remaining_ > 0 && spent < budget && !capped_);

        // New chunks append older hits, so the index of any known match stays put.
        if (!cursor_ && !hits_.empty()) cursor_ = 0;
        if (held_) {
            const auto end = hits_.begin() + static_cast<std::ptrdiff_t>(hits_.size());
            const auto begin = hits_.begin() + static_cast<std::ptrdiff_t>(scanned_hits_);
            const auto found = std::find(begin, end, *held_);
            if (found != end) {
                cursor_ = static_cast<std::size_t>(found - hits_.begin());
                held_.reset();
            }
        }
        scanned_hits_ = hits_.size();
        if (!pending() && held_) {
            for (std::size_t i = hits_.size(); i-- > 0;) {
                const auto& hit = hits_[i];
                if (hit.entry_id > held_->entry_id ||
                    (hit.entry_id == held_->entry_id &&
                     (hit.unit > held_->unit || (hit.unit == held_->unit && hit.offset > held_->offset)))) {
                    cursor_ = i;
                    break;
                }
            }
            held_.reset();
        }
    }

    const std::string& query() const noexcept { return query_; }
    bool pending() const noexcept { return remaining_ > 0 && !capped_; }
    bool capped() const noexcept { return capped_; }
    // Newest to oldest, including the last match in each entry first.
    const std::vector<TranscriptSearchHit>& hits() const noexcept { return hits_; }
    std::size_t current_number() const noexcept { return cursor_ ? hits_.size() - *cursor_ : 0; }
    std::optional<TranscriptSearchHit> current() const {
        return cursor_ ? std::optional{hits_[*cursor_]} : std::nullopt;
    }

    void next() {
        if (!cursor_) return;
        cursor_ = *cursor_ == 0 ? hits_.size() - 1 : *cursor_ - 1;
        held_.reset();
    }

    void previous() {
        if (!cursor_) return;
        cursor_ = (*cursor_ + 1) % hits_.size();
        held_.reset();
    }

private:
    static char fold(char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }

    void reset(std::size_t remaining) {
        if (cursor_ && !held_) held_ = current();
        remaining_ = remaining;
        hits_.clear();
        cursor_.reset();
        capped_ = false;
        scanned_hits_ = 0;
    }

    void append_hits(const TranscriptSearchEntry& entry) {
        for (std::size_t i = entry.size(); i-- > 0;) {
            std::string text(entry.unit(i));
            for (char& c : text) c = fold(c);
            const std::size_t first = hits_.size();
            const std::size_t room = hit_limit - first;
            std::size_t next_slot = 0;
            for (auto at = text.find(folded_query_); at != std::string::npos;
                 at = text.find(folded_query_, at + folded_query_.size())) {
                if (room == 0) {
                    capped_ = true;
                    return;
                }
                const TranscriptSearchHit hit{entry.id, i, at};
                if (hits_.size() < hit_limit) {
                    hits_.push_back(hit);
                } else {
                    // Keep the latest offsets within this unit, without growing past the cap.
                    capped_ = true;
                    hits_[first + next_slot] = hit;
                    next_slot = (next_slot + 1) % room;
                }
            }
            auto unit_start = hits_.begin() + static_cast<std::ptrdiff_t>(first);
            std::rotate(unit_start, unit_start + static_cast<std::ptrdiff_t>(next_slot), hits_.end());
            std::reverse(unit_start, hits_.end());
            if (capped_) return;
        }
    }

    std::string query_;
    std::string folded_query_;
    std::optional<std::uint64_t> revision_;
    std::size_t remaining_ = 0;
    std::size_t scanned_hits_ = 0;
    std::vector<TranscriptSearchHit> hits_;
    std::optional<std::size_t> cursor_;
    std::optional<TranscriptSearchHit> held_;
    bool capped_ = false;
};

} // namespace nexus::window
