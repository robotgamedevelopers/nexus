// Which sessions want the person, kept by the server (PORT.md piece D2; v1.0.80 Hub::attention_, src/sync/hub.cpp
// setActivity, commit, viewAction, windowGone). The rules are app/sync/attention.h's; this feeds them what the engine's
// poll sees of each session and what each window says it views, and keeps the records of app/sync/attention_record.h
// in step with them (app/engine/models/EngineAttentionFacts.tla: what is stored is what the desk holds, once it can be
// written; a session that went down is never marked as one that finished).
//
// Marked: a turn that ends idle with a question or after a long run, and a failure the person is told of (failed()).
// An error that breaks the session (a lost network, a crash, a rate limit) marks nothing, as in v1: the cursor shows
// it (src/server/driver_messages.cpp driverMessageShown; v2 does not yet tell a told failure from a hidden one, so nothing
// calls failed() until the transcript's notices do, PORT.md piece D1).
//
// A window's own report arrives as a command (PORT.md piece D3), whose handler calls view() with the client id the
// connection is bound to, never one from the command's payload.
#pragma once

#include "app/drivers/sessions.h"
#include "app/store/store.h"
#include "app/sync/attention.h"

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>

namespace nexus::app::engine {

class AttentionFacts {
public:
    // `long_turn_ms`: asked when a turn ends (scripts/policy/attention.star); 0: no turn counts as long.
    // `holds`: whether the server holds a session, for view().
    AttentionFacts(store::Store& store, std::function<std::uint64_t()> long_turn_ms,
                   std::function<bool(std::uint64_t)> holds);

    // Erases what a former run left and writes this one's number.
    [[nodiscard]] store::Status open(std::uint64_t run);
    // A session as the poll left it. `now_ms`: a clock that never goes back.
    void session_polled(const drivers::SessionSnapshot& snap, std::uint64_t sid, drivers::SessionActivity activity,
                        std::uint64_t now_ms);
    // A failure told to the person in the session: `code` is what the window's script words.
    void failed(std::uint64_t sid, const std::string& code);
    // The same, with its plain sentence (v1 Hub::attentionEvent, Failed), which the notification then says.
    void told(std::uint64_t sid, const std::string& sentence);
    // Window `client` views `sid` now (0: none): that session's mark is cleared, for every window. A session the
    // server does not hold is refused, and the window then views nothing (v1 Hub::viewAction).
    [[nodiscard]] store::Status view(const std::string& client, std::uint64_t sid);
    // Window `client`'s link ended: it views nothing.
    void gone(const std::string& client);
    // The server's one window link ended: every window on it is gone.
    void link_ended();
    // The session was closed: its mark goes, and the notification of it with that.
    void closed(std::uint64_t sid);
    // Writes what changed since the last call that could; on a failure it stays to be written by the next.
    [[nodiscard]] store::Status flush();

    [[nodiscard]] const sync::AttentionDesk& desk() const { return desk_; }

    // Test-only: every write fails while set.
    bool fail_writes_for_test = false;

private:
    struct Seen {
        drivers::SessionActivity activity = drivers::SessionActivity::Idle;
        std::uint64_t next_turn = 0;
        std::uint64_t began_ms = 0;
        std::size_t entries = 0;        // of its transcript, looked at for a failure that was told
    };

    void mark(std::uint64_t sid, sync::AttentionReason reason, const std::string& text, const std::string& code);

    store::Store& store_;
    std::function<std::uint64_t()> long_turn_ms_;
    std::function<bool(std::uint64_t)> holds_;
    sync::AttentionDesk desk_;
    std::map<std::uint64_t, Seen> seen_;
    std::map<std::uint64_t, std::string> codes_;   // of a session's marked failure
    std::set<std::string> viewers_;                // windows that view a session
    std::set<std::uint64_t> marks_owed_;           // sessions whose mark is still to be written
    std::set<std::string> views_owed_;             // windows whose view is
};

}  // namespace nexus::app::engine
