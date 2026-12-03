// How a system notification shows (platform.h postNotification), decided once for every platform: ui_flags
// notification_sound and notification_when_active, and whether nexus is the active app when it is posted. Pure.
//
// While nexus is the active app (its window has the keyboard) and notification_when_active is off, a notice is kept
// where the person can find it later and nothing interrupts them: no banner and no sound. macOS keeps it in the
// notification centre's list; Linux sends it at low urgency, which the desktops keep in their history without a popup
// (desktop_notify.h); Windows stands the notification-area icon, whose click shows it, without the balloon
// (platform_win.cpp). Otherwise it shows, with its sound when notification_sound is on.
#pragma once

namespace nexus {

struct NoticeLook {
    bool banner = true;     // a banner or balloon that shows by itself
    bool sound = true;      // the system's notification sound
};

constexpr NoticeLook noticeLook(bool sound, bool whenActive, bool active) {
    const bool shown = whenActive || !active;
    return {shown, shown && sound};
}

} // namespace nexus
