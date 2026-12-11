#include "overlay_controller.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::application {
namespace {

constexpr int kMenuBarLayerThreshold = 25; // kCGStatusWindowLevel on macOS
constexpr double kCurveDurationSec = 0.14;
constexpr float kMinZoomScale = 0.97f;

bool bundle_listed(const std::vector<std::string>& listed, std::string_view bundle) noexcept {
    if (bundle.empty()) return false;
    for (const auto& item : listed) {
        if (item == bundle) return true;
    }
    return false;
}

bool is_any_rescue_chord(const nexus::core::interface::Input& in,
                         const nexus::core::interface::RescueChord& custom) noexcept {
    if (nexus::core::interface::is_rescue_chord(in, custom)) return true;
    nexus::core::window::WindowEvent we{};
    we.kind = in.kind;
    we.modifiers = in.modifiers;
    we.key_code = in.key_code;
    we.key_sym = in.key_sym;
    we.repeated = in.repeated;
    return nexus::core::window::is_platform_rescue_chord(we, custom, true);
}

} // namespace

void LauncherWatch::keyed(const std::vector<ScreenWindowInfo>& on_screen, const std::vector<std::string>& listed) {
    seen_.clear();
    for (const auto& w : on_screen) {
        if (w.layer < kMenuBarLayerThreshold && bundle_listed(listed, w.bundle)) {
            seen_.push_back(w.id);
        }
    }
}

bool LauncherWatch::key_lost(const std::vector<ScreenWindowInfo>& on_screen, const std::vector<std::string>& listed) {
    bool opened = false;
    for (const auto& w : on_screen) {
        if (w.layer >= kMenuBarLayerThreshold || !bundle_listed(listed, w.bundle)) continue;
        if (std::find(seen_.begin(), seen_.end(), w.id) == seen_.end()) {
            seen_.push_back(w.id);
            opened = true;
        }
    }
    return opened;
}

#if !defined(__APPLE__)
std::vector<ScreenWindowInfo> query_platform_screen_windows() { return {}; }
void remember_platform_focus_owner() {}
void return_platform_overlay_focus(bool) {}
#endif

OverlayController::OverlayController()
    : hide_when_apps_open_{"com.blacktree.Quicksilver"} {
    launcher_watch_.keyed(current_screen_windows(), hide_when_apps_open_);
}

void OverlayController::set_hide_when_apps_open(std::vector<std::string> bundles) {
    hide_when_apps_open_ = std::move(bundles);
    if (visible_ && active_) {
        launcher_watch_.keyed(current_screen_windows(), hide_when_apps_open_);
    }
}

void OverlayController::set_screen_window_source(ScreenWindowQueryFn fn) {
    custom_window_source_ = std::move(fn);
    if (visible_ && active_) {
        launcher_watch_.keyed(current_screen_windows(), hide_when_apps_open_);
    }
}

std::vector<ScreenWindowInfo> OverlayController::current_screen_windows() const {
    if (custom_window_source_) return custom_window_source_();
    return query_platform_screen_windows();
}

void OverlayController::restore_state(bool visible, bool keyed, float alpha, float zoom, std::vector<std::string> listed) {
    visible_ = visible;
    active_ = visible;
    keyed_ = keyed;
    alpha_ = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 1.0f;
    zoom_ = std::isfinite(zoom) ? std::clamp(zoom, kMinZoomScale, 1.0f) : 1.0f;
    animating_ = false;
    anim_progress_ = 1.0f;
    if (!listed.empty()) hide_when_apps_open_ = std::move(listed);
    if (visible_ && active_) {
        launcher_watch_.keyed(current_screen_windows(), hide_when_apps_open_);
    }
}

void OverlayController::apply_act(OverlayAct act, bool give_back_focus) {
    if (act == OverlayAct::Show) {
        remember_platform_focus_owner();
        visible_ = true;
        active_ = true;
        keyed_ = true;
        anim_showing_ = true;
        anim_progress_ = 0.0f;
        animating_ = true;
        alpha_ = 0.15f;
        zoom_ = kMinZoomScale;
        last_hide_returned_focus_ = false;
        launcher_watch_.keyed(current_screen_windows(), hide_when_apps_open_);
    } else if (act == OverlayAct::Hide) {
        const bool should_return = give_back_focus && visible_ && active_;
        visible_ = false;
        active_ = false;
        keyed_ = false;
        anim_showing_ = false;
        anim_progress_ = 0.0f;
        animating_ = true;
        last_hide_returned_focus_ = should_return;
        return_platform_overlay_focus(should_return);
    }
}

OverlayAct OverlayController::trigger_hotkey() {
    if (visible_ && active_) {
        apply_act(OverlayAct::Hide, true);
        return OverlayAct::Hide;
    }
    apply_act(OverlayAct::Show, false);
    return OverlayAct::Show;
}

OverlayAct OverlayController::trigger_escape() {
    if (!visible_) return OverlayAct::None;
    apply_act(OverlayAct::Hide, true);
    return OverlayAct::Hide;
}

OverlayAct OverlayController::trigger_switched_away() {
    if (!visible_) return OverlayAct::None;
    apply_act(OverlayAct::Hide, false);
    return OverlayAct::Hide;
}

bool OverlayController::on_focus_change(bool focused) {
    if (focused) {
        active_ = visible_;
        if (visible_) {
            keyed_ = true;
            launcher_watch_.keyed(current_screen_windows(), hide_when_apps_open_);
        }
        return false;
    }
    active_ = false;
    if (!visible_) return false;
    if (launcher_watch_.key_lost(current_screen_windows(), hide_when_apps_open_)) {
        ++launcher_hide_count_;
        apply_act(OverlayAct::Hide, false);
        return true;
    }
    if (keyed_) {
        apply_act(OverlayAct::Hide, false);
        return true;
    }
    return false;
}

void OverlayController::step_curve(double dt_sec) noexcept {
    if (!animating_) return;
    const double step = (std::isfinite(dt_sec) && dt_sec > 0.0) ? (dt_sec / kCurveDurationSec) : 0.25;
    anim_progress_ = static_cast<float>(std::min(1.0, static_cast<double>(anim_progress_) + step));
    const float inv = 1.0f - anim_progress_;
    const float cubic_out = 1.0f - (inv * inv * inv);
    if (anim_showing_) {
        alpha_ = 0.15f + 0.85f * cubic_out;
        zoom_ = kMinZoomScale + (1.0f - kMinZoomScale) * cubic_out;
    } else {
        alpha_ = 1.0f - cubic_out;
        zoom_ = 1.0f - (1.0f - kMinZoomScale) * cubic_out;
    }
    if (anim_progress_ >= 1.0f) {
        animating_ = false;
        alpha_ = anim_showing_ ? 1.0f : 0.0f;
        zoom_ = anim_showing_ ? 1.0f : kMinZoomScale;
    }
}

OverlayInputAction OverlayController::route_input(const nexus::core::interface::Input& in, bool menu_or_modal_open) {
    using IK = nexus::core::interface::InputKind;
    namespace mod = nexus::core::interface::mod;

    // Structural Rescue Chord Guard: NEVER intercept or consume core's Rescue chord!
    if (is_any_rescue_chord(in, rescue_chord_)) {
        ++rescue_pass_count_;
        return OverlayInputAction::PassToCoreRescue;
    }

    if (in.kind == IK::focus) {
        if (on_focus_change(in.focused)) {
            return OverlayInputAction::HiddenBySwitcherOrLauncher;
        }
        return OverlayInputAction::DeliverToUi;
    }

    if (in.kind != IK::key_down) return OverlayInputAction::DeliverToUi;

    const std::uint32_t chord_mods = in.modifiers & (mod::shift | mod::control | mod::alt | mod::super);

    // Hotkey toggle: Cmd+` (macOS keyCode 50 or key_sym '`')
    if (chord_mods == mod::super && (in.key_sym == '`' || in.key_code == 50u)) {
        if (in.repeated) return OverlayInputAction::HiddenByUser;
        const OverlayAct act = trigger_hotkey();
        return act == OverlayAct::Show ? OverlayInputAction::ToggledShow : OverlayInputAction::HiddenByUser;
    }

    // Cmd+Q on macOS: hides overlay, NEVER terminates!
    if (chord_mods == mod::super && (in.key_sym == 'q' || in.key_sym == 'Q' || in.key_code == 12u)) {
        if (!in.repeated) (void)trigger_escape();
        return OverlayInputAction::HiddenByUser;
    }

    // Cmd+Tab OS switcher: hides immediately and leaves keyboard with switcher.
    if (chord_mods == mod::super && (in.key_sym == '\t' || in.key_sym == 9u || in.key_code == 48u)) {
        (void)trigger_switched_away();
        return OverlayInputAction::HiddenBySwitcherOrLauncher;
    }

    // Plain Escape: dismiss open menu/modal first (restoring composer caret R246), else hide overlay.
    if (chord_mods == 0u && (in.key_sym == 27u || in.key_code == 53u)) {
        if (menu_or_modal_open) return OverlayInputAction::DismissMenuOrModal;
        if (!in.repeated) (void)trigger_escape();
        return OverlayInputAction::HiddenByUser;
    }

    return OverlayInputAction::DeliverToUi;
}

} // namespace nexus::app::application
