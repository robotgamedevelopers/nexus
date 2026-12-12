#pragma once

#include "view.h"

namespace nexus {

// The launch choices are independent of having a native window. Priority and
// focus protection also change live, so compute them from the current profile.
struct DesktopSettings {
    PrAppWindowBackdrop backdrop;
    bool accessory;
    bool foregroundPriority;
    bool protectFocus;
};

inline DesktopSettings desktopSettings(const UiFlags& flags, bool overlay) {
    return {static_cast<PrAppWindowBackdrop>(!overlay ? PrAppWindowBackdrop_Opaque :
                flags.overlay_blur ? PrAppWindowBackdrop_Blur : PrAppWindowBackdrop_Transparent),
            overlay && flags.overlay_accessory, flags.foreground_priority, overlay && flags.protect_overlay_focus};
}

inline void applyMobileSettings(View& view) {
    const auto& flags = view.windowApp.surface.flags;
    // View::fullWidthMessages() reads its flag at layout time, including after a live edit.
    view.dialogsAtTop = flags.mobile_top_dialogs;
    view.tapEndsEditing = flags.mobile_tap_ends_editing;
}

// Keep time reads and sample construction out of the disabled path.
template<class Record>
void recordIfEnabled(const UiFlags& flags, Record record) {
    if (flags.performance_recording) record();
}

}
