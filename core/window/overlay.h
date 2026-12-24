// The overlay: carries out what window/overlay_rules.h answers on a window it is given, with window/toggle_motion.h's
// zoom and fade on the hotkey. v1.0.80's carryOut, beginFrame, trace and key check (src/main.cpp:348-438, 1003-1065,
// 1357-1377, 1248-1279), apart from the OS: the platform's window is an OverlayPort, and time is an argument.
//
// A show puts the window on the screen unseen (alpha 0) and waits for a frame of nexus's own, asked for after the
// show; only then is the window seen and given the keyboard. The timings and what hides it are data (OverlaySettings).
//
// Models: core/models/CoreOverlay.tla (the rules, the keyboard, the veil and the fade) and CoreToggleMotion.tla (what
// is seen). core/tests/overlay_walk.cpp drives this class and writes the traces both are checked against.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "interface/interface.h"
#include "window/overlay_rules.h"
#include "window/toggle_motion.h"

namespace nexus::core::window {

// The application's to choose (scripts/views/window_overlay.star). These are v1.0.80's shipped values
// (policy/rules/config.json), which stand when it sends none.
struct OverlaySettings {
    ToggleTiming timing{};
    double key_check_seconds = 0.5;    // src/main.cpp kKeyCheckSeconds
    bool protect_focus = true;         // ui_flags.protect_overlay_focus
    bool foreground_priority = true;   // ui_flags.foreground_priority
    std::vector<std::string> hide_when_apps_open{"com.blacktree.Quicksilver"};
    // The hotkey: a physical key by its W3C code name, and interface::mod bits.
    std::string hotkey_code = "Backquote";
    std::uint32_t hotkey_modifiers = interface::mod::super;
    bool accessory = true;             // ui_flags.overlay_accessory: no Dock icon
};

// What the application is told of: each is one happening, not a state. `launched`: the hotkey is registered.
enum class OverlayNotice : std::uint8_t { launched = 1, shown, hidden };

enum class OverlayOp : std::uint8_t { hotkey = 0, present, escape, switched, observe, key_check, restore, reveal, motion };

// What was just done, for a test or a trace.
struct OverlayStep {
    OverlayOp op = OverlayOp::hotkey;
    OverlayAct act = OverlayAct::none;
    bool by_hotkey = false;
    bool ended = false;  // motion: a fade ended, and the window went off the screen
};

// The platform's window.
class OverlayPort {
public:
    virtual ~OverlayPort() = default;
    virtual bool on_screen() const noexcept = 0;
    virtual bool has_keyboard() const noexcept = 0;
    // Covers the screen the person is on; false when the window keeps the size it had.
    virtual bool cover_screen() = 0;
    virtual void set_look(ToggleLook look) = 0;
    virtual void order_in() = 0;  // on the screen, without the keyboard
    virtual void order_out() = 0;
    virtual void pass_clicks(bool pass) = 0;
    virtual void take_keyboard() = 0;
    // The app that has the keyboard as the overlay shows, and giving it back once the overlay hid.
    virtual void remember_focus_owner() = 0;
    virtual void return_focus(bool give_back) = 0;
    // Each frame while shown: takes back a keyboard lost without the person's doing. `yield_focus`: no recovery follows.
    virtual void protect_focus(bool enabled, bool keyed) = 0;
    virtual void yield_focus() = 0;
    // A show or hide begins: the system may be asked to hurry it.
    virtual void transition(bool foreground_priority) = 0;
    // The person sees the overlay come or go.
    virtual void noticed(OverlayNotice notice) { (void)notice; }
    virtual void stepped(const OverlayStep& step) { (void)step; }
};

class Overlay {
public:
    // A frame that answers no tick the presenter numbered, and one that is always fresh (the rescue view's).
    static constexpr std::uint64_t kUnknownTick = 0, kAnyTick = UINT64_MAX;

    explicit Overlay(OverlayPort& port, OverlaySettings settings = {}) : port_(port), settings_(std::move(settings)) {}

    // A press of the hotkey. While a show still waits for its frame, a press cancels it.
    void hotkey(double now);
    // Shows it, not by the hotkey (a launch with no hotkey, a notification's click). Nothing if it is up already.
    void present(double now);
    // Escape, Command-Q, another app coming forward. `hand_off`: the keyboard goes to another program (the browser).
    void dismiss(double now, bool hand_off = false);
    // The app switcher or a listed launcher: noted here, carried out by the next frame.
    void note_switched_away() noexcept { switched_ = true; }

    // Whether a press can bring it back once hidden. Without one a show that got no keyboard stays, since hidden it would
    // be gone for good (v1.0.80 hid it, and only a relaunch showed it again).
    void set_hotkey(bool registered) noexcept { hotkey_registered_ = registered; }

    // A tick begins; frames asked for from here on answer it or a later one.
    void begin_tick(std::uint64_t tick) noexcept { tick_ = tick; }
    // After the tick's events: the motion's step, the focus, the loss of the keyboard and the key check.
    void frame(double now);
    // A frame at the window's size was put on the window, drawn in answer to `tick`.
    void frame_ready(std::uint64_t tick, double now);

    // As the person sees it: a window fading out is hidden already.
    bool visible() const noexcept { return port_.on_screen() && !motion_.hiding(); }
    bool active() const noexcept { return port_.has_keyboard() && visible(); }
    bool veiled() const noexcept { return motion_.phase() == TogglePhase::veiled; }
    bool keyed() const noexcept { return rules_.keyed(); }
    bool key_check_pending() const noexcept { return key_check_at_.has_value(); }
    const ToggleMotion& motion() const noexcept { return motion_; }
    const OverlaySettings& settings() const noexcept { return settings_; }
    void configure(OverlaySettings settings) { settings_ = std::move(settings); }

private:
    void carry_out(OverlayOp op, OverlayAct act, double now, bool hand_off = false);
    void show(bool hotkey, double now);
    void hide(bool hotkey, bool hand_off, double now);
    void give_keyboard(double now);

    OverlayPort& port_;
    OverlaySettings settings_;
    OverlayRules rules_;
    ToggleMotion motion_;
    std::optional<double> key_check_at_;
    std::uint64_t tick_ = 0, veiled_at_tick_ = 0;
    bool switched_ = false, hotkey_registered_ = true;
};

}  // namespace nexus::core::window
