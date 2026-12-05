// The status vocabulary every driver speaks (docs/driver-protocol.md `status`), in Rex's words: what the AI is doing
// now, as the program that knows it says it (Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its
// good ideas"; https://www.superlogical.com/rex/docs/build/program-status). Idle, working, done (finished, and the
// person has not seen it yet), or blocked until the person does something: `kind` says what, `msg` says why in one
// line. Where a harness gives no typed state, its driver reports the harness's own words and never invents a cause.
// Header only: the driver protocol (protocol.h) and the sessions state (sync/program_status.h) share it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace nexus::driver {

enum class StatusState : std::uint8_t { Idle, Working, Done, Blocked };

// What a blocked AI waits on: a login (signed out, or one the provider revoked), leave for a tool, an answer to its
// question, credits (nexus's own kind beside Rex's three), or an error the harness gave in its own words.
enum class BlockedKind : std::uint8_t { None, Auth, Permission, Question, Credits, Error };

// The longest `msg`, in bytes: one line a list or a tab can show.
inline constexpr std::size_t kMaxStatusMsg = 400;

inline constexpr std::string_view statusStateName(StatusState s) {
    switch (s) {
        case StatusState::Idle: return "idle";
        case StatusState::Working: return "working";
        case StatusState::Done: return "done";
        case StatusState::Blocked: return "blocked";
    }
    return "idle";
}

inline constexpr std::string_view blockedKindName(BlockedKind k) {
    switch (k) {
        case BlockedKind::None: return "";
        case BlockedKind::Auth: return "auth";
        case BlockedKind::Permission: return "permission";
        case BlockedKind::Question: return "question";
        case BlockedKind::Credits: return "credits";
        case BlockedKind::Error: return "error";
    }
    return "";
}

// A name as the line writes it, or nothing for a name this version does not know (a later driver's): then the whole
// report is skipped, so a state added later never reads as idle.
inline constexpr std::optional<StatusState> statusStateNamed(std::string_view name) {
    for (StatusState s : {StatusState::Idle, StatusState::Working, StatusState::Done, StatusState::Blocked})
        if (name == statusStateName(s)) return s;
    return std::nullopt;
}

inline constexpr std::optional<BlockedKind> blockedKindNamed(std::string_view name) {
    for (BlockedKind k : {BlockedKind::Auth, BlockedKind::Permission, BlockedKind::Question, BlockedKind::Credits,
                          BlockedKind::Error})
        if (name == blockedKindName(k)) return k;
    return std::nullopt;
}

} // namespace nexus::driver
