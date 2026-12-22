// The engine's reader of a peer's line channel (the link's "nexus.mcp"): every line a peer sends is cut out of the
// bytes its channel gives by a LineBuffer (line_buffer.h), which never holds more than the limit of one line,
// whatever the peer sends. A line past the limit is answered as v1.0.80 answers it (JSON-RPC -32600 with the id read
// from its head, drivers/rpc/nexus_rpc/project_tools.py:1003-1023) and passed over; the channel stays open for the
// next request.
//
// The model is app/engine/models/EngineLineBuffer.tla; app/tests/engine_line_buffer_walk.cpp walks LineBuffer and
// TLC checks its states against the model (app_engine_tlc_line_buffer_*, with NEXUS_ENGINE_MODELS).
#pragma once

#include "app/engine/line_buffer.h"
#include "core/link/link.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace nexus::app::engine {

// The longest line the engine reads from a peer's channel, in bytes before its newline: v1.0.80's bound on a line
// from any peer (src/driver/protocol.h:32, kMaxLineBytes; project_tools.py:1309, asyncio limit=2**20).
inline constexpr std::size_t kMaxChannelLineBytes = kMaxRpcLineBytes;

// How many bytes of a channel are read in one pass of the loop.
inline constexpr std::size_t kChannelReadBytes = 262144;

// The line in progress of each channel, by channel id: at most the limit each.
class ChannelLines {
public:
    explicit ChannelLines(std::size_t max_line_bytes = kMaxChannelLineBytes,
                          std::size_t head_bytes = kOverlongHeadBytes)
        : max_line_bytes_(max_line_bytes), head_bytes_(head_bytes) {}

    // Cuts `chunk`, the next bytes of `channel`, into lines, in order: on_line(std::string_view) for each complete
    // line that is not empty, on_overlong(std::string_view head) for each line past the limit, when its newline comes.
    // The views are valid for the call only; neither callback may erase or clear this object.
    template <typename OnLine, typename OnOverlong>
    void feed(std::uint64_t channel, std::string_view chunk, OnLine&& on_line, OnOverlong&& on_overlong) {
        LineBuffer& buf = lines_.try_emplace(channel, max_line_bytes_, head_bytes_).first->second;
        buf.feed(
            chunk,
            [&](std::string_view line) {
                if (!line.empty()) on_line(line);
            },
            on_overlong);
    }

    void erase(std::uint64_t channel) { lines_.erase(channel); }
    void clear() { lines_.clear(); }

    std::size_t max_line_bytes() const { return max_line_bytes_; }
    // What is held of `channel`'s current line: never more than the limit.
    std::size_t buffered_bytes(std::uint64_t channel) const {
        const auto it = lines_.find(channel);
        return it == lines_.end() ? 0 : it->second.buffered();
    }
    // Whether `channel`'s current line passed the limit and is being passed over.
    bool dropping(std::uint64_t channel) const {
        const auto it = lines_.find(channel);
        return it != lines_.end() && it->second.dropping();
    }
    std::size_t channel_count() const { return lines_.size(); }

private:
    std::size_t max_line_bytes_;
    std::size_t head_bytes_;
    std::map<std::uint64_t, LineBuffer> lines_;
};

// One pass over an open line channel: reads what it has ready (at most kChannelReadBytes) and hands on_line each
// complete line; a line past the limit is answered on the channel (overlong_rpc_reply) and passed over.
template <typename OnLine>
void read_line_channel(core::link::Session& session, core::link::ChannelId channel, ChannelLines& lines,
                       OnLine&& on_line) {
    std::string chunk;
    if (!session.read_channel_string(channel, kChannelReadBytes, chunk).ok() || chunk.empty()) return;
    lines.feed(channel, chunk, on_line, [&](std::string_view head) {
        const std::string reply = overlong_rpc_reply(head, lines.max_line_bytes()) + "\n";
        (void)session.write_channel(channel, reply.data(), reply.size());
    });
}

}  // namespace nexus::app::engine
