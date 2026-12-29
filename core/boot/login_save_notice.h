// The parent closes the main connection to ask the server to end. Its other local pair (descriptor 1 in the
// child, the same one on which core took IFACE at startup) survives that close. One fixed frame at stop tells
// the parent how many milliseconds a login already being saved may still need, 0 for none. No account, token or log text.
#pragma once

#include "ordered_stop.h"
#include "../platform/platform.h"

#include <array>
#include <cstdint>

namespace nexus::core::boot {

class LoginSaveNotice {
    using Frame = std::array<std::uint8_t, 8>;
    static Frame frame(std::uint64_t left) {
        return {{0, 'N', 'X', 'L', 'S', 1, static_cast<std::uint8_t>(left >> 8), static_cast<std::uint8_t>(left)}};
    }

public:
    static void send(const platform::Handle& parent, std::uint64_t left) {
        if (left > kLoginSaveMaxMs) return;
        const Frame out = frame(left);
        (void)platform::write_all_timeout(parent, out.data(), out.size(), 0);
    }

    // Only after asking the server to end. Never wait for the notice. Retain a split frame across polls and
    // accept at most one, so neither a second message nor repeated polling can move the deadline.
    std::uint64_t read(const platform::Handle& child) {
        if (used_ == input_.size() || !child.valid()) return left_;
        std::size_t got = 0;
        (void)platform::read_some_timeout(child, input_.data() + used_, input_.size() - used_, 0, got);
        used_ += got;
        if (used_ == input_.size()) {
            const auto ms = static_cast<std::uint64_t>(input_[6]) * 256 + input_[7];
            heard_ = input_ == frame(ms) && ms <= kLoginSaveMaxMs;
            if (heard_) left_ = ms;
        }
        return left_;
    }

    // A whole notice was read, also one that says 0.
    bool heard() const noexcept { return heard_; }

private:
    Frame input_{};
    std::size_t used_ = 0;
    std::uint64_t left_ = 0;
    bool heard_ = false;
};

}  // namespace nexus::core::boot
