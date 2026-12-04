// The device's idiom, which the client policy reads (ui.idiom) to choose the window's form (docs/voice.md): "phone" on
// a phone, "pad" on a tablet, and "desktop" elsewhere. platform_ios.mm says which on iOS (UIKit's own idiom); Android has
// no idiom of its own, so its window takes the one its smallest width gives (idiomForWindow); the desktop builds
// never ask. The idiom is the form factor that every phone and tablet rule is keyed on (AGENTS.md, "Phones and
// tablets"), never the operating system.
#pragma once

#include <string>

namespace nexus {

std::string deviceIdiom();

// A window whose smaller side is at least this many logical pixels (density-independent pixels) is a tablet's: 600,
// Android's own line between a phone and a tablet (sw600dp), which the smallest iPad (744 pt) and the largest iPhone
// (440 pt) fall on either side of.
constexpr float kTabletSmallestWidth = 600;

// The idiom of a touch screen's window `width` by `height` logical pixels, in either orientation: "pad" when its
// smaller side is at least kTabletSmallestWidth, "phone" below it.
inline const char* idiomForWindow(float width, float height) {
    return (width < height ? width : height) >= kTabletSmallestWidth ? "pad" : "phone";
}

} // namespace nexus
