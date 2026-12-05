// Drives the real nexus::SessionMenuGesture (src/session_menu.h) with a seeded random walk and writes the trace as a TLA+
// module (SessionMenuTraceData.tla) for models/SessionMenuTrace.tla, under which TLC checks that the trace is a
// behaviour of models/SessionMenu.tla.
//
//   session_menu_walk <seed> <steps> [--faulty-sideways | --faulty-click | --faulty-command |
//                     --faulty-follow | --faulty-pass] <out.tla>
//
// The layout is fixed, in points: the selected tab at 100..200 x 0..40, another tab at 210..310 x 0..40, and the menu
// laid out under the selected tab by layoutSessionMenu (three rows). Each step is a press, a move, a lift, a key (the
// arrows, Enter, Escape or any other), Command-Up or Command-Down, a Command tab key (Command-Left/Right, Command-1/2/3),
// Command let go, a window binding pressed on the open menu (listed in session_menu_passes or not), or a cancel; a
// pointer event is at one of the places (the selected tab, the other tab, a row, anywhere else), and a move is
// still (within the threshold from the press), down or sideways (past it, mostly that way). The settings (ui_flags
// session_menu_wrap_sessions and session_menu_follows_tab_step) are set from the seed, so seeds 1 to 4 walk every pair:
// the rows wrap on an odd seed, the menu follows the tab keys when seed / 2 is even. The walk is a pure function of its
// arguments (splitmix64), with no clock. The walk is the host too: it shows the row picked, as view.cpp
// routeSessionMenu's pick does, and passes the shown row to Command-Up/Down as the view does.
//
// The negative checks, whose traces TLC must reject: --faulty-sideways walks a gesture that keeps the menu on a sideways
// move before the press is decided (the tab never moves); --faulty-click one whose click on the tab never leaves the
// menu open (the press-and-hold menu it replaced); --faulty-command one whose host shows the row Command-Up/Down lights
// on the open menu at once (the step #941 made), instead of waiting for Enter; --faulty-follow one whose following ends
// when a Command tab key lands on a tab that is not an AI's (AI, terminal, AI would open no menu on the second AI);
// --faulty-pass one whose open menu lets every window binding through, not only the listed ones.

#include "session_menu.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace nexus;

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        std::uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    unsigned below(unsigned n) { return unsigned(next() % n); }
};

const MenuBox kActive{100, 0, 200, 40};
const MenuBox kOther{210, 0, 310, 40};
constexpr std::size_t kRows = 3;

struct Spot { const char* name; float x, y; };

std::string phaseName(SessionMenuGesture::Phase p) {
    switch (p) {
        case SessionMenuGesture::Phase::Held: return "held";
        case SessionMenuGesture::Phase::Open: return "open";
        case SessionMenuGesture::Phase::TabMove: return "tabmove";
        default: return "closed";
    }
}

std::string rowName(std::optional<std::size_t> row) {
    return row ? "r" + std::to_string(*row + 1) : "none";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: session_menu_walk <seed> <steps> [--faulty-sideways | --faulty-click | "
                             "--faulty-command | --faulty-follow | --faulty-pass] <out.tla>\n");
        return 2;
    }
    Rng rng{std::strtoull(argv[1], nullptr, 10)};
    const int steps = std::atoi(argv[2]);
    const bool faultySideways = argc > 4 && std::strcmp(argv[3], "--faulty-sideways") == 0;
    const bool faultyClick = argc > 4 && std::strcmp(argv[3], "--faulty-click") == 0;
    const bool faultyCommand = argc > 4 && std::strcmp(argv[3], "--faulty-command") == 0;
    const bool faultyFollow = argc > 4 && std::strcmp(argv[3], "--faulty-follow") == 0;
    const bool faultyPass = argc > 4 && std::strcmp(argv[3], "--faulty-pass") == 0;
    std::ofstream out(argv[argc - 1]);
    if (!out) {
        std::fprintf(stderr, "session_menu_walk: cannot write %s\n", argv[argc - 1]);
        return 2;
    }
    AccountMenuStyle style;
    const SessionMenuLayout layout = layoutSessionMenu(kActive, kRows, 120, 17, 1000, style);
    const auto mid = [&](std::size_t i) { return (layout.rows[i].top + layout.rows[i].bottom) / 2; };
    const Spot spots[] = {
        {"active", 150, 20},
        {"other", 260, 20},
        {"r1", 150, mid(0)},
        {"r2", 150, mid(1)},
        {"r3", 150, mid(2)},
        {"off", 600, 600},
    };
    constexpr unsigned kSpots = sizeof(spots) / sizeof(spots[0]);
    SessionMenuGesture gesture(style.tabMoveThreshold);
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const bool wrapRows = seed % 2 == 1, follows = (seed / 2) % 2 == 0;
    gesture.setWrap(wrapRows);
    // The host: three tabs, an AI's, a terminal's and an AI's ("a1", "t", "a2"); the selected one, home (where the menu
    // first opened), the one the menu drops from, and each AI's shown row. It shows the row picked in the selected AI's
    // tab, goes home on Escape, and carries the menu along a Command tab key with tabStep, as view.cpp's
    // routeSessionMenu, followSessionMenu and pick do.
    const std::vector<bool> isAI{true, false, true};
    const auto aiName = [](std::size_t tab) { return std::string(tab == 0 ? "a1" : tab == 1 ? "t" : "a2"); };
    const auto slot = [](std::size_t tab) { return tab == 0 ? 0u : 1u; };
    std::size_t active = rng.below(2) ? 2 : 0, home = active;
    std::optional<std::size_t> menuTab;
    std::size_t shown[2] = {rng.below(kRows), rng.below(kRows)};
    bool preShows = false, preOpen = false;
    // Before each event: what the host's rules read.
    const auto before = [&] {
        preShows = gesture.open();
        preOpen = gesture.phase() == SessionMenuGesture::Phase::Open;
    };
    // After a pointer or key event: the host's part (models/SessionMenu.tla Follow).
    const auto follow = [&](std::optional<std::size_t> chosen, bool escape) {
        if (chosen) shown[slot(active)] = *chosen;
        const std::size_t was = active;
        if (escape && preOpen) active = home;
        if (!preShows) home = was;
        menuTab = gesture.open() ? (preShows ? menuTab : std::optional<std::size_t>(was)) : std::nullopt;
    };
    std::string action = "none";    // the window binding of a pass step
    const auto record = [&](const std::string& op, const std::string& at, const std::string& way, const std::string& key,
                            std::optional<std::size_t> chosen) {
        out << ",\n[op |-> \"" << op << "\", at |-> \"" << at << "\", way |-> \"" << way << "\", key |-> \"" << key
            << "\", phase |-> \"" << phaseName(gesture.phase()) << "\", hovered |-> \"" << rowName(gesture.hovered())
            << "\", chosen |-> \"" << rowName(chosen) << "\", decided |-> " << (gesture.decided() ? "TRUE" : "FALSE")
            << ", keyed |-> " << (gesture.keyed() ? "TRUE" : "FALSE") << ", shown |-> [a1 |-> \"" << rowName(shown[0])
            << "\", a2 |-> \"" << rowName(shown[1]) << "\"], ai |-> \"" << aiName(active) << "\", home |-> \""
            << aiName(home) << "\", menuAI |-> \"" << (menuTab ? aiName(*menuTab) : std::string("none"))
            << "\", follow |-> " << (gesture.following() ? "TRUE" : "FALSE") << ", action |-> \"" << action << "\"]";
        action = "none";
    };
    out << "---- MODULE SessionMenuTraceData ----\nTraceWrapRows == " << (wrapRows ? "TRUE" : "FALSE")
        << "\nTraceFollows == " << (follows ? "TRUE" : "FALSE") << "\nTrace == <<\n";
    out << "[op |-> \"init\", at |-> \"off\", way |-> \"down\", key |-> \"esc\", phase |-> \"closed\", "
           "hovered |-> \"none\", chosen |-> \"none\", decided |-> FALSE, keyed |-> FALSE, shown |-> [a1 |-> \""
        << rowName(shown[0]) << "\", a2 |-> \"" << rowName(shown[1]) << "\"], ai |-> \"" << aiName(active)
        << "\", home |-> \"" << aiName(home) << "\", menuAI |-> \"none\", follow |-> FALSE, action |-> \"none\"]";
    for (int i = 0; i < steps; ++i) {
        const unsigned kind = rng.below(19);
        const Spot& spot = spots[rng.below(kSpots)];
        before();
        if (kind < 3) {
            const auto step = gesture.down(spot.x, spot.y, isAI[active] && kActive.contains(spot.x, spot.y), layout);
            follow(step.chosen, false);
            record("press", spot.name, "down", "esc", step.chosen);
        } else if (kind < 6) {
            // Where to: a spot as it is (from the press on the tab, a row is down, the other tab sideways); the far right
            // of a row (across a wide row: diagonal, either way); or to the side of the press at its height. The way is
            // worked out here from the distance, as the model has it, apart from the code's own test.
            float x = spot.x, y = spot.y;
            const unsigned where = rng.below(4);
            if (where == 0) {
                x = gesture.originX() + (rng.below(2) ? 1.0f : -1.0f) * (style.tabMoveThreshold + float(rng.below(60)) + 1);
                y = gesture.originY() + float(rng.below(5));
            } else if (where == 1) {
                const auto& row = layout.rows[rng.below(kRows)];
                x = row.right - 5;
                y = (row.top + row.bottom) / 2;
            }
            const float dx = std::fabs(x - gesture.originX()), dy = std::fabs(y - gesture.originY());
            const float t = style.tabMoveThreshold;
            const std::string way = dx > t && dx > dy ? "sideways" : dy > t && dy >= dx ? "down" : "still";
            if (faultySideways && way == "sideways" && gesture.phase() == SessionMenuGesture::Phase::Held &&
                    !gesture.decided())
                gesture.move(gesture.originX(), gesture.originY(), layout);    // the menu stays
            else
                gesture.move(x, y, layout);
            follow(std::nullopt, false);
            // What the record says is where the pointer is, as the model abstracts it.
            std::string at = "off";
            if (kActive.contains(x, y)) at = "active";
            else if (kOther.contains(x, y)) at = "other";
            else if (const auto row = layout.rowAt(x, y)) at = rowName(row);
            record("move", at, way, "esc", std::nullopt);
        } else if (kind < 9) {
            const bool click = gesture.phase() == SessionMenuGesture::Phase::Held && !gesture.decided() &&
                !layout.rowAt(spot.x, spot.y);
            const auto step = gesture.up(spot.x, spot.y, layout);
            if (faultyClick && click) gesture.dismiss();      // the press-and-hold menu: a click leaves nothing open
            follow(step.chosen, false);
            record("lift", spot.name, "down", "esc", step.chosen);
        } else if (kind < 11) {
            static const char* const kKeys[] = {"up", "down", "enter", "esc", "other"};
            static const SessionMenuGesture::Key kCodes[] = {SessionMenuGesture::Key::Up, SessionMenuGesture::Key::Down,
                SessionMenuGesture::Key::Enter, SessionMenuGesture::Key::Escape, SessionMenuGesture::Key::Other};
            const unsigned k = rng.below(5);
            const auto step = gesture.key(kCodes[k], kRows);
            follow(step.chosen, kCodes[k] == SessionMenuGesture::Key::Escape);
            record("key", "off", "down", kKeys[k], step.chosen);
        } else if (kind < 13) {
            // Command-Up or Command-Down, given the selected AI's shown row, as the view gives it.
            const bool down = rng.below(2) != 0;
            const bool wasClosed = gesture.phase() == SessionMenuGesture::Phase::Closed;
            // On the terminal there are no rows: nothing opens.
            gesture.command(down, isAI[active] ? kRows : 0,
                            isAI[active] ? std::optional<std::size_t>(shown[slot(active)]) : std::nullopt);
            if (faultyCommand && preOpen && gesture.hovered()) shown[slot(active)] = *gesture.hovered();  // no Enter
            if (wasClosed && gesture.open()) home = active, menuTab = active;
            record("cmd", "off", "down", down ? "down" : "up", std::nullopt);
        } else if (kind < 15) {
            // A Command tab key: Command-Left/Right (the tab beside, stopping at the ends) or Command-1/2/3 (any tab).
            // The view's tabStep (followSessionMenu): the menu follows the selection when it was open or following. A
            // press held on the menu, or a tab's move, takes no tab key here.
            if (gesture.phase() == SessionMenuGesture::Phase::Held || gesture.phase() == SessionMenuGesture::Phase::TabMove)
                continue;
            const unsigned which = rng.below(3);
            const std::size_t to = which == 0 ? (active ? active - 1 : 0) : which == 1 ? std::min<std::size_t>(active + 1, 2)
                                                                                       : rng.below(3);
            const bool moved = to != active;
            gesture.tabStep(follows, moved, isAI[to], kRows,
                            isAI[to] ? std::optional<std::size_t>(shown[slot(to)]) : std::nullopt);
            if (faultyFollow && !isAI[to]) gesture.unfollow();
            if (moved) {
                active = to;
                home = to;
                menuTab = gesture.open() ? std::optional<std::size_t>(to) : std::nullopt;
            }
            record("tab", aiName(to), "down", which == 0 ? "tableft" : which == 1 ? "tabright" : "tabto", std::nullopt);
        } else if (kind < 16) {
            if (rng.below(3) == 0) {
                // Command pressed or let go: the menu follows no more.
                gesture.unfollow();
                record("release", "off", "down", "esc", std::nullopt);
                continue;
            }
            // Another tab selected by a click while no menu shows.
            if (preShows) continue;
            active = rng.below(3);
            home = active;
            record("select", "off", "down", "esc", std::nullopt);
        } else if (kind < 18) {
            // A window binding pressed on the open menu: the ones window.star _SESSION_MENU_PASSES lists close it and
            // run on the selected AI's tab (new_session shows a new session there); hide_mode stands for every other.
            if (!preOpen) continue;
            static const char* const kActions[] = {"new_session", "archive_session", "help", "hide_mode"};
            action = kActions[rng.below(4)];
            const bool listed = action != "hide_mode";
            const auto step = gesture.pass(listed || faultyPass);
            if (step.closed) {
                menuTab.reset();
                if (action == "new_session") shown[slot(active)] = rng.below(kRows);
            }
            record("pass", "off", "down", "esc", std::nullopt);
        } else {
            const auto step = gesture.cancel();
            follow(step.chosen, false);
            record("cancel", "off", "down", "esc", step.chosen);
        }
    }
    out << "\n>>\n====\n";
    return out ? 0 : 1;
}
