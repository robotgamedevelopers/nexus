// The menu of an AI's live sessions that drops from its tab, and the rows of the /account, /select and /logout dialogs
// (docs/accounts.md, "Switching accounts"). Pure logic: the dialogs' rows from the server's roster, the menu's place under
// the tab's highlight, and the one gesture that opens it and chooses from it. No Prax, no clock, no window: the view
// draws what this lays out, and the frame host feeds it the pointer and the keys (view.cpp routeSessionMenu).
// models/SessionMenu.tla is the gesture's model; tests/model/session_menu_walk.cpp binds this code to it by its traces.
//
// A click on the AI's tab when that tab is already selected opens the menu directly under the tab's highlight (Glenn,
// 2026-12-04: "it should be the click when the tab is already selected"); a press on a tab that is not selected, or
// the second press of a double-click, only selects. The menu lists that AI's live sessions, newest first, and stays
// open after the click: a click on a row, or the arrows and Enter, picks a session; Escape, a click anywhere off the
// rows, or a click on the tab again closes it and changes nothing. A press may also slide down onto a row and lift
// there to pick it. A movement from the press that is mostly sideways, past the tab-move threshold, closes the menu and
// becomes the tab's move, as a drag of a tab always was; the first movement past the threshold decides, and once it
// went down onto the menu the press is the menu's until the lift. Nothing here changes how the tab is drawn.

#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "sync/sessions.h"

namespace nexus {

// The text of the menu's and the /account dialog's last row, which opens the /select card.
inline constexpr std::string_view kSignInAnotherRow = "Log in to a new account\xE2\x80\xA6";

// One row: an account the AI can switch to at once (signed in), or the row that signs in another.
struct AccountMenuRow {
    std::string account;    // the account's name on the server; empty for the sign-in row
    std::string text;       // its email, else its label, else its name; the sign-in row's text
    bool current = false;   // the account the AI's session is on now
    bool signIn = false;    // the "Log in to a new account…" row
    bool operator==(const AccountMenuRow&) const = default;
};

// The name a person knows an account by: its email, else its label, else its name.
inline std::string accountShownAs(const sync::AccountChoice& a) {
    if (!a.email.empty()) return a.email;
    return a.label.empty() ? a.name : a.label;
}

// Whether a roster entry is an account a person can pick: not the automatic mode, not a command.
inline bool pickable(const sync::AccountChoice& a) {
    return !a.name.empty() && a.name != sync::kAutoAccountTarget && a.name.front() != '+';
}

// The menu's and the /account dialog's rows: the AI's signed-in accounts in the server's order, the current one marked,
// then the row that signs in another account (/select). An account that needs signing in is not here: /select lists it.
inline std::vector<AccountMenuRow> accountMenuRows(const sync::ServerAI& roster, const std::string& current) {
    std::vector<AccountMenuRow> rows;
    for (const auto& a : roster.accounts) {
        if (!pickable(a) || a.needsSignIn) continue;
        rows.push_back({a.name, accountShownAs(a), a.name == current, false});
    }
    rows.push_back({{}, std::string(kSignInAnotherRow), false, true});
    return rows;
}

// The /select card shows every linked account in server order, signed in or not, the current one marked: picking one
// switches to it, signing in to it first when it is signed out (Glenn, 2026-12-02: one command, not /login and /select).
inline std::vector<AccountMenuRow> accountLoginRows(const sync::ServerAI& roster, const std::string& current = {}) {
    std::vector<AccountMenuRow> rows;
    for (const auto& a : roster.accounts) {
        if (pickable(a)) rows.push_back({a.name, accountShownAs(a), !current.empty() && a.name == current, false});
    }
    return rows;
}

// The account a person typed after /select: a row whose shown text (its email, else its label, else
// its name) is `typed` in any case, or whose name on the server is `typed`. None unless exactly one account matches.
inline std::optional<std::string> accountNamed(const std::vector<AccountMenuRow>& rows, std::string_view typed) {
    const auto lower = [](std::string_view s) {
        std::string out(s);
        for (auto& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
        return out;
    };
    const auto want = lower(typed);
    std::optional<std::string> found;
    for (const auto& row : rows) {
        if (row.account.empty() || (lower(row.text) != want && row.account != typed)) continue;
        if (found && *found != row.account) return std::nullopt;
        found = row.account;
    }
    return found;
}

// The one line when `typed` names none of `rows`: "No account x here. Accounts: a, b, c" (Glenn, 2026-12-01: no noise).
inline std::string noSuchAccount(const std::vector<AccountMenuRow>& rows, std::string_view typed) {
    std::string known;
    for (const auto& row : rows)
        if (!row.account.empty()) known += (known.empty() ? "" : ", ") + row.text;
    return "No account " + std::string(typed) + " here. " + (known.empty() ? "This AI has no accounts." : "Accounts: " + known);
}

// A rectangle in the window's viewport, in points (layout px).
struct MenuBox {
    float left = 0, top = 0, right = 0, bottom = 0;
    float width() const { return right - left; }
    float height() const { return bottom - top; }
    bool contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
    bool overlaps(const MenuBox& o) const { return left < o.right && o.left < right && top < o.bottom && o.top < bottom; }
    bool operator==(const MenuBox&) const = default;
};

// The menu's look and measures, from the client policy's account_menu (policy/rules/config.json, docs/policy.md).
struct AccountMenuStyle {
    float rowHeight = 44;           // points: a finger's row; never less than kMinRowHeight
    float gap = 4;                  // points between the bottom of the tab's highlight and the menu's top
    float paddingX = 14;            // points either side of a row's text
    float radius = 10;              // the menu's corners
    float maxWidthEm = 22;          // the widest the menu grows, in the tab label's em
    float tabMoveThreshold = 12;    // points sideways from the press past which the press is the tab's move
    float dialogTextEm = 16;        // the widest a row's text is in the /account and /select dialogs, in their text's em
    unsigned fill = 0x2a2a2a, ink = 0xffffff, hoverFill = 0x86c5ff, markInk = 0x86c5ff;
    float hoverOpacity = 0.5f;
    std::string mark = "\xE2\x9C\x93";   // shown before the current account
    bool operator==(const AccountMenuStyle&) const = default;
};

// Apple's smallest comfortable target (Human Interface Guidelines): no row is shorter, whatever the policy says.
inline constexpr float kMinRowHeight = 44;

// The menu laid out under a tab's highlight.
struct SessionMenuLayout {
    MenuBox menu;
    std::vector<MenuBox> rows;
    float textMax = 0;      // the widest a row's text may be before it is cut with "…"
    std::optional<std::size_t> rowAt(float x, float y) const {
        if (!menu.contains(x, y)) return std::nullopt;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (rows[i].contains(x, y)) return i;
        }
        return std::nullopt;
    }
};

// The menu under `highlight` (the selected tab's highlight shape): its top just below the highlight by the style's gap,
// its left edge on the highlight's left edge, one row per row of `count`, each style.rowHeight (at least 44) tall. Its
// width is the widest row's text (`widest`, in points, the mark's column included) with the padding, at least the
// highlight's, at most `em` x maxWidthEm and never past the window's right edge less the same gap; a row's text wider
// than that is cut (ellipsize).
inline SessionMenuLayout layoutSessionMenu(const MenuBox& highlight, std::size_t count, float widest, float em,
                                           float windowWidth, const AccountMenuStyle& style) {
    SessionMenuLayout out;
    const float rowHeight = std::max(style.rowHeight, kMinRowHeight);
    const float top = highlight.bottom + std::max(style.gap, 0.0f);
    const float left = highlight.left;
    float width = std::max(widest + 2 * style.paddingX, highlight.width());
    width = std::min(width, std::max(em * style.maxWidthEm, highlight.width()));
    width = std::max(std::min(width, windowWidth - left - std::max(style.gap, 0.0f)), 0.0f);
    out.menu = {left, top, left + width, top + rowHeight * float(count)};
    for (std::size_t i = 0; i < count; ++i) {
        const float y = top + rowHeight * float(i);
        out.rows.push_back({left, y, left + width, y + rowHeight});
    }
    out.textMax = std::max(width - 2 * style.paddingX, 0.0f);
    return out;
}

// `text` cut to fit `room` points as `measure` measures it, ending in the chosen marker when cut. A cut falls between
// whole UTF-8 characters.
inline std::string ellipsize(const std::string& text, float room, const std::function<float(std::string_view)>& measure,
                             std::string_view marker = "…") {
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

// The one gesture of the menu: closed; held, while the press that opened it (or a press on one of its rows) is down,
// the row under the finger lit; open, after a click on the tab left it standing, the row under the pointer or the
// arrows' row lit; or the press became the tab's move. Each input says what the host does with the event.
class SessionMenuGesture {
public:
    enum class Phase : std::uint8_t { Closed, Held, Open, TabMove };
    enum class Key : std::uint8_t { Up, Down, Enter, Escape };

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
    float originX() const { return ox_; }
    float originY() const { return oy_; }
    void setThreshold(float t) { threshold_ = t; }

    // A press. `onActiveAnchor`: one click (not the second of a double-click) on the selected AI's tab, and that AI has
    // sessions to show; only that press opens the menu. While the menu is open, a press on a row is held for the lift
    // that picks it; any other press closes it and is the menu's alone. A press while held (a second finger) closes it.
    Step down(float x, float y, bool onActiveAnchor, const SessionMenuLayout& layout) {
        Step s;
        if (phase_ == Phase::Open) {
            if (const auto row = layout.rowAt(x, y)) {
                phase_ = Phase::Held;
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
            hovered_ = layout.rowAt(x, y);
            s.consumed = layout.menu.contains(x, y);
            return s;
        }
        if (phase_ != Phase::Held) return s;
        const float dx = std::fabs(x - ox_), dy = std::fabs(y - oy_);
        if (!decided_ && dx > threshold_ && dx > dy) {
            phase_ = Phase::TabMove;
            hovered_.reset();
            s.closed = true;
            s.startTabMove = true;
            return s;
        }
        if (dy > threshold_ && dy >= dx) decided_ = true;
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

    // A key while the menu is open (never while held): Up and Down light the row above or below, the top one when none
    // is lit, and stop at the ends; Enter picks the lit row, if any, and closes; Escape closes.
    Step key(Key k, std::size_t count) {
        Step s;
        if (phase_ != Phase::Open) return s;
        s.consumed = true;
        switch (k) {
            case Key::Up:
                if (count) hovered_ = !hovered_ ? 0 : (*hovered_ > 0 ? *hovered_ - 1 : 0);
                return s;
            case Key::Down:
                if (count) hovered_ = !hovered_ ? 0 : std::min(*hovered_ + 1, count - 1);
                return s;
            case Key::Enter:
                s.chosen = hovered_;
                return close(s);
            case Key::Escape:
                return close(s);
        }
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
    }

private:
    Step close(Step s) {
        phase_ = Phase::Closed;
        hovered_.reset();
        decided_ = false;
        s.closed = s.consumed = true;
        return s;
    }

    Phase phase_ = Phase::Closed;
    float ox_ = 0, oy_ = 0;
    float threshold_;
    bool decided_ = false;
    std::optional<std::size_t> hovered_;
};

} // namespace nexus
