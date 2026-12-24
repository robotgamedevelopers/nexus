// The menus that drop from the header (drop_menu.h, session_menu.h, joined_shape.h), with v1.0.80's cases
// (tests/window/test_session_menu.cpp, test_account_menu.cpp): where the menu lies, how a label is cut, the one shape a tab
// and its menu make, and what the host does with a click, a slide, the keys, the tab keys and a card.
//
// Unit test: no clock, no window.
#include "drop_menu.h"
#include "joined_shape.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;
using Key = DropMenu::Key;

int failures = 0;

void check(bool passed, const char* what) {
    if (passed) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

const MenuBox kTab{100, 5, 180, 47};

DropMenuOffer offer(const std::string& tab, std::vector<std::string> rows, std::optional<std::size_t> shown) {
    DropMenuOffer o;
    o.tab = tab;
    o.rows = std::move(rows);
    o.shown = shown;
    return o;
}

DropMenuLayout under_tab(std::size_t rows) { return layout_drop_menu(kTab, rows, 120, 28, 1000, DropMenuStyle{}); }

void places() {
    auto l = under_tab(3);
    check(l.menu.left == 100 && l.menu.top == 51 && l.menu.right == 248 && l.menu.bottom == 51 + 3 * 44,
          "under the highlight by the gap, on its left edge, as wide as its widest row and the padding");
    check(l.rows.size() == 3 && l.rows[1].top == l.rows[0].bottom && l.text_max == 120, "one row a session");
    check(l.row_at(150, 52) == std::optional<std::size_t>(0) && !l.row_at(150, 50) && !l.row_at(248, 60), "rows end at the menu's edges");
    l = layout_drop_menu(kTab, 1, 10, 28, 1000, DropMenuStyle{});
    check(l.menu.width() == 80, "never narrower than the highlight");
    l = layout_drop_menu(kTab, 1, 5000, 28, 1000, DropMenuStyle{});
    check(l.menu.width() == 22 * 28, "never wider than max_width_em");
    l = layout_drop_menu(kTab, 1, 5000, 28, 420, DropMenuStyle{});
    check(l.menu.right == 416, "a narrow window holds it, less the gap");
    DropMenuStyle low;
    low.row_height = 10;
    check(layout_drop_menu(kTab, 2, 50, 28, 1000, low).rows[0].height() == kMinRowHeight, "a row is never under 44");
}

void cuts() {
    const auto measure = [](std::string_view t) {   // 10 px a character
        float n = 0;
        for (const char c : t) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80 ? 10.0f : 0.0f;
        return n;
    };
    check(ellipsize("abcdef", 60, measure) == "abcdef", "a label that fits is whole");
    check(ellipsize("abcdef", 59, measure) == "abcd\xE2\x80\xA6", "one that does not ends in the marker");
    check(ellipsize("\xC3\xA9\xC3\xA9\xC3\xA9", 20, measure) == "\xC3\xA9\xE2\x80\xA6", "cut between whole characters");
    check(ellipsize("abc", 10, measure) == "\xE2\x80\xA6" && ellipsize("abc", 9, measure).empty(), "down to nothing");
}

void joins() {
    const auto l = under_tab(2);
    JoinStyle style;
    const auto o = joined_outline(kTab, l.menu, style);
    check(o.left_join == 0 && o.top_left == 0, "on the tab's left edge the shape runs straight");
    check(o.right_join == 10 && o.top_right == 10, "on its right the menu stands out: a fillet and a corner");
    const auto poly = flatten(o);
    check(joined_contains(poly, {140, 49}), "the gap between them is filled");
    check(!joined_contains(poly, {100.5f, 5.5f}) && !joined_contains(poly, {247.5f, 51.5f}), "the corners are round");
    check(joined_contains(poly, {182, 50}) && !joined_contains(poly, {188, 44}), "the inner corner is a fillet");
    const auto near = joined_outline(kTab, {100, 51, 186, 95}, style);
    check(std::fabs(near.right_join + near.top_right - 6) < 0.01f, "a small step shares its width between the two");
}

void click_opens_and_picks() {
    DropMenu m;
    (void)m.offered(offer("a", {"6", "4", "1"}, 2));
    const auto l = under_tab(3);
    check(!m.press(300, 20, false, l).consumed && !m.open(), "a press elsewhere is not the menu's");
    auto s = m.press(140, 20, true, l);
    check(s.consumed && s.opened && m.open() && m.tab() == "a", "a click on the selected tab opens it on the press");
    s = m.lift(140, 20, l);
    check(s.consumed && m.open() && !m.gesture().hovered(), "and it stays, nothing lit");
    s = m.move(140, 60, l);
    check(s.lit && m.gesture().hovered() == std::optional<std::size_t>(0), "a row under the pointer is lit");
    check(!m.move(145, 60, l).lit, "once");
    (void)m.move(140, 110, l);
    s = m.press(140, 60, false, l);
    check(s.consumed && m.open() && !s.lit, "a press on a row holds it, and lights it in silence");
    s = m.lift(140, 60, l);
    check(s.picked == std::optional<std::string>("6") && s.closed && !m.open() && m.rows().empty(), "its lift picks it");
    (void)m.press(140, 20, true, l);
    (void)m.lift(140, 20, l);
    s = m.press(700, 500, false, l);
    check(s.consumed && s.closed && !s.picked, "a press off the menu closes it and is its alone");
}

void slides() {
    DropMenu m;
    const auto l = under_tab(2);
    (void)m.offered(offer("a", {"2", "1"}, 1));
    (void)m.press(140, 20, true, l);
    auto s = m.move(160, 22, l);
    check(s.closed && s.start_tab_move && !s.consumed, "mostly sideways, the press is the tab's move");
    (void)m.lift(160, 22, l);
    for (const float bias : {1.0f, 2.0f, 3.0f}) {
        m.set_threshold(12, bias);
        (void)m.press(140, 20, true, l);
        (void)m.move(160, 30, l);
        check(m.open() == (bias >= 2), "how much sideways is the setting's");
        (void)m.move(180, 20, l);
        check(m.open() == (bias >= 2), "and the first movement decides");
        (void)m.lift(180, 20, l);
    }
    m.set_threshold(12, 1);
    (void)m.press(140, 20, true, l);
    (void)m.move(140, 70, l);
    check(m.lift(140, 70, l).picked == std::optional<std::string>("2"), "a press slid down onto a row picks it");
    (void)m.press(140, 20, true, l);
    check(m.cancel().closed && !m.open(), "a held menu goes when the system takes the pointer");
}

void keys() {
    DropMenu m;
    const auto lit = [&] { return m.gesture().hovered(); };
    using Row = std::optional<std::size_t>;
    (void)m.offered(offer("a", {"3", "2", "1"}, 1));
    m.set_wrap(true);
    auto s = m.command(true);
    check(s.opened && lit() == Row(2), "Command-Down opens it with the light one below the shown");
    check(m.command(true).lit && lit() == Row(0), "and goes round the end");
    check(m.key(Key::Up).lit && lit() == Row(2), "Up goes round the other way");
    m.set_wrap(false);
    s = m.key(Key::Down);
    check(s.consumed && !s.lit && lit() == Row(2), "with no wrap it stops, and nothing moved");
    check(m.key(Key::Other).consumed && m.open() && lit() == Row(2), "any other key is taken and does nothing");
    (void)m.move(900, 700, under_tab(3));
    check(lit() == Row(2), "a menu the keys opened keeps its light");
    s = m.key(Key::Enter);
    check(s.picked == std::optional<std::string>("1") && s.closed, "Enter picks the lit row");
    (void)m.command(false);
    s = m.key(Key::Escape);
    check(s.closed && !s.picked, "Escape closes it with nothing picked");
    check(!m.key(Key::Down).consumed, "a closed menu takes no key");
    (void)m.offered(offer("a", {"1"}, 0));
    check(m.command(false).opened && lit() == Row(0), "one session opens it from the keys");
    check(!m.pass(false).closed && m.open(), "a binding not listed is taken");
    s = m.pass(true);
    check(s.closed && !s.consumed, "a listed one closes it and runs");
}

void opened_rows_stay() {
    DropMenu m;
    (void)m.offered(offer("a", {"2", "1"}, 1));
    (void)m.command(false);
    check(!m.offered(offer("a", {"3", "2", "1"}, 2)).closed && m.rows().size() == 2,
          "a session made while it shows does not move the rows under the light");
    check(m.key(Key::Enter).picked == std::optional<std::string>("2"), "the row picked is the one that was lit");
}

void tab_keys_carry() {
    DropMenu m;
    (void)m.offered(offer("a", {"2", "1"}, 1));
    m.tab_key();
    (void)m.offered(offer("b", {"9", "8"}, 1));
    check(!m.open(), "a tab key with no menu open opens none");
    (void)m.command(true);
    m.tab_key();
    auto s = m.offered(offer("a", {"2", "1"}, 1));
    check(s.opened && m.tab() == "a" && m.rows().front() == "2" && m.gesture().hovered() == std::optional<std::size_t>(1),
          "with one open it opens under the next tab, its shown session lit");
    m.tab_key();
    check(m.offered(offer("t", {}, std::nullopt)).closed && !m.open() && m.carries(), "none on a terminal, still carried");
    m.tab_key();
    check(m.offered(offer("b", {"9", "8"}, 0)).opened, "and again on the next AI");
    m.command_released();
    check(m.open() && !m.gesture().following(), "Command let go leaves the menu, and carries it no more");
    check(m.offered(offer("a", {"2", "1"}, 1)).closed, "a tab selected any other way closes it");
}

void a_card_closes_it() {
    DropMenu m;
    (void)m.offered(offer("a", {"2", "1"}, 1));
    (void)m.command(true);
    auto blocked = offer("a", {"2", "1"}, 1);
    blocked.blocked = true;
    check(m.offered(blocked).closed && !m.open(), "a card over the window closes it");
    check(!m.command(true).consumed && !m.press(140, 20, true, under_tab(2)).consumed, "and none opens under it");
    (void)m.offered(offer("a", {"2"}, 0));
    (void)m.command(true);
    check(m.offered(offer("a", {}, std::nullopt)).closed, "nor stays with its sessions gone");
}

// What the window is told: once each, and nothing for what it already knows.
void notices() {
    using Notice = DropMenu::Notice;
    DropMenu m;
    (void)m.offered(offer("a", {"2", "1"}, 1));
    check(m.untold() == Notice::None, "a closed menu is no news");
    (void)m.command(true);
    check(m.untold() == Notice::Opened && m.untold() == Notice::None, "opened, said once");
    m.tab_key();
    (void)m.offered(offer("b", {"9", "8"}, 0));
    check(m.untold() == Notice::Opened, "and again under another tab");
    (void)m.key(Key::Escape);
    check(m.untold() == Notice::Closed && m.untold() == Notice::None, "closed, said once");
    m.believed(true);
    check(m.untold() == Notice::Closed && m.untold() == Notice::None, "a window that believed one open is told once");
}

// The window closed it without the menu: by hand, while the painter's frames failed.
void closed_elsewhere() {
    using Notice = DropMenu::Notice;
    DropMenu m;
    (void)m.offered(offer("a", {"2", "1"}, 1));
    m.believed(false);
    (void)m.command(true);
    m.believed(false);
    check(m.open(), "a tree made before the window was told closes nothing");
    check(m.untold() == Notice::Opened, "it is told");
    m.believed(true);
    m.tab_key();
    (void)m.offered(offer("b", {"9", "8"}, 0));
    m.believed(false);
    check(m.open() && m.untold() == Notice::Opened, "carried to a tab the window has none under yet, it stays");
    m.believed(true);
    m.believed(false);
    check(!m.open() && m.untold() == Notice::None, "closed in the window, it closes, and says nothing");
    (void)m.command(true);
    check(m.open() && m.untold() == Notice::Opened, "the next one opens and is told");
}

// A menu held by a press goes with its tab, whatever key took the tab away.
void a_held_menu_is_not_carried() {
    DropMenu m;
    (void)m.offered(offer("c", {"4", "3"}, 1));
    (void)m.command(true);
    m.tab_key();
    (void)m.offered(offer("a", {"2", "1"}, 1));
    (void)m.key(Key::Escape);
    check(m.gesture().following(), "Command still held");
    (void)m.press(140, 20, true, under_tab(2));
    check(!m.carries(), "a held menu is not carried");
    m.tab_key();
    check(m.offered(offer("b", {"9", "8"}, 1)).closed && !m.open(), "it closes");
}

}  // namespace

int main() {
    places();
    cuts();
    joins();
    click_opens_and_picks();
    slides();
    keys();
    opened_rows_stay();
    tab_keys_carry();
    a_card_closes_it();
    notices();
    closed_elsewhere();
    a_held_menu_is_not_carried();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "drop menu: all checks passed\n";
    return 0;
}
