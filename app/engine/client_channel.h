// What the window child asks of the program it is a child of, as channel data beside the overlay's (overlay_channel.h):
// to start it again, or to end it (v1.0.80's /restart, /restart window here, and /quit). Core answers only a restart that
// failed, with why.
#pragma once

#include "core/interface/interface.h"

#include <cstdint>
#include <string>

namespace nexus::app::engine::client_channel {

inline constexpr char kToCore[] = "app.window.client", kFromCore[] = "core.window.client";
// Core to the server (op close) when the window it spoke with is gone, and the server's answer (op open): what it sends
// from there on is for the next window. Core passes nothing of the server's on between the two.
inline constexpr char kPairLink[] = "app.pair.window";
inline constexpr std::uint64_t kChannelId = 0x4e58434c, kLinkId = 0x4e584c4b;

enum class Request : std::uint8_t { restart = 1, quit = 2 };

inline core::interface::Channel encode(Request request) {
    return {core::interface::ChannelOp::data, kChannelId, kToCore, {}, {static_cast<std::uint8_t>(request)}};
}
inline bool decode(const core::interface::Channel& channel, Request& out) {
    if (channel.name != kToCore || channel.id != kChannelId || channel.op != core::interface::ChannelOp::data ||
        channel.payload.size() != 1 || channel.payload[0] < 1 || channel.payload[0] > 2) return false;
    out = static_cast<Request>(channel.payload[0]);
    return true;
}

inline core::interface::Channel restart_failed(const std::string& why) {
    return {core::interface::ChannelOp::data, kChannelId, kFromCore, {}, {why.begin(), why.end()}};
}
inline bool decode_restart_failed(const core::interface::Channel& channel, std::string& why) {
    if (channel.name != kFromCore || channel.id != kChannelId || channel.op != core::interface::ChannelOp::data) return false;
    why.assign(channel.payload.begin(), channel.payload.end());
    return true;
}

inline core::interface::Channel link_ended() { return {core::interface::ChannelOp::close, kLinkId, kPairLink, "the window is gone", {}}; }
inline core::interface::Channel link_open() { return {core::interface::ChannelOp::open, kLinkId, kPairLink, {}, {}}; }
inline bool is_link(const core::interface::Channel& channel, core::interface::ChannelOp op) {
    return channel.name == kPairLink && channel.id == kLinkId && channel.op == op;
}

}  // namespace nexus::app::engine::client_channel
