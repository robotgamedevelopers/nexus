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
    // The view the server has taken, until its record comes: that is written a step after the answer. With it, the record's
    // version as the view was said.
    struct Taken { std::uint64_t view = 0, version = 0; bool answered = false; };
    std::optional<Taken> taken_;
    // What the last look was made of: with none of it changed there is nothing new.
    bool primed_ = false;
    std::uint64_t applied_ = 0, looked_at_ = 0, run_ = 0;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> marks_;    // each session's, by its number
    // The last settings that could be read; before any, none is posted.
    struct Settings { sync::NotifyRules rules; bool sound = true, when_active = true; };
    std::optional<Settings> settings_;
    std::string reported_;                  // the last error said, so that it is said once
    std::vector<core::interface::Channel> out_;
};

}  // namespace nexus::app::engine
