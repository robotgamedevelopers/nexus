// A window and an OS for the overlay's walk and unit test: the keyboard is one, and is the overlay's, the app's from
// before the show, or another's. No window is opened and no time passes.
#pragma once

#include <functional>
#include <vector>

#include "window/overlay.h"

namespace overlay_fake {

namespace win = nexus::core::window;

struct Port final : win::OverlayPort {
    enum class Keyboard { overlay, prior, other };

    bool on = false;                 // on the screen
    bool clicks_pass = false;
    double alpha = 0, scale = 1;
    Keyboard keyboard = Keyboard::prior;
    bool yielded = false;
    int covers = 0, transitions = 0;
    bool strand = false, linger = false;  // planted faults: no keyboard given back; an order-out that leaves the window
    std::function<bool()> grant = [] { return true; };     // the OS's answer to a request for the keyboard
    std::function<bool()> recover = [] { return false; };  // the OS's answer to focus protection
    std::function<void(const win::OverlayStep&)> on_step;

    bool on_screen() const noexcept override { return on; }
    bool has_keyboard() const noexcept override { return keyboard == Keyboard::overlay; }
    bool cover_screen() override { ++covers; return true; }
    void set_look(win::ToggleLook l) override { alpha = l.alpha; scale = l.scale; }
    void order_in() override { on = true; }
    void order_out() override {
        if (linger) return;
        on = false;
        if (has_keyboard()) keyboard = Keyboard::other;
    }
    void pass_clicks(bool pass) override { clicks_pass = pass; }
    void take_keyboard() override {
        if (grant()) keyboard = Keyboard::overlay;
        yielded = false;
    }
    void remember_focus_owner() override {}
    void return_focus(bool give_back) override {
        if (give_back && !strand) keyboard = Keyboard::prior;
        else if (has_keyboard()) keyboard = Keyboard::other;
    }
    void protect_focus(bool enabled, bool keyed) override {
        if (!has_keyboard() && win::overlay_may_restore_focus(enabled, on, keyed, yielded) && recover())
            keyboard = Keyboard::overlay;
    }
    void yield_focus() override { yielded = true; }
    void transition(bool) override { ++transitions; }
    std::vector<win::OverlayNotice> notices;
    void noticed(win::OverlayNotice n) override { notices.push_back(n); }
    void stepped(const win::OverlayStep& s) override { if (on_step) on_step(s); }
};

}  // namespace overlay_fake
