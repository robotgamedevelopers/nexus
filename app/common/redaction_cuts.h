#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace nexus::app {

// Map source boundaries onto sanitized output. A replacement spanning a cut
// belongs to the segment where its source starts.
class RedactionCutMap {
public:
    explicit RedactionCutMap(std::vector<std::size_t>* cuts) : cuts_(cuts) {}

    void replace(std::size_t start, std::size_t input, std::size_t output_at,
                 std::size_t output) {
        if (!cuts_) return;
        copy_through(start);
        while (next_ < cuts_->size() && (*cuts_)[next_] <= start + input) {
            (*cuts_)[next_++] = output_at + output;
        }
        source_ = start + input;
        target_ = output_at + output;
    }

    void copy_through(std::size_t end) {
        if (!cuts_) return;
        while (next_ < cuts_->size() && (*cuts_)[next_] <= end) {
            auto& cut = (*cuts_)[next_++];
            cut = target_ + (cut - source_);
        }
    }

private:
    std::vector<std::size_t>* cuts_;
    std::size_t next_ = 0;
    std::size_t source_ = 0;
    std::size_t target_ = 0;
};

class StreamRedactionCuts {
public:
    bool mark(std::size_t buffered) {
        if (buffered == 0) return false;
        pending_.push_back(buffered);
        return true;
    }

    // Boundary offsets in the current output batch. Discarded input maps to
    // the closest output edge, including PEM/token continuation suppression.
    std::vector<std::size_t> take() {
        std::vector<std::size_t> result;
        result.swap(ready_);
        return result;
    }

    std::vector<std::size_t> prefix(std::size_t bytes) const {
        if (pending_.empty()) return {};
        return {pending_.begin(), std::upper_bound(pending_.begin(), pending_.end(), bytes)};
    }

    // A mark past `at` sat in bytes that left the buffer. It is delivered with this output.
    void deliver_past(std::size_t at) {
        for (auto& cut : pending_) {
            if (cut > at) cut = at;
        }
    }

    void consume(std::size_t bytes, const std::vector<std::size_t>& mapped,
                 std::size_t output_end = 0) {
        if (pending_.empty()) return;
        ready_.insert(ready_.end(), mapped.begin(), mapped.end());
        const auto first = std::upper_bound(pending_.begin(), pending_.end(), bytes);
        ready_.insert(ready_.end(), static_cast<std::size_t>(first - pending_.begin()) - mapped.size(),
                      output_end);
        pending_.erase(pending_.begin(), first);
        for (auto& cut : pending_) cut -= bytes;
    }

private:
    std::vector<std::size_t> pending_;
    std::vector<std::size_t> ready_;
};

} // namespace nexus::app
