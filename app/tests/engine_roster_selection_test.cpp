#include "app/engine/roster_selection.h"
#include "app/engine/composer_checkpoint.h"
#include "app/engine/tab_layout.h"
#include "app/engine/tab_order.h"
#include "app/engine/text_scale.h"
#include "tests/check.h"

#include <cstdio>

namespace ae = nexus::app::engine;
namespace aw = nexus::app::window;
namespace cp = nexus::core::platform;

namespace {

constexpr char path[] = "l6-roster-selection-test.bin";

aw::TabState tab(std::uint64_t id, std::uint64_t session, std::string title) {
    aw::TabState tab;
    tab.tab_id = id;
    tab.session_id = session;
    tab.title = std::move(title);
    tab.group = id == 1 ? aw::TabGroup::Dashboard : aw::TabGroup::Ai;
    return tab;
}

void take_selection() {
    aw::WindowShell shell({}, aw::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_tab(tab(1, 0, "Dashboard")).is_ok());
    CHECK(shell.tab_strip().reconcile_roster_tabs({tab(12, 11, "rowan"), tab(22, 21, "stella")}).is_ok());
    CHECK(shell.set_tab_sessions(12, {12, 11}).is_ok());
    CHECK(shell.set_tab_sessions(22, {24, 23, 22, 21}).is_ok());
    CHECK(shell.select_tab(22, 0).is_ok());
    CHECK(shell.select_session(22, 23, 0).is_ok());
    CHECK(shell.step_session(22, -1).is_ok());
    CHECK(shell.pending_session(22) == 24);
    ae::RosterSelection saved(path);
    cp::Lock lock;
    CHECK(cp::Lock::try_acquire(std::string(path) + ".lock", lock).ok());
    CHECK(saved.save(shell).code == cp::Code::busy);
    lock.release();
    CHECK(saved.save(shell).ok());
}

void restore_selection() {
    aw::WindowShell shell({}, aw::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_tab(tab(1, 0, "Dashboard")).is_ok());
    // A primary promotion while the desktop was down changes the new tab ID.
    CHECK(shell.tab_strip().reconcile_roster_tabs({tab(25, 24, "stella"), tab(12, 11, "rowan")}).is_ok());
    CHECK(shell.set_tab_sessions(25, {25, 24, 23, 22}).is_ok());
    CHECK(shell.set_tab_sessions(12, {12, 11}).is_ok());
    ae::RosterSelection restored(path);
    CHECK(restored.load().ok());
    restored.restore(shell);
    CHECK(shell.tab_strip().active_tab_id() == 25);
    CHECK(shell.tab_strip().active_tab()->session_id == 23);
    CHECK(shell.pending_session(25) == 0);
    CHECK(shell.tab_strip().reconcile_roster_tabs({tab(12, 11, "rowan"), tab(25, 24, "stella")}).is_ok());
    CHECK(shell.set_tab_sessions(25, {23, 24, 22}).is_ok());
    CHECK(shell.tab_strip().active_tab()->session_id == 23);
}

void restore_selection_with_pending_prompt() {
    namespace sync = nexus::app::sync;
    constexpr char composer_path[] = "l6-roster-composer-test.bin";
    (void)std::remove(composer_path);

    sync::WindowOptions options;
    options.durable_commands = true;
    std::uint64_t command = 0;
    {
        sync::MemoryChannelPair link;
        sync::WindowSync pending(link.window_side(), options);
        CHECK(pending.send_command("submit", nexus::app::store::Bytes{'h', 'i'}, &command).is_ok());
        ae::ComposerCheckpoint::Snapshot snapshot;
        snapshot.drafts[23].text = "hi";
        snapshot.drafts[11].text = "another tab";
        snapshot.commands = pending.command_checkpoint_range();
        CHECK(pending.save_handover(snapshot.command_recovery, false).is_ok());
        ae::ComposerCheckpoint checkpoint(composer_path);
        checkpoint.save(std::move(snapshot));
        CHECK(checkpoint.flush().ok());
    }

    aw::WindowShell shell({}, aw::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    ae::ComposerCheckpoint checkpoint(composer_path);
    ae::ComposerCheckpoint::Snapshot recovered;
    CHECK(checkpoint.load(recovered).ok());
    sync::MemoryChannelPair link;
    sync::WindowSync pending(link.window_side(), options);
    CHECK(pending.restore_handover(recovered.command_recovery, true).is_ok());
    shell.restore_composer_drafts(std::move(recovered.drafts));
    CHECK(shell.open_tab(tab(1, 0, "Dashboard")).is_ok());
    CHECK(shell.tab_strip().reconcile_roster_tabs({tab(12, 11, "rowan"), tab(25, 24, "stella")}).is_ok());
    CHECK(shell.set_tab_sessions(12, {11}).is_ok());
    CHECK(shell.set_tab_sessions(25, {24, 23}).is_ok());
    ae::RosterSelection saved(path);
    CHECK(saved.load().ok());
    saved.restore(shell);

    CHECK(shell.tab_strip().active_tab_id() == 25);
    CHECK(shell.tab_strip().active_tab()->session_id == 23);
    CHECK(shell.draft_for_session(23).text == "hi");
    CHECK(shell.draft_for_session(11).text == "another tab");
    CHECK(pending.pending_command_count() == 1);
    CHECK(pending.command_checkpoint_range().last_sequence == command);
    CHECK(pending.command_checkpoint_range().acked_through == 0);
    CHECK(std::remove(composer_path) == 0);
    CHECK(std::remove("l6-roster-composer-test.bin.lock") == 0);
}

void recover_missing_selection() {
    aw::WindowShell shell({}, aw::PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    CHECK(shell.open_tab(tab(1, 0, "Dashboard")).is_ok());
    CHECK(shell.tab_strip().reconcile_roster_tabs({tab(25, 24, "stella"), tab(12, 11, "rowan")}).is_ok());
    CHECK(shell.set_tab_sessions(25, {25, 24}).is_ok());
    CHECK(shell.set_tab_sessions(12, {23, 11}).is_ok());
    ae::RosterSelection restored(path);
    CHECK(restored.load().ok());
    restored.restore(shell);
    CHECK(shell.tab_strip().active_tab_id() == 25);
    CHECK(shell.tab_strip().active_tab()->session_id == 24);

    CHECK(shell.select_tab(1, 0).is_ok());
    CHECK(restored.save(shell).ok());
    ae::RosterSelection dashboard(path);
    CHECK(dashboard.load().ok());
    dashboard.restore(shell);
    CHECK(shell.tab_strip().active_tab_id() == 1);
}

// The order a person leaves the AI tabs in, across a restart: kept in the form of v1.0.80's file, applied to the roster in
// whatever order the server lists it, and not lost by an AI that is away for a while.
void keep_order() {
    constexpr char order[] = "tab-order-test.txt";
    (void)std::remove(order);
    const auto names = [](const aw::TabStrip& strip) {
        std::string out;
        for (const auto& t : strip.tabs()) out += t.title + " ";
        return out;
    };
    std::vector<aw::TabState> roster{tab(12, 11, "ada"), tab(22, 21, "bo"), tab(32, 31, "cy")};
    {
        aw::TabStrip strip;
        ae::TabOrder kept(order);
        CHECK(kept.load().ok());
        kept.arrange(roster);
        CHECK(strip.add_tab(tab(1, 0, "Dashboard")).is_ok());
        CHECK(strip.reconcile_roster_tabs(roster).is_ok());
        kept.seen(strip);
        CHECK(kept.save(strip).ok());
        std::string text;
        CHECK(cp::read_file(order, 4096, text).code == cp::Code::not_found);   // nothing moved, nothing to keep
        CHECK(strip.move_tab(32, 1).is_ok());
        CHECK(kept.save(strip).ok());
        CHECK(cp::read_file(order, 4096, text).ok());
        CHECK(text == "nexus tab order 1\ncy\nada\nbo\n");
    }
    aw::TabStrip strip;
    ae::TabOrder kept(order);
    CHECK(kept.load().ok());
    std::vector<aw::TabState> without{tab(52, 51, "dee"), tab(22, 21, "bo"), tab(12, 11, "ada")};
    kept.arrange(without);
    CHECK(strip.reconcile_roster_tabs(without).is_ok());
    kept.seen(strip);
    CHECK(names(strip) == "ada bo dee ");
    CHECK(kept.save(strip).ok());
    ae::TabOrder again(order);   // cy is away: its place is still kept
    CHECK(again.load().ok());
    std::vector<aw::TabState> back{tab(12, 11, "ada"), tab(32, 31, "cy")};
    again.arrange(back);
    CHECK(back.front().title == "cy");
    for (const char* bad : {"nexus tab order 2\nada\n", "nexus tab order 12\nada\n", "ada\n", ""}) {
        CHECK(cp::durable_replace(order, bad, std::string_view(bad).size()).ok());
        ae::TabOrder damaged(order);
        CHECK(!damaged.load().ok());
        std::vector<aw::TabState> as_listed = roster;
        damaged.arrange(as_listed);
        CHECK(as_listed.front().title == "ada");
    }
    // As v1 reads it: a blank line is none, and the last line needs no end.
    CHECK(cp::durable_replace(order, "nexus tab order 1\n\ncy\nbo", 24).ok());
    ae::TabOrder loose(order);
    CHECK(loose.load().ok());
    std::vector<aw::TabState> listed = roster;
    loose.arrange(listed);
    CHECK(listed[0].title == "cy" && listed[1].title == "bo" && listed[2].title == "ada");
    CHECK(std::remove(order) == 0);
}

// The text scale across a restart, in the form of v1.0.80's own file (text-scale.txt).
void keep_text_scale() {
    constexpr char scale[] = "text-scale-test.txt";
    (void)std::remove(scale);
    std::optional<int> steps;
    ae::TextScale kept(scale);
    CHECK(kept.load(steps).ok() && !steps);
    CHECK(kept.save(steps).ok());
    std::string text;
    CHECK(cp::read_file(scale, 4096, text).code == cp::Code::not_found);   // never chosen, nothing to keep
    CHECK(kept.save(-3).ok());
    CHECK(cp::read_file(scale, 4096, text).ok() && text == "nexus text scale 1\n-3\n");
    ae::TextScale again(scale);
    CHECK(again.load(steps).ok() && steps == -3);
    for (const char* bad : {"nexus text scale 2\n1\n", "nexus text scale 1\n", "nexus text scale 1\n1.5\n",
                            "nexus text scale 1\n1000000\n", "1\n", ""}) {
        CHECK(cp::durable_replace(scale, bad, std::string_view(bad).size()).ok());
        ae::TextScale damaged(scale);
        CHECK(!damaged.load(steps).ok() && !steps);
    }
    CHECK(std::remove(scale) == 0);
}

// The groups the person put tabs in, across a restart: a terminal's is of this launch alone, and a file that is not one is
// said and not used.
void keep_layout() {
    constexpr char layout[] = "tab-layout-test.json";
    (void)std::remove(layout);
    std::vector<aw::TabPlace> places;
    std::string shown;
    ae::TabLayoutFile kept(layout);
    CHECK(kept.load(places, shown).ok() && places.empty());
    CHECK(kept.save(places, "").ok());
    std::string text;
    CHECK(cp::read_file(layout, 4096, text).code == cp::Code::not_found);   // nothing placed, nothing to keep
    places = {{"ai:cy", "boards"}, {"tab:7", "boards"}, {"dashboard:A \"b\"", ""}};
    CHECK(kept.save(places, "dashboard:Fleet").ok());
    CHECK(cp::read_file(layout, 4096, text).ok());
    CHECK(text == "{\"version\":1,\"selected\":\"dashboard:Fleet\",\"tabs\":[[\"ai:cy\",\"boards\",\"\"],[\"dashboard:A \\\"b\\\"\",\"\",\"\"]]}\n");
    ae::TabLayoutFile again(layout);
    std::vector<aw::TabPlace> read;
    CHECK(again.load(read, shown).ok());
    places.erase(places.begin() + 1);
    CHECK(read == places && shown == "dashboard:Fleet");
    CHECK(again.save(read, "").ok() && ae::TabLayoutFile(layout).load(read, shown).ok() && read == places && shown.empty());
    // v1.0.80's own file: its AIs stand where they stood, and what v2 has no such tab for is passed over.
    const std::string v1 = R"({"version":1,"selected":"ai:bo","tabs":[["ai:bo","ais",""],["sprint","ais",""],["terminal:1","ais","/tmp"]]})";
    CHECK(cp::durable_replace(layout, v1.data(), v1.size()).ok());
    CHECK(ae::TabLayoutFile(layout).load(read, shown).ok() && read.size() == 2 && read[0].key == "ai:bo" && read[0].group == "ais" &&
          read[1].key == "terminal:1" && shown.empty());     // no tab has that number: its place waits for none
    for (const char* bad : {"", "{}", "[]", R"({"version":2,"tabs":[]})", R"({"version":1,"tabs":[["ai:a","g"]]})",
                            R"({"version":1,"tabs":[["ai:a","g",""],["ai:a","h",""]]})", R"({"version":1,"tabs":[["ai:a",7,""]]})"}) {
        CHECK(cp::durable_replace(layout, bad, std::string_view(bad).size()).ok());
        std::vector<aw::TabPlace> none;
        CHECK(!ae::TabLayoutFile(layout).load(none, shown).ok() && none.empty());
    }
    CHECK(std::remove(layout) == 0);
}

}  // namespace

int main() {
    (void)std::remove(path);
    (void)std::remove("l6-roster-selection-test.bin.lock");
    ae::RosterSelection absent(path);
    CHECK(absent.load().ok());

    take_selection();
    restore_selection();
    restore_selection_with_pending_prompt();
    recover_missing_selection();
    keep_order();
    keep_text_scale();
    keep_layout();

    CHECK(cp::durable_replace(path, "truncated", 9).ok());
    ae::RosterSelection damaged(path);
    CHECK(!damaged.load().ok());
    CHECK(std::remove(path) == 0);
    CHECK(std::remove("l6-roster-selection-test.bin.lock") == 0);
    return check::finish("desktop roster selection checkpoint");
}
