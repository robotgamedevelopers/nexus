// The system notifications of the window (v1.0.80 src/platform.h postNotification), as channel data beside the overlay's:
// the window child decides which and in what words (window_notices.h), and the program it is a child of, which the system
// knows as the app, posts them. A click comes back as the session it was about.
#pragma once

#include "app/store/codec.h"
#include "core/interface/interface.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine::notice_channel {

inline constexpr char kToCore[] = "app.window.notice", kFromCore[] = "core.window.notice";
inline constexpr std::uint64_t kChannelId = 0x4e584e54;
inline constexpr std::size_t kMostText = 1024;     // of a title or a body: a mark's text is 200 bytes (app/sync/attention.h)

struct Notice {
    std::uint64_t session = 0;
    bool withdraw = false;          // take this session's away; the rest is empty then
    std::string title, body;
    bool sound = true;              // ui_flags.notification_sound
    bool when_active = true;        // ui_flags.notification_when_active: a banner and sound while nexus is the active app too
};

inline core::interface::Channel encode(const Notice& n) {
    store::Writer w;
    w.u64(n.session);
    w.u8(static_cast<std::uint8_t>((n.withdraw ? 1 : 0) | (n.sound ? 2 : 0) | (n.when_active ? 4 : 0)));
    w.str(n.title);
    w.str(n.body);
    return {core::interface::ChannelOp::data, kChannelId, kToCore, {}, w.take()};
}

inline bool decode(const core::interface::Channel& channel, Notice& out) {
    if (channel.name != kToCore || channel.id != kChannelId || channel.op != core::interface::ChannelOp::data) return false;
    store::Reader r(channel.payload);
    Notice n;
    n.session = r.u64();
    const auto flags = r.u8();
    n.title = r.str();
    n.body = r.str();
    n.withdraw = (flags & 1) != 0;
    n.sound = (flags & 2) != 0;
    n.when_active = (flags & 4) != 0;
    if (!r.ok() || !r.done() || n.session == 0 || flags > 7 || n.title.size() > kMostText || n.body.size() > kMostText ||
        (n.withdraw != n.title.empty())) return false;
    out = std::move(n);
    return true;
}

inline core::interface::Channel clicked(std::uint64_t session) {
    store::Writer w;
    w.u64(session);
    return {core::interface::ChannelOp::data, kChannelId, kFromCore, {}, w.take()};
}

inline bool decode_clicked(const core::interface::Channel& channel, std::uint64_t& session) {
    if (channel.name != kFromCore || channel.id != kChannelId || channel.op != core::interface::ChannelOp::data) return false;
    store::Reader r(channel.payload);
    session = r.u64();
    return r.ok() && r.done() && session != 0;
}

}  // namespace nexus::app::engine::notice_channel
