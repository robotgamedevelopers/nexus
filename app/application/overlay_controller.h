// macOS & Cross-OS Overlay Controller for Nexus v2 Application Window:
//   - Hotkey toggle (Cmd+`) with smooth cubic-out zoom (0.97 -> 1.0) & opacity fade curve
//   - Escape (dismisses open menu/modal first, else hides overlay) & Cmd+Q hide (never quits)
//   - Cmd+Tab OS app switcher immediate hide without stealing keyboard back
//   - `hide_when_apps_open` LauncherWatch (Quicksilver Control-Space borderless panel via CGWindowListCopyWindowInfo)
//   - Structural guard: NEVER intercepts `core`'s Rescue chord -> L9 Rescue View
#pragma once

#include "core/interface/interface.h"
#include "core/window/window.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::application {

struct ScreenWindowInfo {
    std::uint32_t id = 0;
    std::string bundle;
    int layer = 0;
};

enum class OverlayAct : std::uint8_t {
    None = 0,
    Show,
    Hide,
};

enum class OverlayInputAction : std::uint8_t {
    DeliverToUi = 0,
    PassToCoreRescue,
    DismissMenuOrModal,
    ToggledShow,
    HiddenByUser,
    HiddenBySwitcherOrLauncher,
};

class LauncherWatch {
public:
    void keyed(const std::vector<ScreenWindowInfo>& on_screen, const std::vector<std::string>& listed);
    bool key_lost(const std::vector<ScreenWindowInfo>& on_screen, const std::vector<std::string>& listed);

private:
    std::vector<std::uint32_t> seen_;
};

using ScreenWindowQueryFn = std::function<std::vector<ScreenWindowInfo>()>;

std::vector<ScreenWindowInfo> query_platform_screen_windows();
void remember_platform_focus_owner();
void return_platform_overlay_focus(bool give_back);

class OverlayController {
public:
    OverlayController();

    void set_rescue_chord(nexus::core::interface::RescueChord chord) noexcept { rescue_chord_ = chord; }
    void set_hide_when_apps_open(std::vector<std::string> bundles);
    const std::vector<std::string>& hide_when_apps_open() const noexcept { return hide_when_apps_open_; }
    void set_screen_window_source(ScreenWindowQueryFn fn);

    bool visible() const noexcept { return visible_; }
    bool active() const noexcept { return active_; }
    bool keyed() const noexcept { return keyed_; }
    float alpha() const noexcept { return alpha_; }
    float zoom() const noexcept { return zoom_; }
    bool animating() const noexcept { return animating_; }
    bool last_hide_returned_focus() const noexcept { return last_hide_returned_focus_; }
    std::uint64_t launcher_hide_count() const noexcept { return launcher_hide_count_; }
    std::uint64_t rescue_pass_count() const noexcept { return rescue_pass_count_; }

    void restore_state(bool visible, bool keyed, float alpha, float zoom, std::vector<std::string> listed);

    OverlayAct trigger_hotkey();
    OverlayAct trigger_escape();
    OverlayAct trigger_switched_away();
    bool on_focus_change(bool focused);
    void step_curve(double dt_sec) noexcept;

    OverlayInputAction route_input(const nexus::core::interface::Input& in, bool menu_or_modal_open);

private:
    std::vector<ScreenWindowInfo> current_screen_windows() const;
    void apply_act(OverlayAct act, bool give_back_focus);

    nexus::core::interface::RescueChord rescue_chord_{};
    std::vector<std::string> hide_when_apps_open_;
    LauncherWatch launcher_watch_;
    ScreenWindowQueryFn custom_window_source_;

    bool visible_ = true;
    bool active_ = true;
    bool keyed_ = true;
    bool animating_ = false;
    bool last_hide_returned_focus_ = false;
    float alpha_ = 1.0f;
    float zoom_ = 1.0f;
    float anim_progress_ = 1.0f;
    bool anim_showing_ = true;
    std::uint64_t launcher_hide_count_ = 0;
    std::uint64_t rescue_pass_count_ = 0;
};

} // namespace nexus::app::application
