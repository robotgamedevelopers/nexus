// Whose words the server's are, while one window follows another on the one connection the server has: from the moment
// the server is told that its window is gone until it says so, what it sends was meant for that window, and is nobody's.
// A window may be gone again before the server has answered for the last one, so the answers are counted.
//
// Model: app/engine/models/EngineWindowLink.tla, walked by app/engine/window_link_walk.cpp.
#pragma once

#include <cstdint>

namespace nexus::app::engine {

class WindowLink {
public:
    void told() noexcept { ++owed_; }                       // the server was told that its window is gone
    void answered() noexcept { if (owed_ != 0) --owed_; }   // and what it sends from here on is for the next
    void new_server() noexcept { owed_ = 0; }
    bool passes() const noexcept { return owed_ == 0; }

private:
    std::uint32_t owed_ = 0;
};

}  // namespace nexus::app::engine
