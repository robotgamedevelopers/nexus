#pragma once

#include <cstddef>
#include <vector>

namespace nexus::app {

// Marks on a stream's input and where they fall in its output. The scanner says how far it has read and how long its
// output then is; a mark falls where the output stood when the input before it had been read.
class StreamRedactionCuts {
public:
    void mark(std::size_t at) { pending_.push_back(at); }  // from the front of the input still held, never before the last

    // Read up to `input`, with `output` bytes given by this call so far.
    void reached(std::size_t input, std::size_t output) {
        for (; next_ < pending_.size() && pending_[next_] <= input; ++next_) ready_.push_back(output);
    }
    // The call ends: `input` bytes leave the front.
    void consumed(std::size_t input) {
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(next_));
        next_ = 0;
        for (auto& at : pending_) at -= input;
    }
    std::vector<std::size_t> take() {
        std::vector<std::size_t> result;
        result.swap(ready_);
        return result;
    }

private:
    std::vector<std::size_t> pending_;
    std::vector<std::size_t> ready_;
    std::size_t next_ = 0;
};

} // namespace nexus::app
