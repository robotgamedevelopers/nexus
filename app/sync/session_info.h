// What a session is, apart from its transcript and queue (swap row t-sp-window-data, part 4): the AI it is
// with, the harness its driver runs, and the account, model and effort its turns run with. v1.0.80 carries
// these in every window's state as SessionInfo (src/sync/sessions.h: aiName, harness, account, model,
// effort); the window shows them in the tab's menu, /info and the account picker. Facts only: an empty
// account, model or effort is the harness's default, as in v1. Written by the server from the driver's
// session (app/engine/session_facts.h) when it changes; erased when the session closes.
#pragma once

#include "store.h"

#include <cstdint>
#include <optional>
#include <string>

namespace nexus::app::sync {

class WindowSync;

inline constexpr const char* kKindSessionInfo = "session_info";

struct SessionInfoRecord {
    std::uint64_t session_id = 0;
    std::string ai;
    std::string harness;
    std::string account;
    std::string model;
    std::string effort;
    bool operator==(const SessionInfoRecord& o) const noexcept {
        return session_id == o.session_id && ai == o.ai && harness == o.harness && account == o.account &&
               model == o.model && effort == o.effort;
    }
};

// Whether the session's AI is out of credits (swap row t-sp-window-data, part 5): v1.0.80's Credits
// (src/sync/sessions.h): `out`, the harness reported its account's usage limit and no other account took the
// work; `reset_at`, when the harness said the credits come back, Unix seconds (0: it did not say); `account`,
// the account that ran out, by its name (the window resolves how to show it). The window shows one bubble
// while out, never a transcript entry, and none once it is not. Written by the server from the driver's
// session when it changes; erased when the session closes.
inline constexpr const char* kKindSessionCredits = "session_credits";

struct SessionCreditsRecord {
    std::uint64_t session_id = 0;
    bool out = false;
    std::uint64_t reset_at = 0;
    std::string account;
    bool operator==(const SessionCreditsRecord& o) const noexcept {
        return session_id == o.session_id && out == o.out && reset_at == o.reset_at && account == o.account;
    }
};

// The goal the session's AI works at (v1.0.80 SessionInfo::goal), as its harness holds it: the window draws it over the
// page. No record while there is none. Written by the server from the driver's session when it changes; erased when
// the session closes.
inline constexpr const char* kKindSessionGoal = "session_goal";

struct SessionGoalRecord {
    std::uint64_t session_id = 0;
    std::string goal;
    bool operator==(const SessionGoalRecord& o) const noexcept { return session_id == o.session_id && goal == o.goal; }
};

[[nodiscard]] store::Bytes encode_session_goal_record(const SessionGoalRecord& rec);
[[nodiscard]] bool decode_session_goal_record(store::ByteSpan data, SessionGoalRecord& out);
[[nodiscard]] std::optional<SessionGoalRecord> read_replicated_session_goal(const WindowSync& win,
                                                                            std::uint64_t session_id);

[[nodiscard]] store::Bytes encode_session_credits_record(const SessionCreditsRecord& rec);
[[nodiscard]] bool decode_session_credits_record(store::ByteSpan data, SessionCreditsRecord& out);
[[nodiscard]] std::optional<SessionCreditsRecord> read_replicated_session_credits(const WindowSync& win,
                                                                                  std::uint64_t session_id);

[[nodiscard]] store::Bytes encode_session_info_record(const SessionInfoRecord& rec);
[[nodiscard]] bool decode_session_info_record(store::ByteSpan data, SessionInfoRecord& out);
[[nodiscard]] std::optional<SessionInfoRecord> read_replicated_session_info(const WindowSync& win,
                                                                            std::uint64_t session_id);

}  // namespace nexus::app::sync
