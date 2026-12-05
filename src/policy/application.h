// The commands an application can return for one input. A message's notices and
// driver operation share the same durable commit and acknowledgement.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::policy {
enum class Delivery { None, Restart, Quiet, Loud, Hold, Release, Send, Queue, Native, SignOut, ClearLocal, Quit, Clear, Compact, SetModel, SetEffort, Goal, Stop, CloseSession, TakeQueue, Help, Name };
struct MessagePlan {
    Delivery delivery = Delivery::None;
    std::optional<std::string> text;
    std::optional<std::string> effort;
    std::string service;
    std::vector<std::string> notices;
    bool interrupt = false; // the full send: the release, then the take-queue, one press (client "interrupt" op)
    bool nudge = false;     // the window's nudge as feedback: its sound and the scanner's flash (client "nudge" op)
};
struct UsageRow {
    std::string harness, account;
    int minutes, percent;
    std::uint64_t ageMinutes;
    std::string model{};
    bool active = false;
};
struct MessageState {
    const std::string& text;
    const std::string& aiName;
    const std::string& model;
    std::size_t queued;
    bool busy;
    std::string effort{}, harness{}, catalog{};
    bool signedOut = false;
    std::string accountEmail{}, loginState{}, aiInfo{};
    std::vector<UsageRow> usage{};
    bool creditsAvailable = false;
    bool held = false;    // the window holds something to release (held messages, attachments ready)
};
} // namespace nexus::policy
