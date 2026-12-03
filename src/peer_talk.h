// Peer talk as the window folds it (docs/peer-talk.md): in hide mode a run of entries the server marked peer talk
// (sync::SessionEntry::peer: another AI's message that opened a turn, and the AI's text and tool lines in that turn
// before the person wrote into it) is one quiet line, "3 messages with Stella and Emma", a click from whole. What the
// person must see still shows under it: the AI's text that ends its turn with a question (sync::asksQuestion), since
// the text of a turn another AI opened is read by no one but the person (a reply to an AI goes by nexus_bus_send).
//
// Pure: no Prax, no clock. The view (src/view.cpp peerLine) draws what this says; tests/window/peer_talk_test.cpp
// drives it.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "model.h"

namespace nexus {

struct PeerRun {
    std::size_t messages = 0;           // messages between AIs in the run: received (bus entries) and sent (bus sends)
    std::vector<std::string> names;     // who wrote to the AI, in the order they first did, as the line names them
    std::vector<std::size_t> asks;      // the AI's texts in the run that end a turn with a question: shown whole
};

// The run of peer talk from `first` (an entry marked peer) up to `end` (exclusive), in `transcript`. `busy`: the AI's
// turn still runs (the state cursor), so its last text is not yet known to end the turn. `growingPeer`: the AI's text
// still growing is peer talk, which comes after the run's last entry.
PeerRun peerRun(const std::vector<Entry>& transcript, std::size_t first, std::size_t end, bool busy, bool growingPeer);

// A sender as the quiet line names it: without nexus's own prefix ("nexus/stella" is Stella), its first letter upper
// case.
std::string peerName(std::string_view sender);

// Names joined for the line: "Stella", "Stella and Emma", "Stella, Emma and Johnny" (`andWord` is ui_text
// peer_talk_and, " and ").
std::string peerNames(const std::vector<std::string>& names, std::string_view andWord);

// Whether a tool line is the AI sending a message to another AI.
bool isBusSend(std::string_view toolLine);

} // namespace nexus
