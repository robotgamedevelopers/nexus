// The overlay on macOS: the panel window/overlay.h drives, the hotkey, and what the system tells of other apps.
// Carried from v1.0.80 src/platform_mac.mm and the overlay panel of its Prax pin (lib/app/backends/appkit).
#pragma once

#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>

#include <memory>
#include <string>

#include "window/overlay.h"
#include "window/overlay_hotkey.h"

namespace nexus::core::window {
class AppleOverlay;
}

// While the window has the keyboard, the process and its main thread run at the priority of the app in front
// (v1.0.80 platform_mac.mm trackForegroundPriority). Stops when released.
@interface NexusForegroundPriority : NSObject
- (instancetype)initWithWindow:(NSWindow*)window enabled:(BOOL)enabled;
- (void)setEnabled:(BOOL)enabled;
- (void)stop;
@end

@interface NexusOverlayWatch : NSObject
- (instancetype)initWithOverlay:(nexus::core::window::AppleOverlay*)overlay window:(NSWindow*)window;
- (void)stop;
@end

namespace nexus::core::window {

// A borderless panel over every space and full-screen app, which takes the keyboard without activating nexus.
NSPanel* make_overlay_panel(NSRect content);

class AppleOverlay final : public OverlayPort {
public:
    AppleOverlay(NSWindow* window, OverlaySettings settings);
    ~AppleOverlay() override;
    AppleOverlay(const AppleOverlay&) = delete;
    AppleOverlay& operator=(const AppleOverlay&) = delete;

    // Sizes the hidden window to the screen and registers Command-backtick. With no hotkey the overlay shows itself:
    // nothing else could show it.
    void start();
    void tick_begins(std::uint64_t tick) noexcept { overlay_.begin_tick(tick); }
    void frame_shown(std::uint64_t answers) { overlay_.frame_ready(answers, now()); }
    // After the tick's events.
    void frame();
    // Command-Q hides the overlay; nexus keeps running. True when the event was that key.
    bool take_quit_key(NSEvent* event);

    // From NexusOverlayWatch.
    void became_key();
    void resigned_key();
    void other_app_activated(NSRunningApplication* app);
    void suspended() noexcept { yielded_ = true; }

    bool on_screen() const noexcept override { return window_.isVisible != NO; }
    bool has_keyboard() const noexcept override { return window_.isKeyWindow != NO; }
    bool cover_screen() override;
    void set_look(ToggleLook look) override;
    void order_in() override { [window_ orderFrontRegardless]; }
    void order_out() override { [window_ orderOut:nil]; }
    void pass_clicks(bool pass) override { window_.ignoresMouseEvents = pass; }
    void take_keyboard() override { [window_ makeKeyAndOrderFront:nil]; }
    void remember_focus_owner() override;
    void return_focus(bool give_back) override;
    void protect_focus(bool enabled, bool keyed) override;
    void yield_focus() override { yielded_ = true; }
    void transition(bool foreground_priority) override;

private:
    static double now() noexcept;
    static OSStatus hotkey_event(EventHandlerCallRef, EventRef event, void* context);
    OSStatus register_hotkey();
    void unregister_hotkey();
    void end_transition() noexcept;
    bool shown_to_person() const noexcept { return on_screen() && !window_.miniaturized && window_.alphaValue > 0; }
    bool launcher_opened();

    NSWindow* window_;
    Overlay overlay_;
    NexusForegroundPriority* priority_ = nil;
    NexusOverlayWatch* watch_ = nil;
    LauncherWatch launchers_;
    double launcher_check_at_ = 0;       // the second look for a launcher after a loss of the keyboard; 0 for none
    NSRunningApplication* focus_owner_ = nil;  // gets the keyboard back after a hide
    NSRunningApplication* last_other_ = nil;   // the last other app in front, for a show while nexus itself is
    bool yielded_ = false;               // the keyboard was given away on purpose: it is not taken back
    id transition_ = nil;
    double transition_until_ = 0;
    EventHotKeyRef hotkey_ = nullptr;
    EventHandlerRef hotkey_handler_ = nullptr;
    OverlayHotkeyPress press_;
};

}  // namespace nexus::core::window
