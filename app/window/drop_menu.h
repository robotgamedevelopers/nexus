// The session menu's host: whose menu shows, the rows it opened with, and when it goes. Carried from v1.0.80 src/view.cpp
// (sessionDropMenu's own closing, commandSessionMenu, followSessionMenu, routeSessionMenu), with the gesture
// (session_menu.h) inside it. The element that draws it (app/window_prax/elements/drop_menu.cpp) gives it each event and
// each new tree of the game's, and does what it answers.
//
// The game offers the selected tab's menu at all times; the menu shows only while the gesture has it open, with the rows
// it opened with, however the offer changes under it. v1's homeTab, the tab Escape goes back to, is not kept: v1 sets it
// to every tab the menu is carried to, so it is always the tab the menu is under.
#pragma once

#include "session_menu.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::window {

// The menu of the selected tab, as the game's last tree has it. A tab with no menu offers no rows.
struct DropMenuOffer {
    std::string tab;
    std::vector<std::string> rows;       // their ids
    std::optional<std::size_t> shown;    // the one the tab shows
    bool blocked = false;                // a card is over the window: no menu opens, and an open one goes
};

// What an event did.
struct DropMenuStep {
    bool consumed = false;
    bool opened = false;
    bool lit = false;                    // the light moved
    bool closed = false;
    bool start_tab_move = false;
    std::optional<std::string> picked;   // the id of the row picked
};

class DropMenu {
public:
    using Key = SessionMenuGesture::Key;

    const SessionMenuGesture& gesture() const noexcept { return gesture_; }
    bool open() const { return gesture_.open(); }
    const std::string& tab() const noexcept { return tab_; }
    // The rows it opened with; empty while it does not show.
    const std::vector<std::string>& rows() const noexcept { return rows_; }

    // What the window has still to be told: that a menu opened (or is under another tab now), or that it closed. Each is
    // answered once.
    enum class Notice : std::uint8_t { None, Opened, Closed };
    Notice untold() {
        if (open() && told_ != tab_) {
            told_ = tab_;
            return Notice::Opened;
        }
        if (!open() && !told_.empty()) {
            told_.clear();
            return Notice::Closed;
        }
        return Notice::None;
    }
    // Whether the window has one open under the offered tab, as each new tree says. It has one though none is: what it was
    // told was lost, and it is told again. It had this one, and has it no more: it was closed there, by hand while the
    // painter's frames failed, so it closes here, with nothing to tell.
    void believed(bool has_one) {
        if (has_one && !open()) told_ = offer_.tab;
        if (!has_one && believed_ && open() && tab_ == offer_.tab && told_ == tab_) {
            (void)dismiss();
            told_.clear();
        }
        believed_ = has_one;
    }

    void set_wrap(bool wrap) { gesture_.set_wrap(wrap); }
    void set_threshold(float px, float bias) { gesture_.set_threshold(px, bias); }

    // A new tree. The selected tab changed: a Command tab key pressed just before carries the menu to it (`follows`);
    // otherwise a menu that shows goes, as it does when a card came over it or its rows are gone.
    DropMenuStep offered(DropMenuOffer now) {
        const bool moved = now.tab != offer_.tab;
        offer_ = std::move(now);
        const bool was = open();
        if (std::exchange(tab_key_, moved ? false : tab_key_) && moved) {
            const bool can = !offer_.blocked;
            return after(gesture_.tab_step(true, true, can, can ? offer_.rows.size() : 0, offer_.shown), was);
        }
        if (was && (offer_.tab != tab_ || offer_.blocked || offer_.rows.empty())) return dismiss();
        return {};
    }

    // A press at (x, y); `on_anchor`: one click on the selected tab, whose menu a click opens.
    DropMenuStep press(float x, float y, bool on_anchor, const DropMenuLayout& layout) {
        tab_key_ = false;
        const bool was = open();
        return after(gesture_.down(x, y, on_anchor && offers(), layout), was);   // a press lights its row in silence
    }
    DropMenuStep move(float x, float y, const DropMenuLayout& layout) {
        const bool was = open();
        const auto lit = gesture_.hovered();
        return after(gesture_.move(x, y, layout), was, true, lit);
    }
    DropMenuStep lift(float x, float y, const DropMenuLayout& layout) {
        const bool was = open();
        return after(gesture_.up(x, y, layout), was);
    }
    DropMenuStep cancel() {
        const bool was = open();
        return after(gesture_.cancel(), was);
    }

    // One of the open menu's own keys, or any other key, which it takes.
    DropMenuStep key(Key k) {
        tab_key_ = false;
        const bool was = open();
        const auto lit = gesture_.hovered();
        return after(gesture_.key(k, rows_.size()), was, true, lit);
    }
    // Command-Up or Command-Down: opens the menu, or moves the light of an open one.
    DropMenuStep command(bool down) {
        tab_key_ = false;
        const bool was = open();
        if (!was && !offers()) return {};
        const auto lit = gesture_.hovered();
        return after(gesture_.command(down, was ? rows_.size() : offer_.rows.size(), offer_.shown), was, true, lit);
    }
    // A window binding on the open menu; `listed`: one that closes it and runs.
    DropMenuStep pass(bool listed) {
        tab_key_ = false;
        const bool was = open();
        return after(gesture_.pass(listed), was);
    }
    // Whether a Command tab key pressed now carries the menu along. Not one held by a press, which goes with its tab.
    bool carries() const {
        const auto phase = gesture_.phase();
        return phase == SessionMenuGesture::Phase::Open ||
               (phase == SessionMenuGesture::Phase::Closed && gesture_.following());
    }
    // A Command tab key, before the window selects its tab: the next offer of another tab carries the menu there.
    void tab_key() {
        if (!carries()) return;
        (void)gesture_.tab_step(true, false, false, 0, std::nullopt);
        tab_key_ = true;
    }
    // Command let go.
    void command_released() {
        gesture_.unfollow();
        tab_key_ = false;
    }
    // The menu goes with nothing picked.
    DropMenuStep dismiss() {
        DropMenuStep out;
        out.closed = open();
        gesture_.dismiss();
        forget();
        return out;
    }

private:
    bool offers() const { return !offer_.blocked && !offer_.rows.empty(); }

    void forget() {
        tab_.clear();
        rows_.clear();
    }

    // `lights`: an event whose moving of the light is told, from `lit`.
    DropMenuStep after(const SessionMenuGesture::Step& s, bool was, bool lights = false, std::optional<std::size_t> lit = {}) {
        DropMenuStep out;
        out.consumed = s.consumed;
        out.start_tab_move = s.start_tab_move;
        if (s.chosen && *s.chosen < rows_.size()) out.picked = rows_[*s.chosen];
        const bool now = open();
        out.closed = was && !now;
        if (now && (!was || tab_ != offer_.tab)) {
            out.opened = true;
            tab_ = offer_.tab;
            rows_ = offer_.rows;
        } else if (now) {
            out.lit = lights && gesture_.hovered() != lit;
        } else {
            forget();
        }
        return out;
    }

    SessionMenuGesture gesture_;
    DropMenuOffer offer_;
    std::string tab_;                    // the tab the menu dropped from, while it shows
    std::vector<std::string> rows_;
    bool tab_key_ = false;
    bool believed_ = false;              // what the last tree said
    std::string told_;                   // the tab the window was last told a menu is open under
};

}  // namespace nexus::app::window
