// The commands an application can return for one input. A message's notices and
// driver operation share the same durable commit and acknowledgement.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::policy {
enum class Delivery { None, Restart, Quiet, Loud, Hold, Release, Send, Queue, Native, SignOut, ClearLocal, Quit, Clear, Compact, SetModel, SetEffort, Goal, Stop, CloseSession, TakeQueue, Help, Name, Load, UpdateHarness, NewSession, OpenTerminal, Close, Merge, CloseAll, StopAll, Vault, VaultUsage };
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
// What /usage says of the account's last usage lookup (Server::refreshSubscriptionUsage, sync::LookupEnd): its state
// ("running", an end's word, or "" for nothing known), the helper's exit status or signal, a fixed reason word, how long
// ago it ended and how long until the five-minute rule lets the next one through, both in seconds, and its time limit.
struct UsageLookupState {
    std::string state, why;
    int code = 0;
    std::uint64_t agoSeconds = 0, nextSeconds = 0;
    int limitSeconds = 0;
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
    // The agents at work in the session now, the bar's count (/agents): the AI's own turn first, then each child, by
    // its model and effort as known ("" where not).
    std::vector<std::pair<std::string, std::string>> agents{};
    bool creditsAvailable = false;
    std::optional<UsageLookupState> usageLookup{};
    struct SessionUsageInfo {
        std::optional<std::uint64_t> contextUsed{};
        std::optional<std::uint64_t> contextWindow{};
        std::uint64_t inputTokens = 0, outputTokens = 0, cachedTokens = 0;
        bool hasTokens = false;
        std::optional<std::uint64_t> costTenThousandths{};
    };
    std::optional<SessionUsageInfo> sessionUsage{};
    bool held = false;    // the window holds something to release (held messages, attachments ready)
    std::string sessionName{};  // the name the session menu shows (sync/tab_sessions.h sessionLabel), "" for none
};
} // namespace nexus::policy
