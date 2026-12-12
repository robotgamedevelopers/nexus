// A phase after Begin still belongs to the page the gesture started on. UIKit keeps
// sending momentum after a page closes. Swallow it through the next Begin, including
// if the page reappears in the meantime. See WindowPan.tla.
#pragma once

#include <cstddef>
#include <cstdint>

namespace nexus {

class WindowPan {
public:
    void begin(std::uint64_t port, std::size_t tab) {
        port_ = port;
        tab_ = tab;
        discarded_ = false;
    }
    bool owns(std::uint64_t port) const { return port_ && port_ == port; }
    bool discarded() const { return discarded_; }
    bool leave(std::uint64_t visible, std::size_t tab) {
        if (!port_ || (port_ == visible && tab_ == tab)) return false;
        port_ = 0;
        discarded_ = true;
        return true;
    }
private:
    std::uint64_t port_ = 0;
    std::size_t tab_ = 0;
    bool discarded_ = false;
};

} // namespace nexus
