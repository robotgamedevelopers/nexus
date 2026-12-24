// The menus that drop from the header (docs/ui-spec/07-cards-menus-bars-b.md, 7.15 and 7.16): where a menu and its rows
// lie, and the one gesture that opens the session menu and picks from it. Carried from v1.0.80 src/account_menu.h
// (MenuBox, the layout, ellipsize, tabDragIntent) and src/session_menu.h (SessionMenuGesture), their arithmetic kept.
// Pure: no clock, no window, no Prax. Every measure and choice is the game's (scripts/views/window_menus.star); the
// defaults here are v1.0.80's, for one it leaves out.
//
// models/AppSessionMenu.tla is the gesture's model; drop_menu.h is its host, and tests/session_menu_walk.cpp binds both to
// it by their traces.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::window {

// A rectangle in the window, logical px.
struct MenuBox {
    float left = 0, top = 0, right = 0, bottom = 0;
    float width() const { return right - left; }
    float height() const { return bottom - top; }
    bool contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
};

struct DropMenuStyle {
    float row_height = 44;          // never less than kMinRowHeight
    float gap = 4;                  // between the bottom of the tab's highlight and the menu's top
    float padding_x = 14;           // either side of a row's text
    float max_width_em = 22;        // the widest the menu grows, in the tab label's em
};

// The smallest row a finger finds: no row is shorter, whatever the settings say.
inline constexpr float kMinRowHeight = 44;

struct DropMenuLayout {
    MenuBox menu;
    std::vector<MenuBox> rows;
    float text_max = 0;             // the widest a row's text may be before it is cut
    std::optional<std::size_t> row_at(float x, float y) const {
        if (!menu.contains(x, y)) return std::nullopt;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].contains(x, y)) return i;
        }
        return std::nullopt;
    }
};

// The menu under `highlight` (the active tab's highlight): its top just below by the style's gap, its left edge on the
// highlight's, `count` rows. As wide as the widest row (`widest`, the mark's and the light's columns included) with the
// padding, at least the highlight's width, at most `em` x max_width_em, and never past the window's right edge less the
// gap (v1.0.80 src/account_menu.h layoutAccountMenu).
inline DropMenuLayout layout_drop_menu(const MenuBox& highlight, std::size_t count, float widest, float em,
                                       float window_width, const DropMenuStyle& style) {
    DropMenuLayout out;
    const float row_height = std::max(style.row_height, kMinRowHeight);
    const float gap = std::max(style.gap, 0.0f);
    const float top = highlight.bottom + gap;
    const float left = highlight.left;
    float width = std::max(widest + 2 * style.padding_x, highlight.width());
    width = std::min(width, std::max(em * style.max_width_em, highlight.width()));
    width = std::max(std::min(width, window_width - left - gap), 0.0f);
    out.menu = {left, top, left + width, top + row_height * static_cast<float>(count)};
    for (std::size_t i = 0; i < count; ++i) {
        const float y = top + row_height * static_cast<float>(i);
        out.rows.push_back({left, y, left + width, y + row_height});
    }
    out.text_max = std::max(width - 2 * style.padding_x, 0.0f);
    return out;
}

// `text` cut to fit `room` px as `measure` measures it, ending in the marker when cut. A cut falls between whole UTF-8
// characters (v1.0.80 src/account_menu.h ellipsize).
template <typename Measure>
std::string ellipsize(const std::string& text, float room, const Measure& measure, std::string_view marker = "\xE2\x80\xA6") {
    if (measure(text) <= room) return text;
    if (measure(marker) > room) return {};
    std::vector<std::size_t> cuts;     // the byte offsets that start a character, past the first
    for (std::size_t i = 1; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) cuts.push_back(i);
    }
    cuts.push_back(text.size());
    std::size_t lo = 0, hi = cuts.size();     // the longest prefix that fits, by binary search over the cuts
    while (lo < hi) {
        const std::size_t mid = (lo + hi) / 2;
        std::string candidate = text.substr(0, cuts[mid]);
        candidate += marker;
        if (measure(candidate) <= room) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return std::string(marker);
    std::string out = text.substr(0, cuts[lo - 1]);
    out += marker;
    return out;
}

// A press on the tab is the menu's or the tab's move by its first movement outside the dead zone. Ties are the menu's.
enum class TabDragIntent : std::uint8_t { Pending, Menu, Move };
inline TabDragIntent tab_drag_intent(float dx, float dy, float threshold, float bias) {
    if (dx <= threshold && dy <= threshold) return TabDragIntent::Pending;
    return dx > threshold && dx > dy * bias ? TabDragIntent::Move : TabDragIntent::Menu;
}

// The session menu's one gesture: closed; held, while the press that opened it (or a press on one of its rows) is down,
// the row under the pointer lit; open, after a click on the tab left it standing, the row under the pointer or the
// arrows' row lit; or the press became the tab's move.
//
// A click on the AI's tab when that tab is already selected opens the menu, and it stays open after the click: a click
// on a row, or the arrows and Enter, pick; Escape, a click off the rows or on the tab again close it. A press may also
// slide down onto a row and lift there. A movement from the press mostly sideways, past the threshold, closes the menu
// and is the tab's move; the first movement past the threshold decides.
//
// Command-Up and Command-Down open it from the keyboard with the light one step from the shown session, and move the
// light a row a press. An open menu is modal for keys. A menu the keys opened keeps its light when the pointer leaves
// the rows. Command with a tab key, with the menu open, carries it to the tab it selects while Command stays held.
class SessionMenuGesture {
public:
    enum class Phase : std::uint8_t { Closed, Held, Open, TabMove };
    // Other: any key but the menu's own, which an open menu takes and does nothing with.
    enum class Key : std::uint8_t { Up, Down, Enter, Escape, Other };

    struct Step {
        bool consumed = false;              // the event is the menu's: nothing under it sees it
        bool opened = false;                // the menu opened with this event
        bool closed = false;                // the menu closed with this event
        bool start_tab_move = false;        // the strip is to get the press at the origin and this movement, as a drag
        std::optional<std::size_t> chosen;  // the row picked
    };

    Phase phase() const { return phase_; }
    // Whether the menu shows: held or open.
    bool open() const { return phase_ == Phase::Held || phase_ == Phase::Open; }
    std::optional<std::size_t> hovered() const { return hovered_; }
    bool keyed() const { return keyed_; }
    bool decided() const { return decided_; }
    bool following() const { return following_; }
    float origin_x() const { return ox_; }
    float origin_y() const { return oy_; }
    void set_threshold(float t, float bias) { threshold_ = t; bias_ = bias; }
    void set_wrap(bool wrap) { wrap_ = wrap; }

    // A press. `on_active_anchor`: one click on the selected AI's tab, with rows to show; only that press opens the
    // menu. While it is open, a press on a row is held for the lift that picks it; any other press closes it and is the
    // menu's alone. A press while held (a second finger) closes it.
    Step down(float x, float y, bool on_active_anchor, const DropMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::Open) {
            if (const auto row = layout.row_at(x, y)) {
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
        if (!on_active_anchor) return s;
        phase_ = Phase::Held;
        ox_ = x;
        oy_ = y;
        hovered_.reset();
        s.opened = s.consumed = true;
        return s;
    }

    Step move(float x, float y, const DropMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::Open) {
            const auto row = layout.row_at(x, y);
            if (row || !keyed_) hovered_ = row;     // a menu the keys opened keeps its light off the rows
            s.consumed = layout.menu.contains(x, y);
            return s;
        }
        if (phase_ != Phase::Held) return s;
        const auto intent = tab_drag_intent(std::fabs(x - ox_), std::fabs(y - oy_), threshold_, bias_);
        if (!decided_ && intent == TabDragIntent::Move) {
            phase_ = Phase::TabMove;
            hovered_.reset();
            s.closed = true;
            s.start_tab_move = true;
            return s;
        }
        if (intent == TabDragIntent::Menu) decided_ = true;
        hovered_ = layout.row_at(x, y);
        s.consumed = true;
        return s;
    }

    // The press lifted. Held: on a row, that row is picked and the menu closes; off the rows, a click that never went
    // down onto the menu leaves it open, and a press that did closes it with nothing picked.
    Step up(float x, float y, const DropMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::TabMove) {
            phase_ = Phase::Closed;
            return s;
        }
        if (phase_ != Phase::Held) return s;
        s.consumed = true;
        if (const auto row = layout.row_at(x, y)) {
            s.chosen = row;
            return close(s);
        }
        if (decided_) return close(s);
        phase_ = Phase::Open;
        hovered_.reset();
        return s;
    }

    // A key while the menu is open (never while held).
    Step key(Key k, std::size_t count) {
        Step s;
        if (phase_ != Phase::Open) return s;
        s.consumed = true;
        switch (k) {
        case Key::Up:
        case Key::Down: hovered_ = stepped(k == Key::Down, count); return s;
        case Key::Enter: s.chosen = hovered_; return close(s);
        case Key::Escape: return close(s);
        case Key::Other: return s;
        }
        return s;
    }

    // Command-Up (`down` false) or Command-Down. Closed, with `count` rows: the menu opens, keyed, the row one step from
    // the shown one lit; with none shown, the top going down and the bottom going up. Open: the light moves a row.
    Step command(bool down, std::size_t count, std::optional<std::size_t> shown) {
        Step s;
        if (phase_ == Phase::Open) {
            hovered_ = stepped(down, count);
            s.consumed = true;
            return s;
        }
        if (phase_ != Phase::Closed || count == 0) return s;
        phase_ = Phase::Open;
        keyed_ = true;
        decided_ = false;
        hovered_ = shown && *shown < count ? shown : std::nullopt;
        hovered_ = stepped(down, count);
        s.opened = s.consumed = true;
        return s;
    }

    // A Command tab key selected a tab, as it always does (`moved`; false when the selection stays). `follows`: with
    // the menu open, or following since such a key found it open, the menu follows the selection: on an AI's tab
    // (`to_ai`) with rows it opens, keyed, the shown row lit (the top one with none shown); on any other tab it is
    // closed. Not following, a menu that shows closes.
    Step tab_step(bool follows, bool moved, bool to_ai, std::size_t count, std::optional<std::size_t> shown) {
        Step s;
        if (phase_ == Phase::Held || phase_ == Phase::TabMove) return s;
        const bool on = follows && (phase_ == Phase::Open || following_);
        following_ = on;
        if (!moved) {
            s.consumed = phase_ == Phase::Open;
            return s;
        }
        const bool was = phase_ == Phase::Open;
        dismiss();
        if (on && to_ai && count) {
            phase_ = Phase::Open;
            keyed_ = true;
            hovered_ = shown && *shown < count ? *shown : 0;
            s.opened = !was;
        } else {
            s.closed = was;
        }
        return s;
    }

    // Command let go: the menu follows no more until a tab key finds it open again.
    void unfollow() { following_ = false; }

    // A window binding pressed on the open menu. `listed`: the menu closes and the key is not consumed, so the binding
    // runs as it does with the menu shut. Unlisted: the menu takes it and does nothing.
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

    // The system took the pointer: a held menu closes with no choice. An open one stays.
    Step cancel() {
        Step s;
        if (phase_ == Phase::Held) return close(s);
        if (phase_ == Phase::TabMove) phase_ = Phase::Closed;
        return s;
    }

    // The menu goes with nothing picked (its tab went, a card came over it): no event of its own.
    void dismiss() {
        phase_ = Phase::Closed;
        hovered_.reset();
        decided_ = false;
        keyed_ = false;
    }

private:
    std::optional<std::size_t> stepped(bool down, std::size_t count) const {
        if (count == 0) return hovered_;
        if (!hovered_ || *hovered_ >= count) return down ? 0 : count - 1;
        if (!wrap_) return down ? std::min(*hovered_ + 1, count - 1) : (*hovered_ != 0 ? *hovered_ - 1 : 0);
        return down ? (*hovered_ + 1) % count : (*hovered_ + count - 1) % count;
    }

    Step close(Step s) {
        dismiss();
        s.closed = s.consumed = true;
        return s;
    }

    Phase phase_ = Phase::Closed;
    float ox_ = 0, oy_ = 0;
    float threshold_ = 12;
    float bias_ = 1;
    bool decided_ = false;
    bool keyed_ = false;
    bool wrap_ = false;
    bool following_ = false;
    std::optional<std::size_t> hovered_;
};

}  // namespace nexus::app::window
