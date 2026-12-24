#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "sync.h"

namespace nexus::app::sync {

// Sends whole sync frames over a link that takes no write past its queue (core/link/session.cpp write_channel: 256 KiB
// at most, and less while it holds something). A frame may be larger than that queue (kMaxFrameBytes), and a write the
// link can never take would hold its channel up for good. So a frame goes in pieces: once its first piece is taken the
// frame is accepted, and what the link has no room for is kept here, before anything newer on that channel. At most one
// frame a channel is kept. The other end reads a stream of bytes, so it sees no pieces.
// The model is AppFramePieces.tla.
//
// What is kept belongs to the link and goes with it: a ServerSync handed over (save_handover) while its link lives on must
// keep the same FramePieces, or the frame's end is lost. Nothing in the app hands over a server on such a link today.
//
// write(bytes, size) says whether the link took them all.
class FramePieces {
public:
    static constexpr std::size_t kPieceBytes = 32u * 1024u;

    template <class Write>
    Status send(const std::string& channel, const void* data, std::size_t size, Write&& write) {
        if (!flush(channel, write)) return Status::make(Code::Busy, "the last frame is still going");
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        const std::size_t done = put(bytes, size, write);
        if (done == 0 && size != 0) return Status::make(Code::Busy, "the link's queue is full");
        if (done < size) rest_[channel] = Rest{{bytes + done, bytes + size}, 0};
        return Status::ok();
    }

    // Gives the link what it has room for now. True when nothing is left.
    template <class Write>
    bool flush(const std::string& channel, Write&& write) {
        const auto it = rest_.find(channel);
        if (it == rest_.end()) return true;
        Rest& rest = it->second;
        rest.head += put(rest.bytes.data() + rest.head, rest.bytes.size() - rest.head, write);
        if (rest.head < rest.bytes.size()) return false;
        rest_.erase(it);
        return true;
    }

    // Bytes of a frame kept for the channel.
    std::size_t kept(const std::string& channel) const {
        const auto it = rest_.find(channel);
        return it == rest_.end() ? 0 : it->second.bytes.size() - it->second.head;
    }

    // A new link: the old one's half-sent frames are not for it.
    void clear() { rest_.clear(); }

private:
    struct Rest {
        std::vector<std::uint8_t> bytes;
        std::size_t head = 0;
    };

    template <class Write>
    static std::size_t put(const std::uint8_t* bytes, std::size_t size, Write&& write) {
        std::size_t done = 0;
        while (done < size) {
            const std::size_t n = std::min(kPieceBytes, size - done);
            if (!write(bytes + done, n)) break;
            done += n;
        }
        return done;
    }

    std::map<std::string, Rest> rest_;
};

}  // namespace nexus::app::sync
