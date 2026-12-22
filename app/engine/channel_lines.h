// The engine's reader of a peer's line channel (the link's "nexus.mcp"): every line a peer sends is cut out of the
// bytes its channel gives, and a line that passes the limit closes the channel with a named error. The engine never
// holds more of one line than the limit, whatever the peer sends.
//
// The model is app/engine/models/EngineChannelLines.tla; app/tests/engine_channel_lines_walk.cpp walks ChannelLines and
// TLC checks its states against the model (app_engine_tlc_channel_lines_*, with NEXUS_ENGINE_MODELS).
#pragma once

#include "app/drivers/protocol.h"
#include "core/link/link.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace nexus::app::engine {

// The longest line the engine reads from a peer's channel, in bytes, not counting its newline (a carriage return
// before the newline counts). It is v1.0.80's bound on a line from any peer, src/driver/protocol.h:32
// (kMaxLineBytes, 1 MiB: "A longer line is refused, never buffered ... A reader holds at most this much of one
// line"), and the bound the broker's own stream reader has (McpServer::serve_stream).
inline constexpr std::size_t kMaxChannelLineBytes = drivers::proto::kMaxLineBytes;

// The name of the error a channel is closed with when a line on it passes the limit: the first word of the reply's
// error text.
inline constexpr std::string_view kChannelLineTooLong = "line-too-long";

// How many bytes of a channel are read in one pass of the loop.
inline constexpr std::size_t kChannelReadBytes = 262144;

// The reply written to a channel before it is closed for a line past the limit.
inline std::string channel_line_too_long_reply(std::size_t max_line_bytes) {
    return std::string(R"({"ok":false,"jsonrpc":"2.0","error":")") + std::string(kChannelLineTooLong) +
           ": a line on this channel passed " + std::to_string(max_line_bytes) +
           R"( bytes before its newline; the channel is closed"})";
}

// The partial line of each channel, by channel id. A channel's entry holds at most the limit; it is dropped when a
// line passes the limit and when the channel goes (erase).
class ChannelLines {
public:
    enum class Feed { ok, too_long };

    explicit ChannelLines(std::size_t max_line_bytes = kMaxChannelLineBytes) : max_line_bytes_(max_line_bytes) {}

    // Cuts `chunk`, the next bytes of `channel`, into lines and calls on_line(std::string_view) for each complete
    // line that is not empty, in order (the view is valid for the call only; on_line must not erase or clear this
    // object). too_long: a line passed the limit, with or without its newline. The lines before it were delivered;
    // it, and everything after it, is dropped with what the channel had buffered. The caller closes the channel.
    template <typename OnLine>
    Feed feed(std::uint64_t channel, std::string_view chunk, OnLine&& on_line) {
        const auto it = readers_.try_emplace(channel, max_line_bytes_).first;
        drivers::proto::LineReader& reader = it->second;
        (void)reader.scan(chunk, [&](std::string_view line) {
            // The reader goes on with the line after an over-long one; the channel does not.
            if (reader.dropped_oversized_lines() != 0) return drivers::Status::refused("line past the limit");
            if (!line.empty()) on_line(line);
            return drivers::Status::ok();
        });
        if (reader.dropped_oversized_lines() == 0) return Feed::ok;
        readers_.erase(it);
        return Feed::too_long;
    }

    void erase(std::uint64_t channel) { readers_.erase(channel); }
    void clear() { readers_.clear(); }

    std::size_t max_line_bytes() const { return max_line_bytes_; }
    // What is held of `channel`'s current line: never more than the limit.
    std::size_t buffered_bytes(std::uint64_t channel) const {
        const auto it = readers_.find(channel);
        return it == readers_.end() ? 0 : it->second.buffered_bytes();
    }
    std::size_t channel_count() const { return readers_.size(); }

private:
    std::size_t max_line_bytes_;
    std::map<std::uint64_t, drivers::proto::LineReader> readers_;
};

// One pass over an open line channel: reads what it has ready (at most kChannelReadBytes) and hands on_line each
// complete line. False: a line passed the limit, so the named error was written to the channel and the channel was
// closed here (the link sends what is written before the close); the caller reads nothing more from it.
template <typename OnLine>
bool read_line_channel(core::link::Session& session, core::link::ChannelId channel, ChannelLines& lines,
                       OnLine&& on_line) {
    std::string chunk;
    if (!session.read_channel_string(channel, kChannelReadBytes, chunk).ok() || chunk.empty()) return true;
    if (lines.feed(channel, chunk, on_line) == ChannelLines::Feed::ok) return true;
    const std::string reply = channel_line_too_long_reply(lines.max_line_bytes()) + "\n";
    (void)session.write_channel(channel, reply.data(), reply.size());
    (void)session.close_channel(channel);
    return false;
}

}  // namespace nexus::app::engine
