// A turn that has stopped answering, as v1.0.80 src/server/turn_stall.h (rough edges re-f0f12c10, re-ad3be78a): open for
// at least kTurnStallMs with no output of any kind from its driver while kTurnStallMessages or more messages came into
// it since and none was answered; or, its driver still talking, at least that many written into it that its harness has
// not taken in, the oldest that long ago (held). The prompt that opened the turn is not counted. Nothing is ended for
// it: friends read it as stalled, and an admin AI is told, which may restart it.
//
// Pure: no clock (time is an argument).
#pragma once

#include <cstdint>
#include <optional>

namespace nexus::app::engine {

// v1's server_limits turn_stall_ms and turn_stall_messages (policy/rules/config.json).
inline constexpr std::uint64_t kTurnStallMs = 20ull * 60'000;
inline constexpr std::uint32_t kTurnStallMessages = 2;

class TurnStall {
public:
    // The session's open turn now (0: none). One that is not the one watched starts the watch again.
    void turn(std::uint64_t open, std::uint64_t now_ms) {
        if (open == open_) return;
        open_ = open;
        quiet_since_ = now_ms;
        unanswered_ = 0;
    }
    // The driver said something of its own: what came before it was taken in.
    void output(std::uint64_t now_ms) {
        quiet_since_ = now_ms;
        unanswered_ = 0;
    }
    // Messages came into the open turn (written into it, or waiting behind it).
    void delivered(std::uint32_t messages) {
        if (open_ != 0) unanswered_ += messages;
    }

    struct Seen {
        std::uint64_t since_ms = 0;    // its last output, or its opening; held: when the oldest untaken one was written
        std::uint32_t messages = 0;
        bool held = false;
    };
    // untaken: what was written into the turn and not taken in, and when the oldest of it was written.
    std::optional<Seen> stalled(std::uint64_t now_ms, std::uint32_t untaken, std::uint64_t untaken_since_ms) const {
        if (open_ == 0) return std::nullopt;
        const auto long_ago = [&](std::uint64_t at) { return now_ms >= at && now_ms - at >= kTurnStallMs; };
        if (unanswered_ >= kTurnStallMessages && long_ago(quiet_since_)) return Seen{quiet_since_, unanswered_, false};
        if (untaken >= kTurnStallMessages && long_ago(untaken_since_ms)) return Seen{untaken_since_ms, untaken, true};
        return std::nullopt;
    }

    std::uint64_t open() const { return open_; }
    std::uint64_t quiet_since_ms() const { return quiet_since_; }
    std::uint32_t unanswered() const { return unanswered_; }

private:
    std::uint64_t open_ = 0;
    std::uint64_t quiet_since_ = 0;
    std::uint32_t unanswered_ = 0;
};

}  // namespace nexus::app::engine
