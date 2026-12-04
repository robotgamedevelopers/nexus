// The decoder of one delivery from nova-bus's --exec helper: the id, the sender, the reply id or "-", the subject and
// the body, tab-separated and escaped, ended by a line feed. It decodes incrementally, a chunk at a time, so a chunk may
// end anywhere, inside an escape included.
//
// A body is held in memory while it fits kBusInlineBytes (the text an AI is given inline). Past that it is written, as
// it decodes, to a private file made in the staging directory and unlinked at once: reached only through its
// descriptor, so nothing is left behind however the server ends, and no other process can open it. Memory holds at
// most kBusStageBuffer of it, whatever its size; no body is refused for its size (owner, 2026-11-30: no message is ever
// refused for how big it is). The staged file is then copied into place as the AI's attachment or the filtered
// envelope (server/bus_attachment.h). models/BusBodyStaging.tla is this decoder's body, bound by bus_body_walk.
#pragma once

#include "server/bus_attachment.h"
#include "server/bus_listener.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::server {

// How much of a staged body waits in memory before it is written (models/BusBodyStaging.tla Buffer).
inline constexpr std::size_t kBusStageBuffer = 64 * 1024;

class BusFrame {
public:
    enum class Fed {
        Ok,      // taken; more may follow until ended()
        Invalid, // not a delivery: a malformed envelope, a field past its limit, or bytes after the line's end
        Storage, // the body could not be staged (problem() says why); the delivery is cut and comes again
    };
    // stagingDir: a directory only this server writes, borrowed (kept open by the caller while the frame lives).
    // inlineBytes is a test seam: the walk's faulty run holds every body in memory, as the server did until 2026-11-30.
    explicit BusFrame(int stagingDir = -1, std::size_t inlineBytes = kBusInlineBytes)
        : stagingDir_(stagingDir), inline_(inlineBytes) {}
    ~BusFrame();
    BusFrame(const BusFrame&) = delete;
    BusFrame& operator=(const BusFrame&) = delete;

    Fed feed(std::string_view bytes);
    // Drops what was decoded (a cut delivery: the staged file goes with its last holder) and starts again.
    void reset(int stagingDir);
    bool ended() const { return ended_; }
    // Whole once ended(): a body past kBusInlineBytes is message().bodyFile, and message().body is then empty.
    const BusMessage& message() const { return msg_; }
    const std::string& problem() const { return problem_; }

    // What the walk reads (tests/model/bus_body_walk.cpp): the body's decoded bytes, how many are in memory (the body
    // before it is staged, or the buffer after), how many are written to the file, and whether it is staged.
    std::uint64_t bodyBytes() const { return spilled_ ? written_ + pending_.size() : msg_.body.size(); }
    std::size_t heldBytes() const { return spilled_ ? pending_.size() : msg_.body.size(); }
    std::uint64_t writtenBytes() const { return written_; }
    bool spilled() const { return spilled_; }

private:
    int stagingDir_;
    std::size_t inline_;
    BusMessage msg_;
    bool ended_ = false, escaped_ = false, spilled_ = false;
    std::size_t field_ = 0;
    int fd_ = -1;
    std::string pending_;
    std::uint64_t written_ = 0;
    std::string problem_;

    bool appendBody(std::string_view bytes);
    bool stage();
    bool flush();
    void closeStage();
};

} // namespace nexus::server
