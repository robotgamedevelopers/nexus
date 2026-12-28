// The bus's records in memory (swap row 3.1): shared until changed. Copying a list copies one pointer, whatever its
// records hold, so an operation works on a copy of the whole bus and a refused commit drops the copy. A record is copied
// only when it is edited, so what an operation changed is found by comparing addresses. The model is AppBusKept.tla.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace nexus::app::bus {

// An ordered list of records. Reading gives const records; edit() is the only way to write one.
template <class T>
class Records {
    using Row = std::shared_ptr<const T>;
    using Rows = std::vector<Row>;

public:
    using value_type = T;

    class const_iterator {
    public:
        using iterator_category = std::random_access_iterator_tag;
        using value_type = T;
        using difference_type = std::ptrdiff_t;
        using pointer = const T*;
        using reference = const T&;

        const_iterator() = default;
        explicit const_iterator(const Row* at) : at_(at) {}
        reference operator*() const { return **at_; }
        pointer operator->() const { return at_->get(); }
        reference operator[](difference_type n) const { return *at_[n]; }
        const_iterator& operator++() { ++at_; return *this; }
        const_iterator operator++(int) { auto was = *this; ++at_; return was; }
        const_iterator& operator--() { --at_; return *this; }
        const_iterator operator--(int) { auto was = *this; --at_; return was; }
        const_iterator& operator+=(difference_type n) { at_ += n; return *this; }
        const_iterator& operator-=(difference_type n) { at_ -= n; return *this; }
        friend const_iterator operator+(const_iterator a, difference_type n) { return const_iterator(a.at_ + n); }
        friend const_iterator operator+(difference_type n, const_iterator a) { return const_iterator(a.at_ + n); }
        friend const_iterator operator-(const_iterator a, difference_type n) { return const_iterator(a.at_ - n); }
        friend difference_type operator-(const_iterator a, const_iterator b) { return a.at_ - b.at_; }
        friend bool operator==(const_iterator a, const_iterator b) { return a.at_ == b.at_; }
        friend bool operator!=(const_iterator a, const_iterator b) { return a.at_ != b.at_; }
        friend bool operator<(const_iterator a, const_iterator b) { return a.at_ < b.at_; }
        friend bool operator>(const_iterator a, const_iterator b) { return b < a; }
        friend bool operator<=(const_iterator a, const_iterator b) { return !(b < a); }
        friend bool operator>=(const_iterator a, const_iterator b) { return !(a < b); }

    private:
        const Row* at_ = nullptr;
    };
    using iterator = const_iterator;

    const_iterator begin() const { return const_iterator(rows_ ? rows_->data() : nullptr); }
    const_iterator end() const { return const_iterator(rows_ ? rows_->data() + rows_->size() : nullptr); }
    auto rbegin() const { return std::make_reverse_iterator(end()); }
    auto rend() const { return std::make_reverse_iterator(begin()); }
    std::size_t size() const { return rows_ ? rows_->size() : 0; }
    bool empty() const { return size() == 0; }
    const T& operator[](std::size_t i) const { return *(*rows_)[i]; }
    const T& front() const { return (*this)[0]; }
    const T& back() const { return (*this)[size() - 1]; }

    // The same list, untouched since one was copied from the other.
    bool same_list(const Records& o) const { return rows_ == o.rows_; }

    // The record to write. A reference read before it may be of the record as it was: read this one after.
    T& edit(std::size_t i) {
        Row& row = own()[i];
        if (!only(row)) row = std::make_shared<T>(*row);
        return const_cast<T&>(*row);  // every row is made as a T that is not const (make_shared<T>)
    }
    void push_back(T record) { own().push_back(std::make_shared<T>(std::move(record))); }
    void reserve(std::size_t n) { own().reserve(n); }
    void clear() { rows_.reset(); }
    const_iterator erase(const_iterator at) {
        const auto i = at - begin();
        Rows& rows = own();
        rows.erase(rows.begin() + i);
        return begin() + i;
    }
    // Takes out every record `out` says yes to; how many. A list with none keeps its rows.
    template <class Out>
    std::size_t erase_if(Out out) {
        if (std::none_of(begin(), end(), out)) return 0;
        Rows& rows = own();
        const std::size_t before = rows.size();
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Row& r) { return out(*r); }), rows.end());
        return before - rows.size();
    }
    template <class Less>
    void sort(Less less) {
        if (std::is_sorted(begin(), end(), less)) return;
        Rows& rows = own();
        std::sort(rows.begin(), rows.end(), [&](const Row& a, const Row& b) { return less(*a, *b); });
    }

private:
    template <class P>
    static bool only(const std::shared_ptr<P>& p) {
        if (p.use_count() != 1) return false;
        std::atomic_thread_fence(std::memory_order_acquire);  // another holder's last read is before its release
        return true;
    }
    Rows& own() {
        if (!rows_) {
            rows_ = std::make_shared<Rows>();
        } else if (!only(rows_)) {
            rows_ = std::make_shared<Rows>(*rows_);
        }
        return *rows_;
    }

    std::shared_ptr<Rows> rows_;
};

// One value shared the same way.
template <class V>
class Shared {
public:
    Shared() : value_(std::make_shared<V>()) {}
    Shared(V value) : value_(std::make_shared<V>(std::move(value))) {}
    const V& operator*() const { return *value_; }
    const V* operator->() const { return value_.get(); }
    bool same(const Shared& o) const { return value_ == o.value_; }
    V& edit() {
        if (value_.use_count() != 1) value_ = std::make_shared<V>(*value_);
        else std::atomic_thread_fence(std::memory_order_acquire);
        return *value_;
    }

private:
    std::shared_ptr<V> value_;  // never null: a moved-from Shared is only assigned to or destroyed
};

}  // namespace nexus::app::bus
