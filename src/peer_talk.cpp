#include "peer_talk.h"

#include "sync/attention.h"

namespace nexus {

PeerShown peerShown(const std::vector<Entry>& transcript, std::size_t i, bool busy, bool growingPeer) {
    const Entry& e = transcript[i];
    if (e.kind != EntryKind::AI || !sync::asksQuestion(e.text)) return PeerShown::Hidden;
    // It ends its turn: another AI's message (a turn of its own), or anything that is not peer talk, comes next; or
    // nothing does, and the AI is not working on.
    if (i + 1 < transcript.size())
        return transcript[i + 1].kind == EntryKind::Bus || !transcript[i + 1].peer ? PeerShown::Ask : PeerShown::Hidden;
    return busy || growingPeer ? PeerShown::Undecided : PeerShown::Ask;
}

} // namespace nexus
