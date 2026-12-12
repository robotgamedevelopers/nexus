// Defaults shared by the server_limits policy reader and the parts it configures. Keep these
// usable at compile time without constructing the recovery schedule or loading the policy host.
#pragma once

#include <cstdint>
#include <string>

namespace nexus::policy {

struct ServerTimers {
    // `nexus-server new`'s whole wait for a server to start and answer.
    std::uint64_t newLimitMs = 30000;
    // The longest an AI's check (a driver started with --check) may take, and how many run at once (ai_health.h).
    std::uint64_t probeMs = 20000;
    std::uint64_t probesAtOnce = 3;
    // How often an AI not ready, and one ready, is checked again (ai_readiness.h).
    std::uint64_t notReadyRecheckMs = 30000;
    std::uint64_t readyRecheckMs = 900000;
    // How often the server checks the AIs' logins.
    std::uint64_t loginCheckMs = 3600000;
    // A sign-in's deadline from its claim (sync/signin.h), and its helper's steps (server/signin_runner.cpp): the grace
    // between SIGTERM and SIGKILL, the helper's wait to say its line, and a replay's wait for an answer.
    std::uint64_t signInDeadlineMs = 600000;
    std::uint64_t signInKillGraceMs = 2000;
    std::uint64_t signInHelperMs = 2000;
    std::uint64_t signInReplayMs = 5000;
    // The bus listener (server/bus_listener.cpp): the server's deadline for one delivery, the restart wait after a
    // hook exits, its cap while an inbox keeps refusing, and the wait for a hook asked to release its inbox.
    std::uint64_t busDeliveryTimeoutMs = 8000;
    std::uint64_t busRetryMs = 2000;
    std::uint64_t busRefusedRetryCapMs = 30000;
    std::uint64_t busReleaseWaitMs = 5000;

    bool operator==(const ServerTimers&) const = default;
};

inline constexpr ServerTimers kDefaultTimers{};

// Keep whole seconds readable without rounding a fork's millisecond deadlines.
inline std::string timerText(std::uint64_t ms) {
    return ms % 1000 ? std::to_string(ms) + " ms" : std::to_string(ms / 1000) + " s";
}

}  // namespace nexus::policy
