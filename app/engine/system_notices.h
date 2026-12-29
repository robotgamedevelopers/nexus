// The notification centre's part of the window's notifications (v1.0.80 src/platform_mac.mm), for the program the system
// knows as the app. Which, when and in what words are the window's (window_notices.h).
//
// macOS asks the person's permission once, at the first notification and not before; a refusal is said once on stderr. A
// program with no bundle identifier (a test's) posts nothing: the centre refuses it.
#pragma once

#include "app/engine/notice_channel.h"

#include <cstdint>
#include <vector>

namespace nexus::app::engine {

// Once, before the first event is read: a click can be what started nexus.
void system_notices_start();
// Posts it in the place of its session's earlier one, or takes that one away.
void show_system_notice(const notice_channel::Notice& notice);
// The sessions whose notification was clicked since the last call, oldest first. A click wakes the window's loop.
std::vector<std::uint64_t> take_notice_clicks();

}  // namespace nexus::app::engine
