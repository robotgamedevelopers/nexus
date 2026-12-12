// The menu of an AI's live sessions that drops from its tab on a pointer (docs/accounts.md, "Sessions"). Pure logic: the
// one gesture that opens it and picks from it; its place under the tab's highlight is the account menu's layout
// (account_menu.h). No Prax, no clock, no window: the view draws what this lays out, and the frame host feeds it the
// pointer and the keys (view.cpp routeSessionMenu). models/SessionMenu.tla is the gesture's model;
// tests/model/session_menu_walk.cpp binds this code to it by its traces.
//
// A click on the AI's tab when that tab is already selected opens the menu directly under the tab's highlight (Glenn,
// 2026-12-04: "it should be the click when the tab is already selected"); a press on a tab that is not selected, or
// the second press of a double-click, only selects. The menu lists that AI's live sessions, newest first, and stays
// open after the click: a click on a row, or the arrows and Enter, picks a session; Escape, a click anywhere off the
// rows, or a click on the tab again closes it and changes nothing. A press may also slide down onto a row and lift
// there to pick it. A movement from the press that is mostly sideways, past the tab-move threshold, closes the menu and
// becomes the tab's move, as a drag of a tab always was; the first movement past the threshold decides, and once it
// went down onto the menu the press is the menu's until the lift. Nothing here changes how the tab is drawn.
//
// Command-Up and Command-Down open the same menu from the keyboard with the light already one step from the shown
// session (Down the next, Up the previous), and move the light one row a press, wrapping at the ends; the shown session
// keeps its mark and does not change while the light moves (Glenn, 2026-12-05: "when I go cmd-up or cmd-down, let's add
// wrapping around, and always go +1 or -1 from the current session. This way if i have two sessions, I save a
// keypress, just go up (or down), then enter and it switches always see"; "The tick stays on the current session."). Enter shows the lit session and
// closes the menu; Escape closes it and leaves everything as it was (Glenn, 2026-12-04: "OK cmd-up/down should show the
// menu under the AI, and select it there, so i know which session i'm using", "i then press enter to select", "or esc
// to abort", "i want the up/down to wrap around, not clamp on sessions"). Plain Up and Down move the light too. An open
// menu is modal for keys, however it opened: no other key reaches anything until Enter or Escape. A menu the keys
// opened keeps its light when the pointer moves off the rows.
//
// Command-Left and Command-Right, and Command-1/2/3..., select a tab as they always do, across every tab group; with the
// menu open, the menu follows the selection: on an AI's tab it opens under it, its shown session lit; on any other tab no
// menu shows; nothing of the menu left behind is applied. This lasts for as long as Command is held after a step from an
// open menu, so AI, terminal, AI opens the menu again on the second AI (Glenn, 2026-12-04: "holding cmd, if you go
// left/right, and you already have an ai session menu open, for each AI tab you select, open its session menu too when
// selected. close when not selected. stick with standard cmd-left/right behavior (all tab groups)"; asked whether it
// lasts while Command is held, "correct."; "when i go cmd-1/2/3, if i have had a session menu up, and have not let go of
// cmd, and the tab selected is an AI, open its session menu. thx"). Plain Left and Right are no keys of the menu ("skip the left/right without
// cmd"): an open menu takes them and does nothing, as any other key.
//
// On a touch screen the double-tap account menu (account_menu.h AccountMenuGesture) stays, with the touch forms of
// Command-H, Command-M and Command-E; this menu is the pointer's.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "account_menu.h"

namespace nexus {

// The session menu is laid out as the account menu is: under the tab's highlight, one row per session.
using SessionMenuLayout = AccountMenuLayout;

inline SessionMenuLayout layoutSessionMenu(const MenuBox& highlight, std::size_t count, float widest, float em,
                                           float windowWidth, const AccountMenuStyle& style) {
    return layoutAccountMenu(highlight, count, widest, em, windowWidth, style);
}

// The one gesture of the menu: closed; held, while the press that opened it (or a press on one of its rows) is down,
// the row under the finger lit; open, after a click on the tab left it standing, the row under the pointer or the
// arrows' row lit; or the press became the tab's move. Each input says what the host does with the event.
class SessionMenuGesture {
public:
    enum class Phase : std::uint8_t { Closed, Held, Open, TabMove };
    // Other: any key but the menu's own (a letter, Tab, a chord), which an open menu takes and does nothing with.
    enum class Key : std::uint8_t { Up, Down, Enter, Escape, Other };

    struct Step {
        bool consumed = false;          // the event is the menu's: nothing under it sees it
        bool opened = false;            // the menu opened with this event
        bool closed = false;            // the menu closed with this event
        bool startTabMove = false;      // the strip is to get the press at the origin and this movement, as a drag
        std::optional<std::size_t> chosen;  // the row picked: show that session
        bool operator==(const Step&) const = default;
    };

    explicit SessionMenuGesture(float threshold = 12) : threshold_(threshold) {}

    Phase phase() const { return phase_; }
    // Whether the menu shows: held or open.
    bool open() const { return phase_ == Phase::Held || phase_ == Phase::Open; }
    std::optional<std::size_t> hovered() const { return hovered_; }
    // Whether Command-Up or Command-Down opened the open menu (its light stays when the pointer leaves the rows).
    bool keyed() const { return keyed_; }
    float originX() const { return ox_; }
    float originY() const { return oy_; }
    void setThreshold(float t, float bias = 1) { threshold_ = t; bias_ = bias; }
    // Whether Up and Down (and Command-Up/Down) wrap at the ends of the rows: ui_flags session_menu_wrap_sessions, read
    // each frame, shipped true (Glenn, 2026-12-05: "let's add wrapping around"; before, 2026-12-04, false: "maybe it
    // should not wrap. yes.").
    void setWrap(bool wrap) { wrap_ = wrap; }

    // A press. `onActiveAnchor`: one click (not the second of a double-click) on the selected AI's tab, and that AI has
    // sessions to show; only that press opens the menu. While the menu is open, a press on a row is held for the lift
    // that picks it; any other press closes it and is the menu's alone. A press while held (a second finger) closes it.
    Step down(float x, float y, bool onActiveAnchor, const SessionMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::Open) {
            if (const auto row = layout.rowAt(x, y)) {
                phase_ = Phase::Held;
                keyed_ = false;
                decided_ = true;            // a press in the menu is the menu's: it never moves the tab
                hovered_ = row;
                ox_ = x;
                oy_ = y;
                s.consumed = true;
                return s;
            }
            return close(s);
        }
        if (phase_ == Phase::Held) return close(s);
        decided_ = false;
        phase_ = Phase::Closed;
        if (!onActiveAnchor) return s;
        phase_ = Phase::Held;
        ox_ = x;
        oy_ = y;
        hovered_.reset();
        s.opened = s.consumed = true;
        return s;
    }

    // The pointer moved. Held and not yet decided: mostly sideways past the threshold, the menu closes and the press
    // becomes the tab's move; mostly down past it, the press is the menu's from then on (decided). Held or open, the row
    // under the pointer is lit.
    Step move(float x, float y, const SessionMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::Open) {
            const auto row = layout.rowAt(x, y);
            if (row || !keyed_) hovered_ = row;     // a menu the keys opened keeps its light off the rows
            s.consumed = layout.menu.contains(x, y);
            return s;
        }
        if (phase_ != Phase::Held) return s;
        const float dx = std::fabs(x - ox_), dy = std::fabs(y - oy_);
        if (!decided_ && dx > threshold_ && dx > dy * bias_) {
            phase_ = Phase::TabMove;
            hovered_.reset();
            s.closed = true;
            s.startTabMove = true;
            return s;
        }
        // The first movement outside the dead zone settles the intent. Ties belong to the menu.
        if (dx > threshold_ || dy > threshold_) decided_ = true;
        hovered_ = layout.rowAt(x, y);
        s.consumed = true;
        return s;
    }

    // Whether the first movement past the threshold went down onto the menu: the press is the menu's until the lift.
    bool decided() const { return decided_; }

    // The finger lifted. Held: on a row, that row is picked and the menu closes; off the rows, a click that never went
    // down onto the menu leaves it open, and a press that did closes it with nothing picked.
    Step up(float x, float y, const SessionMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::TabMove) {
            phase_ = Phase::Closed;
            return s;
        }
        if (phase_ != Phase::Held) return s;
        s.consumed = true;
        if (const auto row = layout.rowAt(x, y)) {
            s.chosen = row;
            return close(s);
        }
        if (decided_) return close(s);
        phase_ = Phase::Open;
        hovered_.reset();
        return s;
    }

    // A key while the menu is open (never while held): Up and Down light the row above or below, stopping at the ends
    // unless setWrap (Down from none lit lights the top, Up the bottom); Enter picks the lit row, if any, and closes; Escape closes with
    // nothing picked; any other key is taken and does nothing (the menu is modal for keys).
    Step key(Key k, std::size_t count) {
        Step s;
        if (phase_ != Phase::Open) return s;
        s.consumed = true;
        switch (k) {
            case Key::Up:
            case Key::Down:
                hovered_ = wrap(k == Key::Down, count);
                return s;
            case Key::Enter:
                s.chosen = hovered_;
                return close(s);
            case Key::Escape:
                return close(s);
            case Key::Other:
                return s;
        }
        return s;
    }

    // Command-Up (`down` false) or Command-Down. Closed, with `count` rows: the menu opens, keyed, the row one step from
    // the shown one lit (Up the row above, Down the row below, wrapping or stopping at the ends as the arrows do), and
    // nothing is picked. Open: the light moves one row, as Up and Down do. Held,
    // or a tab's move: nothing.
    Step command(bool down, std::size_t count, std::optional<std::size_t> shown) {
        Step s;
        if (phase_ == Phase::Open) {
            hovered_ = wrap(down, count);
            s.consumed = true;
            return s;
        }
        if (phase_ != Phase::Closed || count == 0) return s;
        phase_ = Phase::Open;
        keyed_ = true;
        decided_ = false;
        // The light starts one step from the shown session, the way the press points (Glenn, 2026-12-05: "always go +1
        // or -1 from the current session"), so with two sessions Command-Down (or Up) and Enter switches; the shown
        // session keeps its mark. One row: that row. None shown: the top going down, the bottom going up.
        hovered_ = shown && *shown < count ? shown : std::nullopt;
        hovered_ = wrap(down, count);
        s.opened = s.consumed = true;
        return s;
    }

    // A Command tab key (Command-Left/Right, Command-1/2/3...) selected a tab, as it always does (`moved`; false when the
    // selection stays: at an end, or the tab already selected). `follows` (ui_flags session_menu_follows_tab_step): with
    // the menu open, or following since such a key found it open, the menu follows the selection: on an AI's tab
    // (`toAI`) with `count` rows it opens, keyed, the shown row lit (the top one if none is shown); on any other tab it is
    // closed; following lasts until Command is let go (unfollow). Not following, a menu that shows closes. Nothing is
    // picked. When the selection stays, nothing changes.
    Step tabStep(bool follows, bool moved, bool toAI, std::size_t count, std::optional<std::size_t> shown) {
        Step s;
        // A press held on the menu or a tab's move is the pointer's: the key changes nothing of it here (the view
        // closes a held menu whose tab went).
        if (phase_ == Phase::Held || phase_ == Phase::TabMove) return s;
        const bool on = follows && (phase_ == Phase::Open || following_);
        following_ = on;
        if (!moved) {
            s.consumed = phase_ == Phase::Open;
            return s;
        }
        const bool was = phase_ == Phase::Open;
        phase_ = Phase::Closed;
        hovered_.reset();
        decided_ = false;
        keyed_ = false;
        if (on && toAI && count) {
            phase_ = Phase::Open;
            keyed_ = true;
            hovered_ = shown && *shown < count ? *shown : 0;
            s.opened = !was;
        } else {
            s.closed = was;
        }
        return s;
    }

    // Whether a Command tab key carries the menu along (tabStep): since such a key found the menu open, for as long as
    // Command stays held.
    bool following() const { return following_; }
    // Command pressed or let go: the menu follows no more until a tab key finds it open again.
    void unfollow() { following_ = false; }

    // A window binding pressed on the open menu. `listed` (the window answer's session_menu_passes): the menu closes and
    // the key is not consumed, so the binding runs as it does with the menu shut (Glenn, 2026-12-04: "even while I have
    // the menu open for the AI session menu, cmd-N should work"). Unlisted: the menu takes it and does nothing, as any
    // other key. Only an open menu takes keys.
    Step pass(bool listed) {
        Step s;
        if (phase_ != Phase::Open) return s;
        if (!listed) {
            s.consumed = true;
            return s;
        }
        s = close(s);
        s.consumed = false;
        return s;
    }

    // The system took the pointer: a held menu closes with no choice. An open one stays, as the pointer left it.
    Step cancel() {
        Step s;
        if (phase_ == Phase::Held) return close(s);
        if (phase_ == Phase::TabMove) phase_ = Phase::Closed;
        return s;
    }

    // The menu goes with nothing picked (the tab went, another key, a modal): no event of its own.
    void dismiss() {
        phase_ = Phase::Closed;
        hovered_.reset();
        decided_ = false;
        keyed_ = false;
    }

private:
    // The row an arrow lights from the lit one: the next down or up, stopping at the ends unless wrap_ (setWrap); from
    // none, the top going down and the bottom going up.
    std::optional<std::size_t> wrap(bool down, std::size_t count) const {
        if (count == 0) return hovered_;
        if (!hovered_ || *hovered_ >= count) return down ? 0 : count - 1;
        if (!wrap_) return down ? std::min(*hovered_ + 1, count - 1) : (*hovered_ ? *hovered_ - 1 : 0);
        return down ? (*hovered_ + 1) % count : (*hovered_ + count - 1) % count;
    }

    Step close(Step s) {
        phase_ = Phase::Closed;
        hovered_.reset();
        decided_ = false;
        keyed_ = false;
        s.closed = s.consumed = true;
        return s;
    }

    Phase phase_ = Phase::Closed;
    float ox_ = 0, oy_ = 0;
    float threshold_;
    float bias_ = 1;
    bool decided_ = false;
    bool keyed_ = false;
    bool wrap_ = false;
    bool following_ = false;
    std::optional<std::size_t> hovered_;
};

}  // namespace nexus
