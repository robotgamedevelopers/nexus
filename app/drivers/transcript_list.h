// A session's transcript in memory, which knows from where on it differs from what the store holds, so that a change is
// kept by writing what changed and not the whole (session_record.h). Nothing in it can be changed behind its back: every
// way to change an entry is a function here, and the rest is read only.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

template <class Item>
class TranscriptList {
public:
    using Items = std::vector<Item>;
    using value_type = Item;
    using const_iterator = typename Items::const_iterator;
    using const_reverse_iterator = typename Items::const_reverse_iterator;

    TranscriptList() = default;
    TranscriptList(Items items) : items_(std::move(items)) {}
    TranscriptList(std::initializer_list<Item> items) : items_(items) {}
    TranscriptList(const TranscriptList&) = default;
    TranscriptList& operator=(const TranscriptList&) = default;
    // What is moved from holds nothing, and nothing the store is known to have.
    TranscriptList(TranscriptList&& o) noexcept
        : items_(std::move(o.items_)), same_(std::exchange(o.same_, 0)), stored_as_(std::exchange(o.stored_as_, 0)),
          untimed_(std::exchange(o.untimed_, 0)) {
        o.items_.clear();
    }
    TranscriptList& operator=(TranscriptList&& o) noexcept {
        if (this == &o) return *this;
        items_ = std::move(o.items_);
        o.items_.clear();
        same_ = std::exchange(o.same_, 0);
        stored_as_ = std::exchange(o.stored_as_, 0);
        untimed_ = std::exchange(o.untimed_, 0);
        return *this;
    }

    operator const Items&() const { return items_; }
    [[nodiscard]] std::size_t size() const { return items_.size(); }
    [[nodiscard]] bool empty() const { return items_.empty(); }
    [[nodiscard]] const_iterator begin() const { return items_.begin(); }
    [[nodiscard]] const_iterator end() const { return items_.end(); }
    [[nodiscard]] const_reverse_iterator rbegin() const { return items_.rbegin(); }
    [[nodiscard]] const_reverse_iterator rend() const { return items_.rend(); }
    [[nodiscard]] const Item& operator[](std::size_t i) const { return items_[i]; }
    [[nodiscard]] const Item& at(std::size_t i) const { return items_.at(i); }
    [[nodiscard]] const Item& front() const { return items_.front(); }
    [[nodiscard]] const Item& back() const { return items_.back(); }

    void reserve(std::size_t n) { items_.reserve(n); }
    void push_back(Item item) { items_.push_back(std::move(item)); }
    void insert(const_iterator where, Item item) {
        changed(static_cast<std::size_t>(where - items_.begin()));
        untimed_ = std::min(untimed_, static_cast<std::size_t>(where - items_.begin()));
        items_.insert(where, std::move(item));
    }
    void erase(const_iterator where) {
        changed(static_cast<std::size_t>(where - items_.begin()));
        untimed_ = std::min(untimed_, static_cast<std::size_t>(where - items_.begin()));
        items_.erase(where);
    }
    void append_text(std::size_t i, std::string_view text) {
        changed(i);
        items_[i].text.append(text);
    }
    template <class Harness>
    void mark_usage_card(std::size_t i, std::uint64_t card, Harness harness) {  // never stored
        items_[i].usage_card = card;
        items_[i].usage_harness = harness;
    }
    void set_text(std::size_t i, std::string text) {
        changed(i);
        items_[i].text = std::move(text);
    }
    void set_source(std::size_t i, std::string source) {
        changed(i);
        items_[i].source = std::move(source);
    }
    void resize(std::size_t n) {
        changed(n);
        untimed_ = std::min(untimed_, n);
        items_.resize(n);
    }
    void clear() { resize(0); }
    // Every entry added since the last call has this time, unless it has one or is known to have none (Item::time_unknown).
    // As the store is told of them, whose commit reads the session: const.
    void time_new_entries(std::uint64_t now_ms) const {
        for (std::size_t i = std::min(untimed_, items_.size()); i < items_.size(); ++i) {
            if (items_[i].at_ms != 0 || items_[i].time_unknown) continue;
            items_[i].at_ms = now_ms;
            same_ = std::min(same_, i);
        }
        untimed_ = items_.size();
    }

    // The entries before this one are as the store has them, if it still holds the write `stored_as` names (0: none).
    [[nodiscard]] std::size_t same() const { return same_; }
    [[nodiscard]] std::uint64_t stored_as() const { return stored_as_; }
    // The store holds this list whole, by the write named. Of the list's keeping and not of what it says: const.
    void stored(std::uint64_t as) const {
        same_ = items_.size();
        stored_as_ = as;
    }

private:
    void changed(std::size_t from) { same_ = std::min(same_, from); }

    mutable Items items_;
    mutable std::size_t same_ = 0;
    mutable std::uint64_t stored_as_ = 0;
    mutable std::size_t untimed_ = 0;   // the entries before this one were looked at by time_new_entries
};

}  // namespace nexus::app::drivers
