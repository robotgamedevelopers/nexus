// One wsl.exe child per RelayPort. Its process handle says nothing about a Linux process surviving in WSL2.
#pragma once

#include <cstdint>
#include "relay/relay_life.h"

namespace nexus::relay {

// The port waits outside its lock and reports the result under the lock after its I/O threads have joined.
// Only the wait primitive is supplied by the OS. The walk supplies an observable process handle instead.
class WslChild {
public:
    static constexpr std::uint32_t forever = 0xffffffffu;
    static constexpr std::uint32_t signaled = 0;

    explicit WslChild(bool launched) : clear_(!launched) {}

    template<class Handle, class Wait>
    bool waitForExit(Handle child, Wait wait) {
        clear_ = wait(child, forever) == signaled;
        return clear_;
    }

    // A failed launch permits retry. EOF, termination requested, or a failed wait cannot clear a running child.
    bool finish(RelayLife& life, const std::string& why, LifeMs now) const {
        life.ended(why, now);
        if (!clear_) life.stop();
        return clear_;
    }

private:
    bool clear_;
};

} // namespace nexus::relay
