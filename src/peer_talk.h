// Peer talk when folded in hide mode (`transcript_style.hide_mode.peer_talk` `"fold"`, docs/peer-talk.md; stock is
// `"show"`, which draws peer talk by `hide_mode.kinds` so the AI's prose always shows): under `"fold"`, entries the
// server marked peer talk (`sync::SessionEntry::peer`: another AI's message that opened a turn, and the AI's text and
// tool lines in that turn before the person wrote into it) show nothing at all: no line, no count, no space (Glenn,
// 2026-12-02: "i don't need or want to see 3 messages with stella"). What the person must see still shows: the AI's
// text that ends its turn with a question (sync::asksQuestion), since the text of a turn another AI opened is read by
// no one but the person (a reply to an AI goes by nexus_bus_send).
//
// Pure: no Prax, no clock. The view (src/view.cpp itemsOf) lays out what this says; tests/window/test_input.cpp
// drives it.

#pragma once

#include <cstddef>
#include <vector>

#include "model.h"

namespace nexus {

enum class PeerShown {
    Hidden,     // peer talk: nothing in the transcript
    Ask,        // the AI's text that ends a peer turn with a question: shown as the AI's text
    Undecided,  // the AI's question is the last entry and its turn still runs: not known yet whether it ends it
};

// How hide mode shows entry `i` of `transcript`, an entry marked peer. `busy`: the AI's turn still runs (the state
// cursor), so its last text is not yet known to end the turn. `growingPeer`: the AI's text still growing is peer
// talk, which comes after the last entry.
PeerShown peerShown(const std::vector<Entry>& transcript, std::size_t i, bool busy, bool growingPeer);

} // namespace nexus
