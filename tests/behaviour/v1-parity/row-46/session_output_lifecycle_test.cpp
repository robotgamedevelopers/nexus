#include "window.h"

#include <cstddef>
#include <cstdio>
#include <optional>
#include <set>
#include <utility>

using namespace nexus::app::window;

namespace {
bool defaults(const SessionTranscript& session) {
    return session.following_latest() && session.scroll_y() == 0.0f &&
           session.open_details().empty() && !session.hide_anchor();
}

int fail(const char* message) {
    std::fprintf(stderr, "row 46: %s\n", message);
    return 1;
}
}  // namespace

int main() {
    SessionTranscript session;
    SessionTranscript other;
    session.append_tool_line("first");
    session.append_tool_line("second");
    session.set_scroll_y(42.0f);
    session.set_details_open(0, true);
    session.set_details_open(1, true);
    session.set_hide_anchor(0);
    if (!defaults(other)) return fail("output state leaked into another session");

    SessionTranscript snapshot;
    snapshot.append_tool_line("first");
    snapshot.append_tool_line("second");
    snapshot.append_person_message("new message");
    snapshot.set_hide_anchor(1);
    session.adopt_synced_content(std::move(snapshot));
    if (session.committed_entries().empty() || session.committed_entries().back().text != "new message")
        return fail("snapshot content missing");
    if (session.following_latest() || session.scroll_y() != 42.0f ||
        session.open_details() != std::set<std::size_t>{0, 1} || session.hide_anchor() != 0)
        return fail("sync replaced local output state");

    session.set_details_open(1, false);
    session.set_details_open(1, false);
    if (session.open_details() != std::set<std::size_t>{0})
        return fail("closing details should remove only the requested entry");

    other.set_scroll_y(0.0f);
    other.set_details_open(1, true);
    other.set_hide_anchor(1);
    session.clear();
    if (!defaults(session)) return fail("clear did not restore output defaults");
    if (other.following_latest() || other.open_details() != std::set<std::size_t>{1} ||
        other.hide_anchor() != 1)
        return fail("clear affected another session");
    other.set_hide_anchor(std::nullopt);
    if (other.hide_anchor()) return fail("explicit anchor removal failed");

    // UI spec 4.2 keeps selections across switches, unlike the historical fixture.
    WindowShell shell(ChromeConfig{}, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    TabState tab;
    tab.tab_id = 1;
    tab.session_id = 101;
    tab.group = TabGroup::Ai;
    tab.title = "Wren";
    if (!shell.open_tab(std::move(tab)).is_ok() || !shell.select_tab(1, 0.0).is_ok() ||
        !shell.set_tab_sessions(1, {101, 102}).is_ok()) return fail("could not open test sessions");
    shell.selection_for_session(101).active = true;
    (void)shell.key_press(KeyEvent{KeyCode::CharF, false, true}, 1.0);
    if (!shell.transcript_find_open()) return fail("could not open Find");
    if (!shell.select_session(1, 102, 2.0).is_ok() || shell.transcript_find_open() ||
        shell.selection_for_session(102).active) return fail("new session inherited output state");
    if (!shell.select_session(1, 101, 3.0).is_ok() || !shell.transcript_find_open() ||
        !shell.selection_for_session(101).active) return fail("empty Find or selection lost on return");
    return 0;
}
