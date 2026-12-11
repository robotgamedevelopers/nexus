#include "overlay_controller.h"

#include <TargetConditionals.h>
#if defined(__APPLE__) && !TARGET_OS_IPHONE
#import <AppKit/AppKit.h>
#include <CoreGraphics/CoreGraphics.h>

#include <mutex>

namespace nexus::app::application {
namespace {

std::mutex g_focus_mu;
NSRunningApplication* g_saved_focus_owner = nil;

bool mac_gui_available() noexcept {
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d) return false;
    CFRelease(d);
    return true;
}

} // namespace

std::vector<ScreenWindowInfo> query_platform_screen_windows() {
    std::vector<ScreenWindowInfo> out;
    if (!mac_gui_available()) return out;
    @autoreleasepool {
        CFArrayRef list = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
            kCGNullWindowID);
        if (!list) return out;
        NSArray* windows = CFBridgingRelease(list);
        const pid_t me = NSRunningApplication.currentApplication.processIdentifier;
        for (NSDictionary* w in windows) {
            const pid_t pid = [w[(id)kCGWindowOwnerPID] intValue];
            if (pid == me) continue;
            NSRunningApplication* app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
            ScreenWindowInfo info{};
            info.id = [w[(id)kCGWindowNumber] unsignedIntValue];
            info.layer = [w[(id)kCGWindowLayer] intValue];
            NSString* bid = app.bundleIdentifier;
            if (bid != nil && bid.UTF8String != nullptr) info.bundle = bid.UTF8String;
            out.push_back(std::move(info));
        }
    }
    return out;
}

void remember_platform_focus_owner() {
    if (!mac_gui_available()) return;
    @autoreleasepool {
        NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
        NSRunningApplication* me = NSRunningApplication.currentApplication;
        if (front && ![front isEqual:me]) {
            std::lock_guard<std::mutex> lk(g_focus_mu);
            g_saved_focus_owner = front;
        }
    }
}

void return_platform_overlay_focus(bool give_back) {
    if (!mac_gui_available()) return;
    @autoreleasepool {
        NSRunningApplication* owner = nil;
        {
            std::lock_guard<std::mutex> lk(g_focus_mu);
            owner = g_saved_focus_owner;
            g_saved_focus_owner = nil;
        }
        if (!give_back || !owner || owner.terminated) return;
        NSRunningApplication* me = NSRunningApplication.currentApplication;
        if ([owner isEqual:me]) return;
        if (@available(macOS 14.0, *)) {
            [NSApp yieldActivationToApplication:owner];
            (void)[owner activateFromApplication:me options:0];
        }
    }
}

} // namespace nexus::app::application
#endif
