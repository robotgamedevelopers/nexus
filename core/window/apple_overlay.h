// The overlay on macOS: the panel window/overlay.h drives, the hotkey, and what the system tells of other apps.
// Carried from v1.0.80 src/platform_mac.mm and the overlay panel of its Prax pin (lib/app/backends/appkit).
#pragma once

#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>

#include <deque>
#include <functional>
#include <string>
#include <vector>

#include "window/overlay.h"
#include "window/overlay_hotkey.h"
#include "window/overlay_launch.h"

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
// Reads the app switcher's keys every 8 ms, until AppleOverlay::read_switcher answers false.
- (void)readSwitcher;
- (void)stop;
@end

namespace nexus::core::window {

// A borderless panel over every space and full-screen app, which takes the keyboard without activating nexus.
NSPanel* make_overlay_panel(NSRect content);

// The keys and the mouse held now, on the whole desktop.
struct HeldInput { bool command = false, tab = false, mouse_button = false; NSPoint mouse = NSZeroPoint; };

// What the overlay reads of the desktop. A test gives its own.
struct DesktopSources {
    std::function<std::vector<ScreenWindow>()> windows;
    std::function<HeldInput()> held;
};
DesktopSources desktop_sources();

class AppleOverlay final : public OverlayPort {
public:
    AppleOverlay(NSWindow* window, OverlaySettings settings, DesktopSources desktop = desktop_sources());
    ~AppleOverlay() override;
    AppleOverlay(const AppleOverlay&) = delete;
    AppleOverlay& operator=(const AppleOverlay&) = delete;

    // Sizes the hidden window to the screen and registers the hotkey, or waits with it for the first configure().
    void start(bool settings_follow);
    // The first registers the hotkey; with none the overlay shows itself, since nothing else could show it. A later one
    // changes what differs, and a hotkey that cannot be had leaves the one before.
    void configure(const OverlaySettings& settings);
    // The part of start() that listens to the system, with no hotkey.
    void watch();
    // A press of the hotkey.
    void press() { overlay_.hotkey(now()); }
    void dismiss(bool hand_off = false) { overlay_.dismiss(now(), hand_off); }
    void present() { overlay_.present(now()); }
    // Gone with its hotkey while its process stays (the window was quit), or there again, hidden, for the settings that
    // follow to register a hotkey as a launch's do.
    void set_there(bool there);
    bool take_notice(OverlayNotice& out);
    const Overlay& state() const noexcept { return overlay_; }
    // The application draws while the window is on the screen, and not while it is hidden.
    bool wants_frames() const noexcept { return on_screen(); }
    void tick_begins(std::uint64_t tick) noexcept { overlay_.begin_tick(tick); }
    void frame_shown(std::uint64_t answers);
    // After the tick's events.
    void frame();
    // Command-Q hides the overlay; nexus keeps running. True when the event was that key.
    bool take_quit_key(NSEvent* event);

    // From NexusOverlayWatch.
    void became_key();
    void resigned_key();
    void other_app_activated(NSRunningApplication* app);
    void suspended() noexcept { yielded_ = true; }
    // Whether to go on reading.
    bool read_switcher();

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
    void noticed(OverlayNotice notice) override { notices_.push_back(notice); }

private:
    static double now() noexcept;
    static OSStatus hotkey_event(EventHandlerCallRef, EventRef event, void* context);
    OSStatus register_hotkey(const std::string& code, std::uint32_t modifiers);
    void unregister_hotkey();
    void end_transition() noexcept;
    bool shown_to_person() const noexcept { return on_screen() && !window_.miniaturized && window_.alphaValue > 0; }
    bool launcher_opened();

    NSWindow* window_;
    DesktopSources desktop_;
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
    OverlayHotkeyHolder holder_;
    std::deque<OverlayNotice> notices_;
};

}  // namespace nexus::core::window
