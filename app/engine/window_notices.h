// Which session the window looks at, told to the server, and which system notifications it asks for (v1.0.80
// src/frame_host.cpp stepAttention). The rules are app/sync/attention.h's and the server's marks; the settings and the
// words are the game's (scripts/views/window_notices.star).
#pragma once

#include "app/engine/notice_channel.h"
#include "app/starlark/starlark.h"
#include "app/sync/attention.h"
#include "app/sync/sync.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

inline constexpr char kWindowNoticesModule[] = "scripts/views/window_notices.star";

class WindowNotices {
public:
    // `looks_at`: the session of the selected tab while the window has the keyboard and is not locked, else 0.
    // `connected`: the server is heard. `now_ms`: a clock that never goes back.
    void step(sync::WindowSync& sync, const starlark::StarlarkHost& game, const std::string& layer, std::uint64_t looks_at,
              bool connected, std::uint64_t now_ms);

    // What to send to the program that posts, oldest first.
    std::vector<core::interface::Channel> take() { return std::exchange(out_, {}); }

private:
    void report(sync::WindowSync& sync, std::uint64_t looks_at, bool connected);
    void post(const starlark::StarlarkHost& game, const std::string& layer, const sync::Notification& n, bool sound,
              bool when_active);

    sync::AttentionReporter reporter_;
    sync::AttentionNotifier notifier_;
    std::optional<std::uint64_t> asked_;    // the view command that is not answered yet
    std::string name_;                      // the name under which the server keeps what this window views
    // What the last look at the marks was made of: with none of it changed there is nothing new.
    std::optional<std::pair<std::uint64_t, std::uint64_t>> seen_;   // the sync's applied number, and looks_at
    std::string reported_;                  // the last error said, so that it is said once
    std::vector<core::interface::Channel> out_;
};

}  // namespace nexus::app::engine
