// Whether the person sees a phone's or a tablet's window (FrameHost::attending), for every touch platform: iOS and
// iPadOS now, the Android port by the same facts. A notification posts only for a session the person does not see.
#pragma once

namespace nexus {

// Seen while the app is the active one (not inactive under a system sheet, not in the background) and unlocked (its
// own lock screen is not over it): anything else, a session that needs the person is not seen, and notifies.
constexpr bool touchAttending(bool appActive, bool unlocked) {
    return appActive && unlocked;
}

} // namespace nexus
