#include "chrome.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>

using namespace nexus::app::window;

namespace {

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            std::cerr << __LINE__ << ": " #condition "\n";                   \
            std::abort();                                                   \
        }                                                                   \
    } while (false)

TabState tab(std::uint64_t id, std::string title, TabGroup group = TabGroup::Ai) {
    TabState result;
    result.tab_id = id;
    result.session_id = id + 100;
    result.title = std::move(title);
    result.group = group;
    return result;
}

void reconcile_visible_tabs() {
    TabStrip strip;
    const auto alpha = tab(2, "Alpha");
    auto beta = tab(3, "Beta");
    CHECK(strip.reconcile_roster_tabs({alpha, beta}).is_ok());
    CHECK(strip.active_tab_id() == 2);
    CHECK(strip.add_tab(tab(1, "Dashboard", TabGroup::Dashboard)).is_ok());
    CHECK(strip.add_tab(tab(9, "Terminal", TabGroup::Terminal)).is_ok());
    CHECK(strip.open_ai_named_session(8, 108, "child", "").is_ok());
    CHECK(strip.move_tab(3, 1).is_ok());
    CHECK(strip.select_tab(3).is_ok());
    strip.find_tab_mut(3)->session_id = 105;
    CHECK(strip.set_tab_draft(3, "draft", 22, 1, 3).is_ok());
    CHECK(strip.set_tab_activity(3, 2, 5).is_ok());
    beta.title = "Beta Display";
    CHECK(strip.reconcile_roster_tabs({alpha, beta, tab(4, "Gamma")}).is_ok());
    const auto& tabs = strip.tabs();
    CHECK(tabs.size() == 6);
    CHECK(tabs[0].tab_id == 1 && tabs[1].tab_id == 3 && tabs[2].tab_id == 2);
    CHECK(tabs[3].tab_id == 8 && tabs[4].tab_id == 4 && tabs[5].tab_id == 9);
    CHECK(strip.active_tab_id() == 3 && tabs[1].title == "Beta Display");
    CHECK(tabs[1].session_id == 105);
    CHECK(tabs[1].draft_text == "draft" && tabs[1].scroll_y == 22);
    CHECK(tabs[1].selection_start == 1 && tabs[1].selection_end == 3);
    CHECK(tabs[1].working_agents == 2 && tabs[1].unread_count == 5);

    ChromeConfig chrome;
    strip.begin_drag(3, 180, chrome, 960, {});
    CHECK(strip.drag_state().tab_id == 3);
    CHECK(strip.reconcile_roster_tabs({beta, alpha, tab(4, "Gamma")}).is_ok());
    CHECK(strip.drag_state().tab_id == 3);
    CHECK(strip.reconcile_roster_tabs({alpha, tab(4, "Gamma")}).is_ok());
    CHECK(strip.find_tab(3) == nullptr && strip.active_tab_id() == 2);
    CHECK(strip.drag_state().tab_id == 0);
}

void reconcile_restored_tabs() {
    TabStrip strip;
    auto alpha = tab(2, "Alpha");
    auto beta = tab(3, "Beta");
    beta.draft_text = "survives restore";
    strip.replace_all({alpha}, 2, {beta});
    CHECK(strip.reconcile_roster_tabs({alpha, beta}).is_ok());
    CHECK(strip.tabs().size() == 1 && strip.active_tab_id() == 2);
    CHECK(strip.undo_close_tab().is_ok());
    CHECK(strip.active_tab()->draft_text == "survives restore");
    CHECK(strip.reconcile_roster_tabs({}).is_ok());
    CHECK(strip.tabs().empty() && strip.active_tab_id() == 0);

    strip.replace_all({}, 9, {});
    CHECK(strip.reconcile_roster_tabs({alpha}).is_ok());
    CHECK(strip.active_tab_id() == 2);
}

void reconcile_undo_and_invalid_updates() {
    TabStrip strip;
    const auto alpha = tab(2, "Alpha");
    auto beta = tab(3, "Beta");
    CHECK(strip.reconcile_roster_tabs({alpha, beta}).is_ok());
    CHECK(strip.add_tab(tab(9, "Terminal", TabGroup::Terminal)).is_ok());
    CHECK(strip.close_tab(9).is_ok());
    CHECK(strip.close_tab(2).is_ok());
    CHECK(strip.close_tab(3).is_ok());
    beta.title = "Beta Display";
    CHECK(strip.reconcile_roster_tabs({beta}).is_ok());
    CHECK(strip.tabs().empty() && strip.active_tab_id() == 0);
    CHECK(strip.undo_tabs().size() == 2 && strip.undo_tabs().back().title == "Beta Display");

    CHECK(!strip.reconcile_roster_tabs({beta, beta}).is_ok());
    CHECK(!strip.reconcile_roster_tabs({beta, tab(9, "Collision")}).is_ok());
    auto duplicate_session = alpha;
    duplicate_session.session_id = beta.session_id;
    CHECK(!strip.reconcile_roster_tabs({beta, duplicate_session}).is_ok());
    CHECK(!strip.reconcile_roster_tabs({alpha, tab(4, "")}).is_ok());
    CHECK(strip.undo_tabs().size() == 2 && strip.tabs().empty());

    CHECK(strip.undo_close_tab().is_ok());
    CHECK(strip.active_tab_id() == 3 && strip.active_tab()->title == "Beta Display");
    CHECK(strip.undo_close_tab().is_ok());
    CHECK(strip.active_tab_id() == 9);
    CHECK(!strip.undo_close_tab().is_ok());

    CHECK(strip.reconcile_roster_tabs({}).is_ok());
    CHECK(strip.tabs().size() == 1 && strip.active_tab_id() == 9);
    CHECK(strip.find_tab(3) == nullptr);
    CHECK(strip.reconcile_roster_tabs({alpha}).is_ok());
    CHECK(strip.find_tab(2) != nullptr && strip.active_tab_id() == 9);
}

// The dashboards' tabs follow the server's list (v1.0.80: src/model.cpp sync_dashboards): those that stay keep the
// person's order, what shows changes only when its tab goes, and the AIs and terminals are not touched.
void reconcile_dashboards() {
    const auto board = [](std::uint64_t id) { return tab(id, "board", TabGroup::Dashboard); };
    const auto order = [](const TabStrip& strip) {
        std::string out;
        for (const auto& t : strip.tabs()) out += std::to_string(t.tab_id) + " ";
        return out;
    };
    TabStrip strip;
    CHECK(strip.add_tab(board(1)).is_ok());
    CHECK(strip.add_tab(tab(50, "ada")).is_ok());
    CHECK(strip.add_tab(tab(60, "zsh", TabGroup::Terminal)).is_ok());
    CHECK(strip.select_tab(1).is_ok());
    strip.reconcile_dashboard_tabs({board(10), board(11), board(12)});
    CHECK(order(strip) == "10 11 12 50 60 " && strip.active_tab_id() == 50);
    CHECK(strip.move_tab(12, 0).is_ok() && strip.select_tab(11).is_ok());
    strip.reconcile_dashboard_tabs({board(10), board(13), board(12)});
    CHECK(order(strip) == "12 10 13 50 60 " && strip.active_tab_id() == 50);
    CHECK(strip.select_tab(50).is_ok());
    strip.reconcile_dashboard_tabs({board(12)});
    CHECK(order(strip) == "12 50 60 " && strip.active_tab_id() == 50);
    CHECK(strip.select_tab(12).is_ok());
    strip.reconcile_dashboard_tabs({board(1)});
    CHECK(order(strip) == "1 50 60 " && strip.active_tab_id() == 50);
    // The tab that showed before it does again, not the one beside it, though dashboards went in between.
    CHECK(strip.select_tab(60).is_ok());
    strip.reconcile_dashboard_tabs({board(1), board(10), board(11)});
    CHECK(strip.select_tab(10).is_ok() && strip.select_tab(11).is_ok());
    strip.reconcile_dashboard_tabs({board(1)});
    CHECK(order(strip) == "1 50 60 " && strip.active_tab_id() == 60);
    CHECK(strip.shown_tabs() == std::vector<std::uint64_t>({50, 60}));
    TabStrip old;   // an older window's own dashboard tab, closed there
    CHECK(old.add_tab(board(1)).is_ok() && old.add_tab(tab(50, "ada")).is_ok() && old.close_tab(1).is_ok());
    old.reconcile_dashboard_tabs({});
    CHECK(!old.undo_close_tab().is_ok() && order(old) == "50 ");
    TabStrip alone;
    CHECK(alone.add_tab(board(1)).is_ok());
    alone.reconcile_dashboard_tabs({board(10), board(11)});
    CHECK(order(alone) == "10 11 " && alone.active_tab_id() == 10);
}

// A tab closed, or an AI that left, gives way to the one that showed before it, and to its neighbour only when none did
// (v1.0.80: src/model.cpp remove_at and remove_ais).
void back_to_the_last_shown() {
    TabStrip strip;
    for (const std::uint64_t id : {61u, 62u, 63u}) CHECK(strip.add_tab(tab(id, "zsh", TabGroup::Terminal)).is_ok());
    CHECK(strip.select_tab(61).is_ok() && strip.select_tab(62).is_ok());
    CHECK(strip.close_tab(62).is_ok() && strip.active_tab_id() == 61);
    CHECK(strip.undo_close_tab().is_ok() && strip.active_tab_id() == 62);
    CHECK(strip.close_tab(63).is_ok() && strip.active_tab_id() == 62);
    const auto ada = tab(50, "ada"), bo = tab(51, "bo"), cy = tab(52, "cy");
    CHECK(strip.reconcile_roster_tabs({ada, bo, cy}).is_ok());
    CHECK(strip.select_tab(50).is_ok() && strip.select_tab(52).is_ok() && strip.select_tab(51).is_ok());
    CHECK(strip.reconcile_roster_tabs({ada}).is_ok() && strip.active_tab_id() == 50);
    TabStrip fresh;
    for (const std::uint64_t id : {61u, 62u}) CHECK(fresh.add_tab(tab(id, "zsh", TabGroup::Terminal)).is_ok());
    CHECK(fresh.close_tab(61).is_ok() && fresh.active_tab_id() == 62);   // it alone had shown: its neighbour
}

}  // namespace

int main() {
    back_to_the_last_shown();
    reconcile_dashboards();
    reconcile_visible_tabs();
    reconcile_restored_tabs();
    reconcile_undo_and_invalid_updates();
    std::cout << "PASS roster reconciliation\n";
}
