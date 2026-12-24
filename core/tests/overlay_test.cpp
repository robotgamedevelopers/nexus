// The overlay's rules, motion and carrying out (window/overlay_rules.h, window/toggle_motion.h, window/overlay.h):
// v1.0.80's cases (tests/model/overlay_test.cpp, tests/model/toggle_motion_test.cpp) on the class core runs. Logic
// only: a made-up window (overlay_fake.h), and time is an argument.
#include <cmath>

#include "check.h"
#include "overlay_fake.h"
#include "window/overlay_hotkey.h"

namespace {

namespace win = nexus::core::window;
using overlay_fake::Port;
using win::ToggleLook;
using win::TogglePhase;

struct World {
    Port port;
    win::Overlay overlay{port};
    double now = 10;
    std::uint64_t tick = 0;

    void frame(double seconds = 0.016, bool draw = true) {
        now += seconds;
        overlay.begin_tick(++tick);
        overlay.frame(now);
        if (draw) overlay.frame_ready(tick, now);
    }
    void settle() { for (int i = 0; i < 20; ++i) frame(); }
    // Up, whole and with the keyboard.
    void up() {
        overlay.begin_tick(++tick);
        overlay.hotkey(now);
        settle();
        CHECK(overlay.visible() && overlay.active() && port.alpha == 1 && port.scale == 1);
    }
    bool gone() const { return !port.on && !overlay.visible() && !overlay.active(); }
};

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

void a_press_shows_then_hides_and_gives_the_keyboard_back() {
    World w;
    w.up();
    CHECK(w.port.covers == 1);
    w.overlay.hotkey(w.now);
    // The fade is still on the screen, but the keyboard is the app's from before already, and clicks reach it.
    CHECK(w.port.on && !w.overlay.visible() && w.port.clicks_pass);
    CHECK(w.port.keyboard == Port::Keyboard::prior);
    w.settle();
    CHECK(w.gone() && !w.port.clicks_pass);
    w.up();
}

void nothing_is_seen_before_our_own_frame() {
    World w;
    w.overlay.begin_tick(++w.tick);
    w.overlay.hotkey(w.now);
    CHECK(w.port.on && w.port.alpha == 0 && w.port.keyboard == Port::Keyboard::prior);
    // The frame drawn before the press does not reveal it, however long it is.
    w.overlay.frame_ready(w.tick - 1, w.now);
    for (int i = 0; i < 100; ++i) w.frame(0.016, false);
    CHECK(w.overlay.veiled() && w.port.alpha == 0);
    w.overlay.frame_ready(w.tick, w.now);
    CHECK(!w.overlay.veiled() && w.port.alpha > 0 && w.port.alpha < 1 && w.overlay.active());
    // A frame that names no tick counts from the next tick on; the rescue view's counts at once.
    World u;
    u.overlay.begin_tick(++u.tick);
    u.overlay.hotkey(u.now);
    u.overlay.frame_ready(win::Overlay::kUnknownTick, u.now);
    CHECK(u.overlay.veiled());
    u.overlay.begin_tick(++u.tick);
    u.overlay.frame_ready(win::Overlay::kUnknownTick, u.now);
    CHECK(!u.overlay.veiled());
    World r;
    r.overlay.begin_tick(++r.tick);
    r.overlay.hotkey(r.now);
    r.overlay.frame_ready(win::Overlay::kAnyTick, r.now);
    CHECK(!r.overlay.veiled());
}

void a_press_while_waiting_cancels_the_show() {
    World w;
    w.overlay.hotkey(w.now);
    w.overlay.hotkey(w.now + 0.01);
    CHECK(w.gone() && w.port.keyboard == Port::Keyboard::prior);
    w.settle();
    CHECK(w.gone());
}

void a_press_shows_an_overlay_without_the_keyboard() {
    World w;
    w.up();
    // The press comes before the frame that would hide it.
    w.port.keyboard = Port::Keyboard::other;
    w.overlay.hotkey(w.now);
    CHECK(w.overlay.visible() && w.overlay.active() && w.port.alpha == 1);
}

void losing_the_keyboard_hides_it_and_leaves_it_where_it_went() {
    World w;
    w.up();
    w.port.keyboard = Port::Keyboard::other;
    w.frame();
    // At once: only the hotkey fades.
    CHECK(w.gone() && w.port.keyboard == Port::Keyboard::other);
}

void focus_protection_recovers_what_the_person_did_not_give_away() {
    World w;
    w.port.recover = [] { return true; };
    w.up();
    w.port.keyboard = Port::Keyboard::other;
    w.frame();
    CHECK(w.overlay.visible() && w.overlay.active());
    win::OverlaySettings off = w.overlay.settings();
    off.protect_focus = false;
    w.overlay.configure(off);
    w.port.keyboard = Port::Keyboard::other;
    w.frame();
    CHECK(w.gone());
    CHECK(!win::overlay_may_restore_focus(true, true, true, true) && !win::overlay_may_restore_focus(true, false, true, false) &&
          !win::overlay_may_restore_focus(true, true, false, false) && win::overlay_may_restore_focus(true, true, true, false));
}

void escape_hides_at_once_and_gives_the_keyboard_back() {
    World w;
    w.up();
    w.overlay.dismiss(w.now);
    CHECK(w.gone() && w.port.keyboard == Port::Keyboard::prior);
    w.up();
    w.overlay.dismiss(w.now, true);
    CHECK(w.gone() && w.port.keyboard == Port::Keyboard::other);
    w.overlay.dismiss(w.now);
    CHECK(w.gone());
}

void the_app_switcher_hides_and_gives_nothing_back() {
    World w;
    w.up();
    w.overlay.note_switched_away();
    w.frame();
    CHECK(w.gone() && w.port.keyboard == Port::Keyboard::other);
    // Noted once: the next show stays.
    w.up();
    CHECK(win::app_switcher_held(true, true) && !win::app_switcher_held(true, false) && !win::app_switcher_held(false, true));
}

void a_refused_show_is_hidden_after_the_check() {
    World w;
    w.port.grant = [] { return false; };
    w.overlay.begin_tick(++w.tick);
    w.overlay.hotkey(w.now);
    w.frame();
    const double shown = w.now;
    while (w.now - shown < 0.48) {
        CHECK(w.overlay.visible());
        w.frame();
    }
    w.frame();
    w.frame();
    CHECK(w.gone() && w.port.keyboard == Port::Keyboard::prior);
}

// Another copy of nexus has the hotkey: this one shows itself, gets no keyboard, and must not hide for good.
void with_no_hotkey_a_refused_show_stays() {
    World w;
    w.overlay.set_hotkey(false);
    w.port.grant = [] { return false; };
    w.overlay.begin_tick(++w.tick);
    w.overlay.present(w.now);
    for (int i = 0; i < 100; ++i) w.frame();
    CHECK(w.overlay.visible() && !w.overlay.active() && !w.overlay.key_check_pending() && w.port.alpha == 1);
    // A click gives it the keyboard, and it is an overlay like any other from there.
    w.port.keyboard = Port::Keyboard::overlay;
    w.frame();
    CHECK(w.overlay.visible() && w.overlay.keyed());
    w.overlay.dismiss(w.now);
    CHECK(w.gone());
}

void only_the_hotkey_moves() {
    World w;
    w.overlay.begin_tick(++w.tick);
    w.overlay.present(w.now);
    w.frame();
    CHECK(w.overlay.active() && w.port.alpha == 1 && w.port.scale == 1);
    const int covers = w.port.covers;
    w.overlay.present(w.now);  // up already: nothing
    CHECK(w.port.covers == covers);
}

void a_press_during_the_fade_brings_it_back_unbroken() {
    World w;
    w.up();
    w.overlay.hotkey(w.now);
    w.frame(0.03);
    const double alpha = w.port.alpha, scale = w.port.scale;
    CHECK(alpha > 0 && alpha < 1);
    w.overlay.hotkey(w.now);
    CHECK(near(w.port.alpha, alpha) && near(w.port.scale, scale) && !w.port.clicks_pass && w.overlay.active());
    w.frame(0.016);
    CHECK(w.port.alpha > alpha);
    w.settle();
    CHECK(w.port.alpha == 1 && w.port.on);
}

// What the application is told, and so what is heard: once as nexus's frame shows, once at the press that hides, and a
// fade turned back is a show again (v1.0.80 src/main.cpp carryOut and trace play the two cues there).
void it_tells_of_each_show_and_hide_once() {
    using Notice = win::OverlayNotice;
    using Notices = std::vector<Notice>;
    World w;
    w.overlay.begin_tick(++w.tick);
    w.overlay.hotkey(w.now);
    CHECK(w.port.notices.empty());  // not seen yet
    w.settle();
    CHECK((w.port.notices == Notices{Notice::shown}));
    w.overlay.hotkey(w.now);
    CHECK((w.port.notices == Notices{Notice::shown, Notice::hidden}));
    w.frame(0.03);
    w.overlay.hotkey(w.now);
    w.settle();
    CHECK((w.port.notices == Notices{Notice::shown, Notice::hidden, Notice::shown}));
    w.port.notices.clear();
    w.port.keyboard = Port::Keyboard::other;
    w.overlay.hotkey(w.now);  // shown already: it only takes the keyboard
    CHECK(w.port.notices.empty());
    w.overlay.dismiss(w.now);
    w.overlay.dismiss(w.now);
    w.settle();
    CHECK((w.port.notices == Notices{Notice::hidden}));
}

void the_motion_is_v1s() {
    const win::ToggleTiming t;
    CHECK(win::toggle_ease(0) == 0 && win::toggle_ease(1) == 1 && near(win::toggle_ease(0.5), 0.875));
    CHECK((win::toggle_show_look(t, 0) == ToggleLook{0, 0.98}) && (win::toggle_show_look(t, 0.12) == ToggleLook{1, 1}));
    CHECK((win::toggle_hide_look(t, 0) == ToggleLook{1, 1}) && (win::toggle_hide_look(t, 0.12) == ToggleLook{0, 0.98}));
    CHECK(near(win::toggle_show_look(t, 0.06).alpha, 0.875) && near(win::toggle_show_look(t, 0.06).scale, 0.98 + 0.02 * 0.875));
    // The show runs from the press, by at most one frame at 60 Hz.
    win::ToggleMotion late;
    CHECK(late.show(true, false, 5, t) == win::ToggleShow::veil);
    CHECK(near(late.revealed(9).alpha, win::toggle_ease(win::ToggleMotion::kLead / 0.12)));
    // Off: at once.
    const win::ToggleTiming off{0, 0, 0.98};
    win::ToggleMotion m;
    CHECK(m.show(true, false, 0, off) == win::ToggleShow::veil);
    CHECK((m.revealed(0) == ToggleLook{1, 1}) && m.phase() == TogglePhase::still);
    CHECK(!m.hide(true, true, 1, off));
}

void a_launcher_opening_is_told_once() {
    const std::vector<std::string> listed{"com.blacktree.Quicksilver"};
    CHECK(win::launcher_listed(listed, "COM.blacktree.quicksilver") && !win::launcher_listed(listed, "") &&
          !win::launcher_listed(listed, "com.blacktree"));
    win::LauncherWatch watch;
    watch.keyed({{1, "com.blacktree.Quicksilver", 3}}, listed);
    CHECK(!watch.key_lost({{1, "com.blacktree.Quicksilver", 3}}, listed));  // a shelf that was up already
    CHECK(!watch.key_lost({{2, "com.blacktree.Quicksilver", 25}}, listed)); // its status item
    CHECK(!watch.key_lost({{3, "com.apple.Safari", 0}}, listed));
    CHECK(watch.key_lost({{4, "com.blacktree.Quicksilver", 101}}, listed));
    CHECK(!watch.key_lost({{4, "com.blacktree.Quicksilver", 101}}, listed));
}

void a_held_key_presses_once() {
    win::OverlayHotkeyPress press;
    CHECK(!press.update(false) && press.update(true) && !press.update(true) && !press.update(false) && press.update(true));
}

}  // namespace

int main() {
    a_press_shows_then_hides_and_gives_the_keyboard_back();
    nothing_is_seen_before_our_own_frame();
    a_press_while_waiting_cancels_the_show();
    a_press_shows_an_overlay_without_the_keyboard();
    losing_the_keyboard_hides_it_and_leaves_it_where_it_went();
    focus_protection_recovers_what_the_person_did_not_give_away();
    escape_hides_at_once_and_gives_the_keyboard_back();
    the_app_switcher_hides_and_gives_nothing_back();
    a_refused_show_is_hidden_after_the_check();
    with_no_hotkey_a_refused_show_stays();
    only_the_hotkey_moves();
    a_press_during_the_fade_brings_it_back_unbroken();
    it_tells_of_each_show_and_hide_once();
    the_motion_is_v1s();
    a_launcher_opening_is_told_once();
    a_held_key_presses_once();
    return check::finish("overlay_test");
}
