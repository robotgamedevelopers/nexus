// nexus core, layer 8: the overlay's shows and hides, carried from v1.0.80 src/main.cpp.
#include "window/overlay.h"

#include <cstdio>
#include <utility>

namespace nexus::core::window {

void Overlay::hotkey(double now) {
    carry_out(OverlayOp::hotkey, veiled() ? rules_.escape(true) : rules_.hotkey(visible(), active()), now);
}

void Overlay::present(double now) {
    if (veiled() || active()) return;
    carry_out(OverlayOp::present, rules_.hotkey(visible(), false), now);
}

void Overlay::dismiss(double now, bool hand_off) {
    carry_out(OverlayOp::escape, rules_.escape(visible()), now, hand_off);
}

void Overlay::frame(double now) {
    // The switcher gives the keyboard to the app the person picks, so nexus gives none back.
    if (std::exchange(switched_, false)) carry_out(OverlayOp::switched, rules_.switched_away(visible()), now, true);
    if (veiled()) return;
    if (motion_.moving()) {
        const ToggleMotion::Frame step = motion_.frame(now);
        port_.set_look(step.look);
        if (step.order_out) {
            port_.order_out();
            port_.pass_clicks(false);
            port_.set_look({0, 1});
        }
        port_.stepped({OverlayOp::motion, OverlayAct::none, false, step.order_out});
    }
    if (!visible()) return;
    const bool had = active();
    port_.protect_focus(settings_.protect_focus, rules_.keyed());
    if (!had && active()) port_.stepped({OverlayOp::restore, OverlayAct::none, false, false});
    carry_out(OverlayOp::observe, rules_.observe(visible(), active()), now);
    if (!key_check_at_ || now < *key_check_at_) return;
    key_check_at_.reset();
    OverlayAct act = rules_.key_check(visible(), active());
    if (act == OverlayAct::hide && !hotkey_registered_) {
        act = OverlayAct::none;
        std::fprintf(stderr, "nexus: the overlay did not get the keyboard within %.1f s of showing. It stays, since it has "
            "no hotkey to bring it back; click it to type\n", settings_.key_check_seconds);
    } else if (act == OverlayAct::hide) {
        std::fprintf(stderr, "nexus: the overlay did not get the keyboard within %.1f s of showing, so it is hidden "
            "rather than cover other apps without it; press the hotkey again\n", settings_.key_check_seconds);
    }
    carry_out(OverlayOp::key_check, act, now);
}

void Overlay::frame_ready(std::uint64_t tick, double now) {
    if (!veiled()) return;
    // Never a frame from before the show: one drawn before a sleep may hold what a lock has since covered.
    const bool fresh = tick == kUnknownTick ? tick_ > veiled_at_tick_ : tick >= veiled_at_tick_;
    if (!fresh) return;
    port_.set_look(motion_.revealed(now));
    port_.noticed(OverlayNotice::shown);
    give_keyboard(now);
    port_.stepped({OverlayOp::reveal, OverlayAct::none, false, false});
}

void Overlay::carry_out(OverlayOp op, OverlayAct act, double now, bool hand_off) {
    const bool by_hotkey = op == OverlayOp::hotkey;
    if (act == OverlayAct::show) show(by_hotkey, now);
    else if (act == OverlayAct::hide) hide(by_hotkey, hand_off, now);
    port_.stepped({op, act, by_hotkey, false});
}

void Overlay::show(bool hotkey, double now) {
    if (!visible()) port_.transition(settings_.foreground_priority);
    port_.remember_focus_owner();
    const ToggleShow step = motion_.show(hotkey, port_.on_screen(), now, settings_.timing);
    if (step == ToggleShow::reverse) {
        port_.pass_clicks(false);
        port_.set_look(motion_.look());
        port_.noticed(OverlayNotice::shown);
    } else {
        if (!port_.cover_screen())
            std::fputs("nexus: the overlay could not be given the whole screen, so it keeps the size it has\n", stderr);
        if (step == ToggleShow::veil) {
            veiled_at_tick_ = tick_;
            port_.set_look(motion_.look());
            port_.order_in();
            return;
        }
    }
    give_keyboard(now);
}

void Overlay::hide(bool hotkey, bool hand_off, double now) {
    if (visible()) {
        port_.transition(settings_.foreground_priority);
        port_.noticed(OverlayNotice::hidden);
    }
    port_.yield_focus();
    key_check_at_.reset();
    // Read before the hide, which takes the keyboard from the window.
    const bool had_keyboard = active();
    if (motion_.hide(hotkey, port_.on_screen(), now, settings_.timing)) {
        port_.pass_clicks(true);
    } else {
        port_.order_out();
        port_.pass_clicks(false);
        port_.set_look({0, 1});
    }
    port_.return_focus(overlay_returns_focus(had_keyboard, hand_off));
}

void Overlay::give_keyboard(double now) {
    port_.take_keyboard();
    key_check_at_ = now + settings_.key_check_seconds;
}

}  // namespace nexus::core::window
