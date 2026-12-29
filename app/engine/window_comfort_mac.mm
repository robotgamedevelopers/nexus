// The macOS half of window_comfort.h, by the calls Prax's AppKit backend makes for v1.0.80.
#include "app/engine/window_comfort.h"

#import <AppKit/AppKit.h>
#import <IOKit/ps/IOPSKeys.h>
#import <IOKit/ps/IOPowerSources.h>
#import <IOKit/pwr_mgt/IOPM.h>

namespace nexus::app::engine {

WindowComfort system_window_comfort() {
    WindowComfort said;
    @autoreleasepool {
        said.reduced_motion = NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
        said.overlay_scrollbars = NSScroller.preferredScrollerStyle == NSScrollerStyleOverlay;
        said.saving_power = NSProcessInfo.processInfo.isLowPowerModeEnabled;
        if (CFTypeRef info = IOPSCopyPowerSourcesInfo()) {
            const CFStringRef from = IOPSGetProvidingPowerSourceType(info);
            if (from != nullptr && CFEqual(from, CFSTR(kIOPMBatteryPowerKey))) said.saving_power = true;
            CFRelease(info);
        }
    }
    return said;
}

}  // namespace nexus::app::engine
