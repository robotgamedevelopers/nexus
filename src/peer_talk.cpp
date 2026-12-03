#include "peer_talk.h"

#include <algorithm>

#include "bus_line.h"
#include "sync/attention.h"
#include "sync/bus_peer.h"

namespace nexus {

bool isBusSend(std::string_view toolLine) {
    return toolLine.starts_with("nexus_bus_send:") || toolLine.starts_with("mcp__nexus__nexus_bus_send:");
}

std::string peerName(std::string_view sender) {
    if (sender.starts_with(sync::kNativeBusPrefix)) sender.remove_prefix(sync::kNativeBusPrefix.size());
    std::string name(sender);
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return name;
}

std::string peerNames(const std::vector<std::string>& names, std::string_view andWord) {
    std::string out;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (i != 0) out += i + 1 == names.size() ? std::string(andWord) : std::string(", ");
        out += names[i];
    }
    return out;
}

PeerRun peerRun(const std::vector<Entry>& transcript, std::size_t first, std::size_t end, bool busy, bool growingPeer) {
    PeerRun run;
    end = std::min(end, transcript.size());
    for (std::size_t j = first; j < end; ++j) {
        const Entry& e = transcript[j];
        if (!e.peer) continue;
        if (e.kind == EntryKind::Bus) {
            ++run.messages;
            const std::string name = peerName(busLine(e.text).sender);
            if (!name.empty() && std::find(run.names.begin(), run.names.end(), name) == run.names.end())
                run.names.push_back(name);
        } else if (e.kind == EntryKind::Tool && isBusSend(e.text)) {
            ++run.messages;
        } else if (e.kind == EntryKind::AI && sync::asksQuestion(e.text)) {
            // It ends its turn: another AI's message (a turn of its own), or anything that is not peer talk, comes
            // next; or nothing does, and the AI is not working on.
            const bool ended = j + 1 < transcript.size()
                ? transcript[j + 1].kind == EntryKind::Bus || !transcript[j + 1].peer
                : !busy && !growingPeer;
            if (ended) run.asks.push_back(j);
        }
    }
    return run;
}

} // namespace nexus
