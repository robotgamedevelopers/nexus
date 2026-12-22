// The Prax window tracer's link (THROWAWAY; see NOTES.md): v1's LinkPort (src/link_port.h) over v2's sync replica, as
// the seam gives it (v2_side.h). poll() builds a v1 sync::Sessions from v2's roster, session_transcript,
// session_cursor and session_prompt_queue; send() maps v1's Send and Queue onto v2's session.submit_prompt.

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "link_port.h"

#include "v2_side.h"

namespace tracer {

class V2LinkPort final : public nexus::LinkPort {
public:
    explicit V2LinkPort(V2Side& side) : side_(side) {}

    bool poll(nexus::LinkState* out) override;
    std::uint64_t send(nexus::sync::Action action) override;

    // The replica changed (v2's side says so): the next poll builds a state.
    void changed() { dirty_ = true; }

    // For the tracer's notes and numbers.
    struct Stats {
        std::uint64_t polls = 0, builds = 0;
        double lastBuildMs = 0, worstBuildMs = 0, totalBuildMs = 0;
        std::uint64_t sends = 0;                        // actions mapped onto session.submit_prompt
        std::uint64_t local = 0;                        // actions answered here with no command (Ensure, View)
        std::map<std::string, std::uint64_t> unmapped;  // actions with no v2 command, by kind
        std::vector<std::string> refused;               // the server's refusals, and commands that could not be queued
        double lastAckToShownMs = -1;                   // from a prompt's ack to the state that first holds it
    };
    const Stats& stats() const { return stats_; }
    // One line for each event since the last call (an unmapped action, a refusal), for the log.
    std::vector<std::string> takeNotes() { return std::exchange(notes_, {}); }

private:
    // A prompt sent and not yet both answered by the server and held by the replica's state.
    struct Pending {
        std::uint64_t seq = 0;          // v2's cmd_seq
        nexus::sync::SessionId session = 0;
        std::string text;
        std::size_t entriesAtSend = 0;  // the session's transcript length when it was sent
        bool acked = false;
        double ackedAt = 0;
    };

    V2Side& side_;
    Stats stats_;
    std::vector<std::string> notes_;
    std::uint64_t nextNum_ = 1;                 // the number the next action gets (v1 numbers its actions from 1)
    std::map<std::uint64_t, Pending> pending_;  // by action number
    bool dirty_ = true;
    std::uint64_t seenSeq_ = ~std::uint64_t{0};
    bool seenReady_ = false;
    // Closed entries never change: made once and shared, as v1's server shares them.
    std::map<nexus::sync::SessionId, std::vector<nexus::sync::EntryRef>> entries_;
    std::map<nexus::sync::SessionId, std::size_t> lengths_;
    // The AIs' list is one shared list until the names change: v1's window tells a new list by its pointer.
    nexus::sync::Sessions held_;
    bool haveAIs_ = false;
    std::vector<std::string> aiNames_;
};

} // namespace tracer
