// A seeded walk over the real session menu (drop_menu.h, session_menu.h), for models/AppSessionMenuTrace.tla. Carried from
// v1.0.80 tests/model/session_menu_walk.cpp, whose host is the code's own here (DropMenu).
//
//   app_window_session_menu_walk <seed> <steps> <out.tla> [--faulty-<name>]
//
// The layout is fixed: the selected tab at 100..200 x 0..40, another at 210..310 x 0..40, and the menu under the selected
// one, three rows. Each step is a press, a move, a lift, a key, Command-Up or Command-Down, a Command tab key, Command let
// go, a window binding on the open menu, a card over the window or the sessions gone, or a cancel. After each, the walk
// takes the notices the window gets (DropMenu::untold), and keeps what they say. Not walked: a tab key while a press holds
// the menu. The settings come from the seed, so seeds 1 to 4 walk every pair:
// the rows wrap on an odd seed, the menu follows the tab keys when seed / 2 is even. Pure: no clock.
//
// The negative checks, whose traces TLC must reject: sideways keeps the menu on a sideways move before the press is
// decided; click leaves no menu after a click on the tab; command shows the row Command-Up/Down lights at once; follow
// ends the following on a tab with no menu; pass lets every window binding through the open menu; told loses a notice.
#include "drop_menu.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;
using Phase = SessionMenuGesture::Phase;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        std::uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    unsigned below(unsigned n) { return static_cast<unsigned>(next() % n); }
};

const MenuBox kActive{100, 0, 200, 40};
const MenuBox kOther{210, 0, 310, 40};
constexpr unsigned kRows = 3;
constexpr float kThreshold = 12;

struct Spot {
    const char* name;
    float x, y;
};

std::string phase_name(Phase p) {
    switch (p) {
    case Phase::Held: return "held";
    case Phase::Open: return "open";
    case Phase::TabMove: return "tabmove";
    case Phase::Closed: return "closed";
    }
    return "closed";
}

std::string row_name(std::optional<std::size_t> row) { return row ? "r" + std::to_string(*row + 1) : "none"; }

const char* truth(bool b) { return b ? "TRUE" : "FALSE"; }

const char* const kTabs[] = {"a1", "t", "a2"};
bool is_ai(std::size_t tab) { return tab != 1; }
std::size_t slot(std::size_t tab) { return tab == 0 ? 0 : 1; }

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const char* fault = argc > 4 && std::strncmp(argv[4], "--faulty-", 9) == 0 ? argv[4] + 9 : "";
    const auto faulty = [&](const char* name) { return std::strcmp(fault, name) == 0; };
    if (*fault != '\0' && !faulty("sideways") && !faulty("click") && !faulty("command") && !faulty("follow") &&
        !faulty("pass") && !faulty("told")) {
        std::fprintf(stderr, "session_menu_walk: no fault %s\n", fault);
        return 2;
    }
    std::ofstream out(argv[3]);
    if (!out) return 2;

    Rng rng{seed};
    const DropMenuLayout layout = layout_drop_menu(kActive, kRows, 120, 17, 1000, DropMenuStyle{});
    const auto mid = [&](std::size_t i) { return (layout.rows[i].top + layout.rows[i].bottom) / 2; };
    const Spot spots[] = {{"active", 150, 20}, {"other", 260, 20}, {"r1", 150, mid(0)},
                          {"r2", 150, mid(1)}, {"r3", 150, mid(2)}, {"off", 600, 600}};
    const bool wraps = seed % 2 == 1, follows = (seed / 2) % 2 == 0;
    DropMenu menu;
    menu.set_wrap(wraps);
    menu.set_threshold(kThreshold, 1);

    // The window: an AI's tab, a terminal's and an AI's; the selected one, where the menu first opened (home), and each
    // AI's shown row. It shows the row picked and offers the selected tab's menu.
    std::size_t active = rng.below(2) != 0 ? 2 : 0, home = active;
    std::size_t shown[2] = {rng.below(kRows), rng.below(kRows)};
    const auto offer = [&] {
        DropMenuOffer now;
        now.tab = kTabs[active];
        if (is_ai(active)) {
            now.rows = {"r1", "r2", "r3"};
            now.shown = shown[slot(active)];
        }
        (void)menu.offered(std::move(now));
    };
    offer();
    bool pre_shows = false, pre_open = false;
    const auto phase = [&] { return menu.gesture().phase(); };
    // After a pointer's or a key's event: the window's part (models/AppSessionMenu.tla Follow).
    const auto follow = [&](const DropMenuStep& s, bool escape) -> std::optional<std::size_t> {
        std::optional<std::size_t> chosen;
        if (s.picked) chosen = static_cast<std::size_t>((*s.picked)[1] - '1');
        if (chosen) shown[slot(active)] = *chosen;
        const std::size_t was = active;
        if (escape && pre_open) active = home;
        if (!pre_shows) home = was;
        offer();
        return chosen;
    };
    std::string action = "none", told = "none";
    int written = 0;
    const auto record = [&](const std::string& op, const std::string& at, const std::string& way, const std::string& key,
                            std::optional<std::size_t> chosen) {
        const auto& g = menu.gesture();
        switch (menu.untold()) {
        case DropMenu::Notice::Opened: told = menu.tab(); break;
        case DropMenu::Notice::Closed:
            if (!faulty("told")) told = "none";
            break;
        case DropMenu::Notice::None: break;
        }
        out << ",\n[op |-> \"" << op << "\", at |-> \"" << at << "\", way |-> \"" << way << "\", key |-> \"" << key
            << "\", phase |-> \"" << phase_name(g.phase()) << "\", hovered |-> \"" << row_name(g.hovered())
            << "\", chosen |-> \"" << row_name(chosen) << "\", decided |-> " << truth(g.decided()) << ", keyed |-> "
            << truth(g.keyed()) << ", shown |-> [a1 |-> \"" << row_name(shown[0]) << "\", a2 |-> \"" << row_name(shown[1])
            << "\"], ai |-> \"" << kTabs[active] << "\", home |-> \"" << kTabs[home] << "\", menuAI |-> \""
            << (menu.tab().empty() ? std::string("none") : menu.tab()) << "\", follow |-> " << truth(g.following())
            << ", action |-> \"" << action << "\", told |-> \"" << told << "\"]";
        action = "none";
        ++written;
    };
    out << "---- MODULE AppSessionMenuTraceData ----\nTraceWrapRows == " << truth(wraps) << "\nTraceFollows == "
        << truth(follows) << "\nTrace == <<\n"
        << "[op |-> \"init\", at |-> \"off\", way |-> \"down\", key |-> \"esc\", phase |-> \"closed\", "
           "hovered |-> \"none\", chosen |-> \"none\", decided |-> FALSE, keyed |-> FALSE, shown |-> [a1 |-> \""
        << row_name(shown[0]) << "\", a2 |-> \"" << row_name(shown[1]) << "\"], ai |-> \"" << kTabs[active]
        << "\", home |-> \"" << kTabs[home]
        << "\", menuAI |-> \"none\", follow |-> FALSE, action |-> \"none\", told |-> \"none\"]";
    while (written < steps) {
        const unsigned kind = rng.below(20);
        const Spot& spot = spots[rng.below(6)];
        pre_shows = menu.open();
        pre_open = phase() == Phase::Open;
        if (kind < 3) {
            const auto s = menu.press(spot.x, spot.y, kActive.contains(spot.x, spot.y), layout);
            record("press", spot.name, "down", "esc", follow(s, false));
        } else if (kind < 6) {
            // To a spot; to the far right of a row; or to the side of the press, at its height. The way is worked out
            // here from the distance, as the model has it, apart from the code's own test.
            float x = spot.x, y = spot.y;
            const float ox = menu.gesture().origin_x(), oy = menu.gesture().origin_y();
            const unsigned where = rng.below(4);
            if (where == 0) {
                x = ox + (rng.below(2) != 0 ? 1.0f : -1.0f) * (kThreshold + static_cast<float>(rng.below(60)) + 1);
                y = oy + static_cast<float>(rng.below(5));
            } else if (where == 1) {
                const auto& row = layout.rows[rng.below(kRows)];
                x = row.right - 5;
                y = (row.top + row.bottom) / 2;
            }
            const float dx = std::fabs(x - ox), dy = std::fabs(y - oy);
            const std::string way = dx > kThreshold && dx > dy ? "sideways" : dy > kThreshold && dy >= dx ? "down" : "still";
            const bool stays = faulty("sideways") && way == "sideways" && phase() == Phase::Held && !menu.gesture().decided();
            const auto s = stays ? menu.move(ox, oy, layout) : menu.move(x, y, layout);
            (void)follow(s, false);
            std::string at = "off";
            if (kActive.contains(x, y)) at = "active";
            else if (kOther.contains(x, y)) at = "other";
            else if (const auto row = layout.row_at(x, y)) at = row_name(row);
            record("move", at, way, "esc", std::nullopt);
        } else if (kind < 9) {
            const bool click = phase() == Phase::Held && !menu.gesture().decided() && !layout.row_at(spot.x, spot.y);
            const auto s = menu.lift(spot.x, spot.y, layout);
            if (faulty("click") && click) (void)menu.dismiss();
            record("lift", spot.name, "down", "esc", follow(s, false));
        } else if (kind < 11) {
            static const char* const kNames[] = {"up", "down", "enter", "esc", "other"};
            static const DropMenu::Key kKeys[] = {DropMenu::Key::Up, DropMenu::Key::Down, DropMenu::Key::Enter,
                                                  DropMenu::Key::Escape, DropMenu::Key::Other};
            const unsigned k = rng.below(5);
            const auto s = menu.key(kKeys[k]);
            record("key", "off", "down", kNames[k], follow(s, kKeys[k] == DropMenu::Key::Escape));
        } else if (kind < 13) {
            const bool down = rng.below(2) != 0;
            const bool was_closed = phase() == Phase::Closed;
            (void)menu.command(down);
            if (faulty("command") && pre_open && menu.gesture().hovered()) shown[slot(active)] = *menu.gesture().hovered();
            if (was_closed && menu.open()) home = active;
            offer();
            record("cmd", "off", "down", down ? "down" : "up", std::nullopt);
        } else if (kind < 15) {
            // Command-Left or Right (the tab beside, round the ends) or Command-1/2/3 (any tab). A press held on the menu,
            // or a tab's move, takes no tab key here.
            if (phase() == Phase::Held || phase() == Phase::TabMove) continue;
            const unsigned which = rng.below(3);
            const std::size_t to = which == 0 ? (active + 2) % 3 : which == 1 ? (active + 1) % 3 : rng.below(3);
            if (follows) menu.tab_key();
            if (to != active) active = home = to;
            offer();
            if (faulty("follow") && !is_ai(to)) menu.command_released();
            record("tab", kTabs[to], "down", which == 0 ? "tableft" : which == 1 ? "tabright" : "tabto", std::nullopt);
        } else if (kind < 16) {
            if (rng.below(3) == 0) {
                menu.command_released();
                record("release", "off", "down", "esc", std::nullopt);
                continue;
            }
            // Another tab selected by a click while no menu shows: its press passes the menu by.
            if (pre_shows || phase() == Phase::TabMove) continue;
            (void)menu.press(600, 600, false, layout);
            active = home = rng.below(3);
            offer();
            record("select", "off", "down", "esc", std::nullopt);
        } else if (kind < 18) {
            // A window binding on the open menu: the listed ones close it and run on the selected AI's tab (new_session
            // shows a new session there); hide_mode stands for every other.
            if (!pre_open) continue;
            static const char* const kActions[] = {"new_session", "archive_session", "help", "hide_mode"};
            action = kActions[rng.below(4)];
            const auto s = menu.pass(action != "hide_mode" || faulty("pass"));
            if (s.closed && action == "new_session") shown[slot(active)] = rng.below(kRows);
            offer();
            record("pass", "off", "down", "esc", std::nullopt);
        } else if (kind < 19) {
            if (!pre_shows) continue;
            DropMenuOffer now;
            now.tab = kTabs[active];
            now.blocked = rng.below(2) == 0;
            if (now.blocked) now.rows = {"r1", "r2", "r3"};
            (void)menu.offered(std::move(now));
            record("gone", "off", "down", "esc", std::nullopt);
            offer();
        } else {
            const auto s = menu.cancel();
            record("cancel", "off", "down", "esc", follow(s, false));
        }
    }
    out << "\n>>\n====\n";
    std::printf("records %d\n", written);
    return out ? 0 : 1;
}
