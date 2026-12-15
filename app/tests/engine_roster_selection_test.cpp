#include "app/engine/roster_selection.h"
#include "app/engine/composer_checkpoint.h"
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

    CHECK(cp::durable_replace(path, "truncated", 9).ok());
    ae::RosterSelection damaged(path);
    CHECK(!damaged.load().ok());
    CHECK(std::remove(path) == 0);
    CHECK(std::remove("l6-roster-selection-test.bin.lock") == 0);
    return check::finish("desktop roster selection checkpoint");
}
