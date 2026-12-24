// Which sessions want the person, kept by the server (PORT.md piece D2; v1.0.80 Hub::attention_, src/sync/hub.cpp
// setActivity, commit, viewAction, windowGone). The rules are app/sync/attention.h's; this feeds them what the engine's
// poll sees of each session (a turn that ended, an error) and what each window says it views, and writes the records of
// app/sync/attention_record.h when they change.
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
#include <string>

namespace nexus::app::engine {

class AttentionFacts {
public:
    // `long_turn_ms`: asked when a turn ends (scripts/policy/attention.star); 0: no turn counts as long.
    AttentionFacts(store::Store& store, std::function<std::uint64_t()> long_turn_ms);

    // Erases what a former run left and writes this one's number.
    [[nodiscard]] store::Status open(std::uint64_t run);
    // A session as the poll left it, and whether a turn or its harness's work runs in it.
    [[nodiscard]] store::Status session_polled(const drivers::SessionSnapshot& snap, std::uint64_t sid, bool running,
                                               std::uint64_t now_ms);
    // Window `client` views `sid` now (0: none): that session's mark is cleared, for every window.
    [[nodiscard]] store::Status view(const std::string& client, std::uint64_t sid);
    // Window `client`'s link ended: it views nothing.
    [[nodiscard]] store::Status gone(const std::string& client);
    // The server's one window link ended: every window on it is gone.
    [[nodiscard]] store::Status link_ended();

    [[nodiscard]] const sync::AttentionDesk& desk() const { return desk_; }

private:
    struct Seen {
        bool running = false;
        bool errored = false;
        std::uint64_t next_turn = 0;
        std::uint64_t began_ms = 0;
    };

    [[nodiscard]] store::Status write_mark(std::uint64_t sid);

    store::Store& store_;
    std::function<std::uint64_t()> long_turn_ms_;
    sync::AttentionDesk desk_;
    std::map<std::uint64_t, Seen> seen_;
    std::map<std::uint64_t, std::string> codes_;   // of a session's last failure
};

}  // namespace nexus::app::engine
